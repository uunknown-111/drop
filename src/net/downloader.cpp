#include "net/downloader.hpp"

#include <windows.h>
#include <winhttp.h>
#include <shlobj.h>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <vector>

namespace drop {

namespace {
constexpr wchar_t kUserAgent[] =
    L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
    L"(KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36";

constexpr uint64_t kMinParallelSize = 512 * 1024; // 512 KB minimum for chunk splitting

struct WinHttpHandle {
    HINTERNET h = nullptr;
    WinHttpHandle() = default;
    explicit WinHttpHandle(HINTERNET handle) : h(handle) {}
    ~WinHttpHandle() { if (h) WinHttpCloseHandle(h); }
    WinHttpHandle(const WinHttpHandle&) = delete;
    WinHttpHandle& operator=(const WinHttpHandle&) = delete;
    operator HINTERNET() const { return h; }
    explicit operator bool() const { return h != nullptr; }
};

std::wstring QueryHeaderString(HINTERNET hRequest, DWORD infoLevel, const wchar_t* customName = nullptr) {
    DWORD size = 0;
    WinHttpQueryHeaders(hRequest, infoLevel, customName, WINHTTP_NO_OUTPUT_BUFFER, &size, WINHTTP_NO_HEADER_INDEX);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || size == 0) {
        return {};
    }
    std::wstring result(size / sizeof(wchar_t), L'\0');
    if (!WinHttpQueryHeaders(hRequest, infoLevel, customName, result.data(), &size, WINHTTP_NO_HEADER_INDEX)) {
        return {};
    }
    while (!result.empty() && result.back() == L'\0') {
        result.pop_back();
    }
    return result;
}

uint64_t ParseTotalFromContentRange(const std::wstring& contentRange) {
    // Format: "bytes 0-0/123456"
    auto slash = contentRange.find(L'/');
    if (slash == std::wstring::npos || slash + 1 >= contentRange.size()) return 0;
    std::wstring totalStr = contentRange.substr(slash + 1);
    if (totalStr == L"*") return 0;
    try {
        return std::stoull(totalStr);
    } catch (...) {
        return 0;
    }
}

std::wstring TrimWhitespace(const std::wstring& s) {
    size_t start = s.find_first_not_of(L" \t\r\n\"'");
    if (start == std::wstring::npos) return {};
    size_t end = s.find_last_not_of(L" \t\r\n\"'");
    return s.substr(start, end - start + 1);
}

std::wstring UrlDecodeSimple(const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == L'%' && i + 2 < s.size()) {
            wchar_t hex[3] = { s[i + 1], s[i + 2], 0 };
            wchar_t* endPtr = nullptr;
            long val = wcstol(hex, &endPtr, 16);
            if (endPtr == hex + 2 && val > 0 && val < 128) {
                out.push_back(static_cast<wchar_t>(val));
                i += 2;
                continue;
            }
        }
        out.push_back(s[i]);
    }
    return out;
}

} // namespace

Downloader::Downloader() = default;

Downloader::~Downloader() {
    Cancel();
    JoinWorker();
}

void Downloader::Pause() {
    pauseFlag_.store(true);
}

void Downloader::Cancel() {
    cancelFlag_.store(true);
}

void Downloader::JoinWorker() {
    std::lock_guard<std::mutex> lock(workerMutex_);
    if (worker_.joinable()) {
        worker_.join();
    }
}

std::wstring Downloader::GetAppDataDirectory() {
    PWSTR localAppData = nullptr;
    std::filesystem::path dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localAppData)) && localAppData) {
        dir = std::filesystem::path(localAppData) / L"Drop";
        CoTaskMemFree(localAppData);
    } else {
        wchar_t tempPath[MAX_PATH]{};
        GetTempPathW(MAX_PATH, tempPath);
        dir = std::filesystem::path(tempPath) / L"DropData";
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir.wstring();
}

std::wstring Downloader::GetStagingDirectory() {
    std::filesystem::path dir = std::filesystem::path(GetAppDataDirectory()) / L"staging";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir.wstring();
}

std::wstring Downloader::SanitizeFileName(const std::wstring& name) {
    std::wstring clean;
    for (wchar_t ch : name) {
        if (ch == L'<' || ch == L'>' || ch == L':' || ch == L'"' ||
            ch == L'/' || ch == L'\\' || ch == L'|' || ch == L'?' || ch == L'*' || ch < 32) {
            clean.push_back(L'_');
        } else {
            clean.push_back(ch);
        }
    }
    clean = TrimWhitespace(clean);
    if (clean.empty() || clean == L"." || clean == L"..") {
        clean = L"download.bin";
    }
    return clean;
}

Downloader::ParsedUrl Downloader::ParseUrl(const std::wstring& url) {
    ParsedUrl out{};
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    uc.dwHostNameLength = static_cast<DWORD>(-1);
    uc.dwUrlPathLength = static_cast<DWORD>(-1);
    uc.dwExtraInfoLength = static_cast<DWORD>(-1);

    if (!WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &uc)) {
        return out;
    }
    if (uc.nScheme != INTERNET_SCHEME_HTTP && uc.nScheme != INTERNET_SCHEME_HTTPS) {
        return out;
    }

    out.valid = true;
    out.isHttps = (uc.nScheme == INTERNET_SCHEME_HTTPS);
    out.host.assign(uc.lpszHostName, uc.dwHostNameLength);
    out.port = uc.nPort;
    out.pathAndQuery.assign(uc.lpszUrlPath, uc.dwUrlPathLength);
    if (uc.dwExtraInfoLength > 0 && uc.lpszExtraInfo) {
        out.pathAndQuery.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    }
    if (out.pathAndQuery.empty()) {
        out.pathAndQuery = L"/";
    }
    return out;
}

std::wstring Downloader::ExtractFileNameFromHeader(const std::wstring& cd) {
    if (cd.empty()) return {};

    // Check filename*=UTF-8''...
    std::wstring lower = cd;
    std::transform(lower.begin(), lower.end(), lower.begin(), ::towlower);
    auto posStar = lower.find(L"filename*=");
    if (posStar != std::wstring::npos) {
        std::wstring sub = cd.substr(posStar + 10);
        auto semi = sub.find(L';');
        if (semi != std::wstring::npos) sub = sub.substr(0, semi);
        auto qq = sub.find(L"''");
        if (qq != std::wstring::npos) sub = sub.substr(qq + 2);
        return SanitizeFileName(UrlDecodeSimple(TrimWhitespace(sub)));
    }

    auto pos = lower.find(L"filename=");
    if (pos != std::wstring::npos) {
        std::wstring sub = cd.substr(pos + 9);
        auto semi = sub.find(L';');
        if (semi != std::wstring::npos) sub = sub.substr(0, semi);
        return SanitizeFileName(UrlDecodeSimple(TrimWhitespace(sub)));
    }
    return {};
}

std::wstring Downloader::ExtractFileNameFromUrl(const std::wstring& url) {
    auto qPos = url.find_first_of(L"?#");
    std::wstring clean = (qPos != std::wstring::npos) ? url.substr(0, qPos) : url;
    auto slash = clean.find_last_of(L'/');
    if (slash != std::wstring::npos && slash + 1 < clean.size()) {
        std::wstring candidate = UrlDecodeSimple(clean.substr(slash + 1));
        if (!candidate.empty()) {
            return SanitizeFileName(candidate);
        }
    }
    return L"download.bin";
}

void Downloader::CheckLinkAsync(const std::wstring& url, CheckCallback cb) {
    Cancel();
    JoinWorker();
    cancelFlag_.store(false);
    pauseFlag_.store(false);

    std::lock_guard<std::mutex> lock(workerMutex_);
    worker_ = std::thread([this, url, cb = std::move(cb)]() {
        LinkInfo info = ProbeLink(url);
        if (!cancelFlag_.load() && cb) {
            cb(info);
        }
    });
}

LinkInfo Downloader::ProbeLink(const std::wstring& url) {
    LinkInfo result{};
    std::wstring trimmed = TrimWhitespace(url);
    ParsedUrl parsed = ParseUrl(trimmed);
    if (!parsed.valid) {
        result.errorMessage = L"Invalid HTTP/HTTPS link";
        return result;
    }

    WinHttpHandle hSession(WinHttpOpen(
        kUserAgent,
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0
    ));
    if (!hSession) {
        result.errorMessage = L"WinHTTP session init failed";
        return result;
    }

    WinHttpSetTimeouts(hSession, 8000, 8000, 10000, 15000);

    // Strategy: Try HEAD first; if server rejects HEAD (403/405/501/etc), fallback to GET Range: bytes=0-0
    auto tryMethod = [&](const wchar_t* verb, bool addRangeZero) -> bool {
        WinHttpHandle hConnect(WinHttpConnect(hSession, parsed.host.c_str(), parsed.port, 0));
        if (!hConnect) return false;

        DWORD flags = parsed.isHttps ? WINHTTP_FLAG_SECURE : 0;
        WinHttpHandle hRequest(WinHttpOpenRequest(
            hConnect, verb, parsed.pathAndQuery.c_str(),
            nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags
        ));
        if (!hRequest) return false;

        DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
        WinHttpSetOption(hRequest, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));

        if (addRangeZero) {
            WinHttpAddRequestHeaders(hRequest, L"Range: bytes=0-0\r\n", static_cast<DWORD>(-1), WINHTTP_ADDREQ_FLAG_ADD);
        }

        if (!WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
            return false;
        }
        if (!WinHttpReceiveResponse(hRequest, nullptr)) {
            return false;
        }

        DWORD statusCode = 0;
        DWORD statusSize = sizeof(statusCode);
        WinHttpQueryHeaders(
            hRequest,
            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX,
            &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX
        );

        if (statusCode < 200 || statusCode >= 400) {
            return false;
        }

        // Extract final URL after redirects if available
        std::wstring finalUrl = trimmed;
        DWORD urlSize = 0;
        WinHttpQueryOption(hRequest, WINHTTP_OPTION_URL, nullptr, &urlSize);
        if (urlSize > 0) {
            std::wstring buf(urlSize / sizeof(wchar_t), L'\0');
            if (WinHttpQueryOption(hRequest, WINHTTP_OPTION_URL, buf.data(), &urlSize)) {
                while (!buf.empty() && buf.back() == L'\0') buf.pop_back();
                if (!buf.empty()) finalUrl = buf;
            }
        }

        std::wstring cd = QueryHeaderString(hRequest, WINHTTP_QUERY_CONTENT_DISPOSITION);
        std::wstring fileName = ExtractFileNameFromHeader(cd);
        if (fileName.empty()) {
            fileName = ExtractFileNameFromUrl(finalUrl);
        }

        uint64_t totalSize = 0;
        bool supportsRanges = false;

        if (statusCode == 206) {
            supportsRanges = true;
            std::wstring cr = QueryHeaderString(hRequest, WINHTTP_QUERY_CONTENT_RANGE);
            totalSize = ParseTotalFromContentRange(cr);
        }

        if (totalSize == 0) {
            std::wstring cl = QueryHeaderString(hRequest, WINHTTP_QUERY_CONTENT_LENGTH);
            if (!cl.empty()) {
                try { totalSize = std::stoull(cl); } catch (...) { totalSize = 0; }
            }
        }

        std::wstring acceptRanges = QueryHeaderString(hRequest, WINHTTP_QUERY_ACCEPT_RANGES);
        std::transform(acceptRanges.begin(), acceptRanges.end(), acceptRanges.begin(), ::towlower);
        if (acceptRanges.find(L"bytes") != std::wstring::npos) {
            supportsRanges = true;
        }

        std::wstring contentType = QueryHeaderString(hRequest, WINHTTP_QUERY_CONTENT_TYPE);
        std::transform(contentType.begin(), contentType.end(), contentType.begin(), ::towlower);

        result.valid = true;
        result.finalUrl = finalUrl;
        result.fileName = fileName;
        result.contentLength = totalSize;
        result.supportsRanges = supportsRanges;
        result.isVideo = IsVideoFileExtension(fileName) ||
                         IsVideoFileExtension(finalUrl) ||
                         contentType.find(L"video/") != std::wstring::npos ||
                         contentType.find(L"application/vnd.apple.mpegurl") != std::wstring::npos ||
                         contentType.find(L"application/x-mpegurl") != std::wstring::npos;
        result.isZip = IsZipFileExtension(fileName) ||
                       IsZipFileExtension(finalUrl) ||
                       contentType.find(L"application/zip") != std::wstring::npos ||
                       contentType.find(L"application/x-zip") != std::wstring::npos;
        return true;
    };

    if (!tryMethod(L"HEAD", false)) {
        if (!tryMethod(L"GET", true)) {
            if (!tryMethod(L"GET", false)) {
                result.errorMessage = L"Server rejected link or timed out";
            }
        }
    }

    return result;
}

void Downloader::StartDownloadAsync(
    const LinkInfo& info,
    DownloadMode mode,
    ProgressCallback onProgress,
    CompleteCallback onComplete,
    const DownloadResumeInfo* resumeFrom
) {
    Cancel();
    JoinWorker();
    cancelFlag_.store(false);
    pauseFlag_.store(false);

    DownloadResumeInfo resumeCopy = resumeFrom ? *resumeFrom : DownloadResumeInfo{};

    std::lock_guard<std::mutex> lock(workerMutex_);
    worker_ = std::thread([this, info, mode, resumeCopy, onProgress = std::move(onProgress), onComplete = std::move(onComplete)]() mutable {
        ParsedUrl parsed = ParseUrl(info.finalUrl);
        if (!parsed.valid) {
            if (onComplete) onComplete(DownloadStatus::Failed, DownloadResumeInfo{}, L"Invalid URL");
            return;
        }

        std::wstring stagingFile = resumeCopy.stagingPath;
        bool hasValidExistingPart = !stagingFile.empty() &&
                                    (GetFileAttributesW(stagingFile.c_str()) != INVALID_FILE_ATTRIBUTES);
        if (!hasValidExistingPart) {
            std::wstring stagingDir = GetStagingDirectory();
            auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            stagingFile = (std::filesystem::path(stagingDir) /
                (std::to_wstring(stamp) + L"_" + SanitizeFileName(info.fileName) + L".part")).wstring();
            resumeCopy = DownloadResumeInfo{};
            resumeCopy.stagingPath = stagingFile;
        }

        std::wstring err;
        DownloadStatus status = DownloadStatus::Failed;
        bool useParallel = (mode == DownloadMode::Chunk) && info.supportsRanges && (info.contentLength >= kMinParallelSize);
        if (hasValidExistingPart && resumeCopy.numChunks > 1) {
            useParallel = true;
        } else if (hasValidExistingPart && resumeCopy.numChunks == 1) {
            useParallel = false;
        }

        if (useParallel) {
            status = DownloadParallelChunks(parsed, stagingFile, info.contentLength, resumeCopy, onProgress, err);
            // Graceful fallback to normal download if fresh parallel attempt fails before cancel/pause
            if (status == DownloadStatus::Failed && !hasValidExistingPart && !cancelFlag_.load() && !pauseFlag_.load()) {
                DeleteFileW(stagingFile.c_str());
                err.clear();
                resumeCopy = DownloadResumeInfo{};
                resumeCopy.stagingPath = stagingFile;
                status = DownloadSingleStream(parsed, stagingFile, info.contentLength, info.supportsRanges, resumeCopy, onProgress, err);
            }
        } else {
            status = DownloadSingleStream(parsed, stagingFile, info.contentLength, info.supportsRanges, resumeCopy, onProgress, err);
        }

        if (status == DownloadStatus::Cancelled || status == DownloadStatus::Failed) {
            DeleteFileW(stagingFile.c_str());
        }

        if (onComplete) {
            onComplete(status, resumeCopy, err);
        }
    });
}

DownloadStatus Downloader::DownloadSingleStream(
    const ParsedUrl& parsed,
    const std::wstring& stagingPath,
    uint64_t totalBytes,
    bool supportsRanges,
    DownloadResumeInfo& inOutResume,
    ProgressCallback& onProgress,
    std::wstring& outError
) {
    WinHttpHandle hSession(WinHttpOpen(
        kUserAgent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0
    ));
    if (!hSession) { outError = L"WinHTTP init failed"; return DownloadStatus::Failed; }

    WinHttpSetTimeouts(hSession, 10000, 10000, 15000, 30000);

    WinHttpHandle hConnect(WinHttpConnect(hSession, parsed.host.c_str(), parsed.port, 0));
    if (!hConnect) { outError = L"Connection failed"; return DownloadStatus::Failed; }

    DWORD flags = parsed.isHttps ? WINHTTP_FLAG_SECURE : 0;
    WinHttpHandle hRequest(WinHttpOpenRequest(
        hConnect, L"GET", parsed.pathAndQuery.c_str(),
        nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags
    ));
    if (!hRequest) { outError = L"Request creation failed"; return DownloadStatus::Failed; }

    DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(hRequest, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));

    uint64_t resumeOffset = (supportsRanges && inOutResume.canRangeResume && inOutResume.downloadedBytes > 0)
        ? inOutResume.downloadedBytes
        : 0;
    if (resumeOffset > 0) {
        wchar_t rangeHdr[128]{};
        swprintf_s(rangeHdr, L"Range: bytes=%llu-\r\n", static_cast<unsigned long long>(resumeOffset));
        WinHttpAddRequestHeaders(hRequest, rangeHdr, static_cast<DWORD>(-1), WINHTTP_ADDREQ_FLAG_ADD);
    }

    if (!WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(hRequest, nullptr)) {
        outError = L"Download request failed";
        return DownloadStatus::Failed;
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX);
    if (statusCode < 200 || statusCode >= 400) {
        outError = L"HTTP status " + std::to_wstring(statusCode);
        return DownloadStatus::Failed;
    }

    bool appending = (resumeOffset > 0 && statusCode == 206);
    if (!appending) {
        resumeOffset = 0;
    }

    if (totalBytes == 0) {
        if (appending) {
            totalBytes = ParseTotalFromContentRange(QueryHeaderString(hRequest, WINHTTP_QUERY_CONTENT_RANGE));
        }
        if (totalBytes == 0) {
            std::wstring cl = QueryHeaderString(hRequest, WINHTTP_QUERY_CONTENT_LENGTH);
            if (!cl.empty()) {
                try { totalBytes = std::stoull(cl); } catch (...) {}
            }
        }
    }

    HANDLE hFile = CreateFileW(
        stagingPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
        appending ? OPEN_EXISTING : CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr
    );
    if (hFile == INVALID_HANDLE_VALUE) {
        outError = L"Could not create temp file";
        return DownloadStatus::Failed;
    }

    if (appending) {
        LARGE_INTEGER off{};
        off.QuadPart = static_cast<LONGLONG>(resumeOffset);
        SetFilePointerEx(hFile, off, nullptr, FILE_BEGIN);
        SetEndOfFile(hFile);
    }

    std::vector<char> buffer(64 * 1024);
    uint64_t downloaded = resumeOffset;
    uint64_t lastSampleBytes = downloaded;
    double smoothedSpeed = 0.0;
    auto lastReport = std::chrono::steady_clock::now();

    auto buildResumeSnapshot = [&]() {
        inOutResume.stagingPath = stagingPath;
        inOutResume.totalBytes = totalBytes;
        inOutResume.downloadedBytes = downloaded;
        inOutResume.numChunks = 1;
        inOutResume.chunks[0] = { 0, (totalBytes > 0 ? totalBytes - 1 : 0), downloaded };
        inOutResume.canRangeResume = supportsRanges;
    };

    while (!cancelFlag_.load() && !pauseFlag_.load()) {
        DWORD bytesRead = 0;
        if (!WinHttpReadData(hRequest, buffer.data(), static_cast<DWORD>(buffer.size()), &bytesRead)) {
            CloseHandle(hFile);
            outError = L"Network read interrupted";
            return DownloadStatus::Failed;
        }
        if (bytesRead == 0) break;

        DWORD written = 0;
        if (!WriteFile(hFile, buffer.data(), bytesRead, &written, nullptr) || written != bytesRead) {
            CloseHandle(hFile);
            outError = L"Disk write error";
            return DownloadStatus::Failed;
        }
        downloaded += written;

        auto now = std::chrono::steady_clock::now();
        double dt = std::chrono::duration<double>(now - lastReport).count();
        if (dt >= 0.08) {
            double instSpeed = static_cast<double>(downloaded - lastSampleBytes) / dt;
            smoothedSpeed = (smoothedSpeed == 0.0) ? instSpeed : (smoothedSpeed * 0.65 + instSpeed * 0.35);
            lastSampleBytes = downloaded;
            lastReport = now;

            buildResumeSnapshot();
            if (onProgress) {
                ProgressSnapshot snap{};
                snap.downloadedBytes = downloaded;
                snap.totalBytes = totalBytes;
                snap.speedBytesPerSec = smoothedSpeed;
                snap.activeChunks = 1;
                snap.chunkProgress[0] = (totalBytes > 0) ? std::min(1.0f, static_cast<float>(downloaded) / static_cast<float>(totalBytes)) : 0.0f;
                onProgress(snap, inOutResume);
            }
        }
    }

    CloseHandle(hFile);
    buildResumeSnapshot();

    if (cancelFlag_.load()) {
        outError = L"Cancelled";
        return DownloadStatus::Cancelled;
    }
    if (pauseFlag_.load()) {
        return DownloadStatus::Paused;
    }

    if (onProgress) {
        ProgressSnapshot snap{};
        snap.downloadedBytes = downloaded;
        snap.totalBytes = (totalBytes > 0) ? totalBytes : downloaded;
        snap.speedBytesPerSec = smoothedSpeed;
        snap.activeChunks = 1;
        snap.chunkProgress[0] = 1.0f;
        onProgress(snap, inOutResume);
    }
    return DownloadStatus::Completed;
}

DownloadStatus Downloader::DownloadParallelChunks(
    const ParsedUrl& parsed,
    const std::wstring& stagingPath,
    uint64_t totalBytes,
    DownloadResumeInfo& inOutResume,
    ProgressCallback& onProgress,
    std::wstring& outError
) {
    bool resuming = (inOutResume.numChunks > 1 && inOutResume.totalBytes == totalBytes &&
                     inOutResume.stagingPath == stagingPath &&
                     GetFileAttributesW(stagingPath.c_str()) != INVALID_FILE_ATTRIBUTES);

    int numChunks = resuming ? inOutResume.numChunks : ((totalBytes < 4 * 1024 * 1024) ? 4 : kMaxChunks);
    if (!resuming) {
        HANDLE hPre = CreateFileW(stagingPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hPre == INVALID_HANDLE_VALUE) {
            outError = L"Could not allocate temp file";
            return DownloadStatus::Failed;
        }
        LARGE_INTEGER li{};
        li.QuadPart = static_cast<LONGLONG>(totalBytes);
        SetFilePointerEx(hPre, li, nullptr, FILE_BEGIN);
        SetEndOfFile(hPre);
        CloseHandle(hPre);

        const uint64_t chunkSize = totalBytes / static_cast<uint64_t>(numChunks);
        inOutResume.stagingPath = stagingPath;
        inOutResume.totalBytes = totalBytes;
        inOutResume.downloadedBytes = 0;
        inOutResume.numChunks = numChunks;
        inOutResume.canRangeResume = true;
        for (int i = 0; i < numChunks; ++i) {
            uint64_t start = static_cast<uint64_t>(i) * chunkSize;
            uint64_t end = (i == numChunks - 1) ? (totalBytes - 1) : (start + chunkSize - 1);
            inOutResume.chunks[i] = { start, end, 0 };
        }
    }

    std::array<std::atomic<uint64_t>, kMaxChunks> chunkDone{};
    std::array<uint64_t, kMaxChunks> chunkTarget{};
    std::atomic<bool> anyFailed{ false };

    WinHttpHandle hSession(WinHttpOpen(
        kUserAgent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0
    ));
    if (!hSession) { outError = L"WinHTTP init failed"; return DownloadStatus::Failed; }
    WinHttpSetTimeouts(hSession, 10000, 10000, 15000, 30000);

    std::vector<std::thread> workers;
    workers.reserve(numChunks);

    uint64_t initialSum = 0;
    for (int i = 0; i < numChunks; ++i) {
        const uint64_t start = inOutResume.chunks[i].start;
        const uint64_t end = inOutResume.chunks[i].end;
        const uint64_t expected = (end >= start) ? (end - start + 1) : 0;
        const uint64_t already = std::min(inOutResume.chunks[i].received, expected);

        chunkTarget[i] = expected;
        chunkDone[i].store(already);
        initialSum += already;

        if (already >= expected) {
            continue; // Chunk already finished in an earlier session
        }

        workers.emplace_back([&, i, start, end, already, expected]() {
            WinHttpHandle hConnect(WinHttpConnect(hSession, parsed.host.c_str(), parsed.port, 0));
            if (!hConnect) { anyFailed.store(true); return; }

            DWORD flags = parsed.isHttps ? WINHTTP_FLAG_SECURE : 0;
            WinHttpHandle hRequest(WinHttpOpenRequest(
                hConnect, L"GET", parsed.pathAndQuery.c_str(),
                nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags
            ));
            if (!hRequest) { anyFailed.store(true); return; }

            DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
            WinHttpSetOption(hRequest, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));

            wchar_t rangeHeader[128]{};
            swprintf_s(rangeHeader, L"Range: bytes=%llu-%llu\r\n",
                       static_cast<unsigned long long>(start + already),
                       static_cast<unsigned long long>(end));
            WinHttpAddRequestHeaders(hRequest, rangeHeader, static_cast<DWORD>(-1), WINHTTP_ADDREQ_FLAG_ADD);

            if (!WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
                !WinHttpReceiveResponse(hRequest, nullptr)) {
                anyFailed.store(true);
                return;
            }

            DWORD statusCode = 0;
            DWORD statusSize = sizeof(statusCode);
            WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX);
            if (statusCode != 206) {
                anyFailed.store(true);
                return;
            }

            HANDLE hFile = CreateFileW(stagingPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                       nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (hFile == INVALID_HANDLE_VALUE) {
                anyFailed.store(true);
                return;
            }

            LARGE_INTEGER offset{};
            offset.QuadPart = static_cast<LONGLONG>(start + already);
            SetFilePointerEx(hFile, offset, nullptr, FILE_BEGIN);

            std::vector<char> buf(64 * 1024);
            uint64_t received = already;

            while (!cancelFlag_.load() && !pauseFlag_.load() && !anyFailed.load() && received < expected) {
                DWORD bytesRead = 0;
                if (!WinHttpReadData(hRequest, buf.data(), static_cast<DWORD>(buf.size()), &bytesRead)) {
                    anyFailed.store(true);
                    break;
                }
                if (bytesRead == 0) break;

                DWORD toWrite = static_cast<DWORD>(std::min<uint64_t>(bytesRead, expected - received));
                DWORD written = 0;
                if (!WriteFile(hFile, buf.data(), toWrite, &written, nullptr) || written != toWrite) {
                    anyFailed.store(true);
                    break;
                }
                received += written;
                chunkDone[i].store(received);
            }

            CloseHandle(hFile);
            if (received < expected && !cancelFlag_.load() && !pauseFlag_.load()) {
                anyFailed.store(true);
            }
        });
    }

    uint64_t lastTotal = initialSum;
    double smoothedSpeed = 0.0;
    auto lastTick = std::chrono::steady_clock::now();

    auto updateResumeFromAtomics = [&]() -> ProgressSnapshot {
        uint64_t sum = 0;
        ProgressSnapshot snap{};
        snap.totalBytes = totalBytes;
        snap.activeChunks = numChunks;

        for (int i = 0; i < numChunks; ++i) {
            uint64_t done = chunkDone[i].load();
            inOutResume.chunks[i].received = done;
            sum += done;
            snap.chunkProgress[i] = (chunkTarget[i] > 0)
                ? std::min(1.0f, static_cast<float>(done) / static_cast<float>(chunkTarget[i]))
                : 1.0f;
        }
        inOutResume.downloadedBytes = sum;
        snap.downloadedBytes = sum;
        return snap;
    };

    while (!cancelFlag_.load() && !pauseFlag_.load() && !anyFailed.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        ProgressSnapshot snap = updateResumeFromAtomics();

        bool allComplete = true;
        for (int i = 0; i < numChunks; ++i) {
            if (inOutResume.chunks[i].received < chunkTarget[i]) {
                allComplete = false;
                break;
            }
        }

        auto now = std::chrono::steady_clock::now();
        double dt = std::chrono::duration<double>(now - lastTick).count();
        if (dt > 0.01) {
            double inst = (snap.downloadedBytes >= lastTotal)
                ? static_cast<double>(snap.downloadedBytes - lastTotal) / dt
                : 0.0;
            smoothedSpeed = (smoothedSpeed == 0.0) ? inst : (smoothedSpeed * 0.65 + inst * 0.35);
            lastTotal = snap.downloadedBytes;
            lastTick = now;
        }

        snap.speedBytesPerSec = smoothedSpeed;
        if (onProgress) onProgress(snap, inOutResume);

        if (allComplete) break;
    }

    for (auto& t : workers) {
        if (t.joinable()) t.join();
    }

    // Final exact state after all workers exited
    ProgressSnapshot finalSnap = updateResumeFromAtomics();
    if (onProgress && !cancelFlag_.load()) {
        finalSnap.speedBytesPerSec = pauseFlag_.load() ? 0.0 : smoothedSpeed;
        onProgress(finalSnap, inOutResume);
    }

    if (cancelFlag_.load()) {
        outError = L"Cancelled";
        return DownloadStatus::Cancelled;
    }
    if (pauseFlag_.load()) {
        return DownloadStatus::Paused;
    }
    if (anyFailed.load()) {
        outError = L"Parallel chunk failed";
        return DownloadStatus::Failed;
    }
    return DownloadStatus::Completed;
}

} // namespace drop
