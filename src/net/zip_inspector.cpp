#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>

#include "net/zip_inspector.hpp"
#include "core/utf.hpp"
#include "net/downloader.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <vector>

namespace drop {

namespace {
uint16_t ReadLe16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}
uint32_t ReadLe32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0] | (static_cast<uint32_t>(p[1]) << 8) |
                                 (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24));
}

bool CrackHttpUrl(const std::wstring& url, std::wstring& host, INTERNET_PORT& port, bool& isHttps, std::wstring& path) {
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    uc.dwHostNameLength = static_cast<DWORD>(-1);
    uc.dwUrlPathLength = static_cast<DWORD>(-1);
    uc.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &uc)) return false;
    if (uc.nScheme != INTERNET_SCHEME_HTTP && uc.nScheme != INTERNET_SCHEME_HTTPS) return false;
    host.assign(uc.lpszHostName, uc.dwHostNameLength);
    port = uc.nPort;
    isHttps = (uc.nScheme == INTERNET_SCHEME_HTTPS);
    path.assign(uc.lpszUrlPath, uc.dwUrlPathLength);
    if (uc.dwExtraInfoLength > 0) path.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    return !host.empty();
}
} // namespace

ZipInspector::~ZipInspector() {
    StopStreamProxy();
    if (inspectThread_.joinable()) inspectThread_.join();
    if (extractThread_.joinable()) extractThread_.join();
}

bool ZipInspector::FetchByteRange(const std::wstring& url, uint64_t start, uint64_t end, std::vector<uint8_t>& outBytes) {
    outBytes.clear();
    std::wstring host, path;
    INTERNET_PORT port = 443;
    bool isHttps = true;
    if (!CrackHttpUrl(url, host, port, isHttps, path)) return false;

    HINTERNET hSession = WinHttpOpen(L"Drop/2.0 (Windows NT 10.0; Win64; x64)",
                                     WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return false;
    WinHttpSetTimeouts(hSession, 8000, 10000, 15000, 30000);

    HINTERNET hConn = WinHttpConnect(hSession, host.c_str(), port, 0);
    if (!hConn) { WinHttpCloseHandle(hSession); return false; }

    HINTERNET hReq = WinHttpOpenRequest(hConn, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                        WINHTTP_DEFAULT_ACCEPT_TYPES, isHttps ? WINHTTP_FLAG_SECURE : 0);
    if (!hReq) { WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSession); return false; }

    wchar_t rangeHdr[96]{};
    swprintf_s(rangeHdr, L"Range: bytes=%llu-%llu\r\n", start, end);

    bool ok = false;
    if (WinHttpSendRequest(hReq, rangeHdr, static_cast<DWORD>(wcslen(rangeHdr)), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(hReq, nullptr)) {
        DWORD status = 0, stSz = sizeof(status);
        WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &stSz, WINHTTP_NO_HEADER_INDEX);
        if (status == 206 || status == 200) {
            DWORD avail = 0;
            while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
                size_t oldSz = outBytes.size();
                outBytes.resize(oldSz + avail);
                DWORD read = 0;
                if (!WinHttpReadData(hReq, outBytes.data() + oldSz, avail, &read) || read == 0) {
                    outBytes.resize(oldSz);
                    break;
                }
                outBytes.resize(oldSz + read);
            }
            ok = !outBytes.empty();
        }
    }

    WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConn);
    WinHttpCloseHandle(hSession);
    return ok;
}

bool ZipInspector::ResolveEntryDataOffset(const std::wstring& url, const ZipEntryInfo& entry, uint64_t& outDataStart) {
    std::vector<uint8_t> hdr;
    if (!FetchByteRange(url, entry.localHeaderOffset, entry.localHeaderOffset + 63, hdr) || hdr.size() < 30) {
        return false;
    }
    if (ReadLe32(hdr.data()) != 0x04034b50U) return false;
    uint16_t nameLen = ReadLe16(hdr.data() + 26);
    uint16_t extraLen = ReadLe16(hdr.data() + 28);
    outDataStart = entry.localHeaderOffset + 30 + nameLen + extraLen;
    return true;
}

void ZipInspector::InspectAsync(const std::wstring& url, uint64_t knownLength, InspectCallback cb) {
    if (inspectThread_.joinable()) inspectThread_.join();
    inspectThread_ = std::thread([url, knownLength, cb = std::move(cb)]() {
        std::vector<ZipEntryInfo> entries;
        if (knownLength < 22) {
            if (cb) cb(entries, L"ZIP file length unknown or too small for range inspect.");
            return;
        }

        uint64_t tailSize = std::min<uint64_t>(65536 + 22, knownLength);
        uint64_t tailStart = knownLength - tailSize;
        std::vector<uint8_t> tail;
        if (!FetchByteRange(url, tailStart, knownLength - 1, tail) || tail.size() < 22) {
            if (cb) cb(entries, L"Server refused HTTP Range request for ZIP Central Directory.");
            return;
        }

        // Find End of Central Directory (PK\x05\x06)
        size_t eocd = std::string::npos;
        for (size_t i = tail.size() - 22; ; --i) {
            if (ReadLe32(tail.data() + i) == 0x06054b50U) {
                eocd = i;
                break;
            }
            if (i == 0) break;
        }
        if (eocd == std::string::npos) {
            if (cb) cb(entries, L"Invalid or ZIP64 archive tail.");
            return;
        }

        uint32_t cdSize = ReadLe32(tail.data() + eocd + 12);
        uint32_t cdOffset = ReadLe32(tail.data() + eocd + 16);
        if (cdOffset >= knownLength || cdSize == 0) {
            if (cb) cb(entries, L"Could not locate ZIP Central Directory.");
            return;
        }

        std::vector<uint8_t> cdBuf;
        const uint8_t* cdData = nullptr;
        size_t cdLen = 0;

        if (cdOffset >= tailStart && (cdOffset - tailStart + cdSize) <= tail.size()) {
            cdData = tail.data() + (cdOffset - tailStart);
            cdLen = cdSize;
        } else {
            uint64_t endByte = std::min<uint64_t>(knownLength - 1, static_cast<uint64_t>(cdOffset) + cdSize - 1);
            if (!FetchByteRange(url, cdOffset, endByte, cdBuf)) {
                if (cb) cb(entries, L"Failed to read ZIP Central Directory bytes.");
                return;
            }
            cdData = cdBuf.data();
            cdLen = cdBuf.size();
        }

        size_t pos = 0;
        while (pos + 46 <= cdLen) {
            if (ReadLe32(cdData + pos) != 0x02014b50U) break;
            uint16_t method = ReadLe16(cdData + pos + 10);
            uint32_t compSz = ReadLe32(cdData + pos + 20);
            uint32_t uncompSz = ReadLe32(cdData + pos + 24);
            uint16_t fnLen = ReadLe16(cdData + pos + 28);
            uint16_t exLen = ReadLe16(cdData + pos + 30);
            uint16_t cmtLen = ReadLe16(cdData + pos + 32);
            uint32_t relOff = ReadLe32(cdData + pos + 42);
            if (pos + 46 + fnLen > cdLen) break;

            std::string rawName(reinterpret_cast<const char*>(cdData + pos + 46), fnLen);
            pos += 46 + fnLen + exLen + cmtLen;

            if (!rawName.empty() && rawName.back() == '/') continue; // Skip directory entry
            ZipEntryInfo z{};
            z.name = Utf8ToWide(rawName);
            z.compressedSize = compSz;
            z.uncompressedSize = uncompSz;
            z.localHeaderOffset = relOff;
            z.method = method;
            z.isVideo = IsVideoFileExtension(z.name);
            entries.push_back(std::move(z));
        }

        if (cb) cb(entries, entries.empty() ? L"No files found inside ZIP." : L"");
    });
}

void ZipInspector::ExtractEntryAsync(const std::wstring& url, const ZipEntryInfo& entry, const std::wstring& destDir, ExtractCallback cb) {
    if (extractThread_.joinable()) extractThread_.join();
    extractThread_ = std::thread([url, entry, destDir, cb = std::move(cb)]() {
        if (entry.method != 0) {
            if (cb) cb(false, L"", L"Direct extract currently supports Store (uncompressed) entries; download full ZIP for Deflate.");
            return;
        }
        uint64_t dataStart = 0;
        if (!ResolveEntryDataOffset(url, entry, dataStart) || entry.uncompressedSize == 0) {
            if (cb) cb(false, L"", L"Failed to read ZIP local file header.");
            return;
        }

        std::filesystem::path leaf = std::filesystem::path(entry.name).filename();
        std::wstring fileName = Downloader::SanitizeFileName(leaf.wstring());
        std::filesystem::path outPath = std::filesystem::path(destDir) / fileName;

        std::ofstream ofs(outPath, std::ios::binary | std::ios::trunc);
        if (!ofs) {
            if (cb) cb(false, L"", L"Could not open destination file.");
            return;
        }

        constexpr uint64_t kChunk = 1024 * 1024;
        uint64_t remaining = entry.uncompressedSize;
        uint64_t cursor = dataStart;
        std::vector<uint8_t> buf;
        while (remaining > 0) {
            uint64_t step = std::min(kChunk, remaining);
            if (!FetchByteRange(url, cursor, cursor + step - 1, buf) || buf.empty()) {
                ofs.close();
                DeleteFileW(outPath.c_str());
                if (cb) cb(false, L"", L"Network interruption while extracting entry.");
                return;
            }
            ofs.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
            cursor += buf.size();
            remaining -= std::min<uint64_t>(remaining, buf.size());
        }
        ofs.close();
        if (cb) cb(true, outPath.wstring(), L"");
    });
}

void ZipInspector::StopStreamProxy() {
    stopProxy_.store(true);
    SOCKET s = static_cast<SOCKET>(listenSocket_);
    if (s != INVALID_SOCKET) {
        closesocket(s);
        listenSocket_ = static_cast<uintptr_t>(INVALID_SOCKET);
    }
    if (proxyThread_.joinable()) {
        proxyThread_.join();
    }
    stopProxy_.store(false);
}

std::wstring ZipInspector::StartLocalStreamProxy(const std::wstring& url, const ZipEntryInfo& entry) {
    StopStreamProxy();
    if (entry.method != 0 || entry.uncompressedSize == 0) return {};

    uint64_t dataStart = 0;
    if (!ResolveEntryDataOffset(url, entry, dataStart)) return {};

    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return {};

    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ls == INVALID_SOCKET) return {};

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;

    if (bind(ls, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || listen(ls, 8) != 0) {
        closesocket(ls);
        return {};
    }

    int len = sizeof(addr);
    if (getsockname(ls, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
        closesocket(ls);
        return {};
    }
    uint16_t port = ntohs(addr.sin_port);
    listenSocket_ = static_cast<uintptr_t>(ls);

    uint64_t totalSize = entry.uncompressedSize;
    proxyThread_ = std::thread([this, ls, url, dataStart, totalSize]() {
        while (!stopProxy_.load()) {
            SOCKET client = accept(ls, nullptr, nullptr);
            if (client == INVALID_SOCKET) break;

            std::thread([this, client, url, dataStart, totalSize]() {
                char reqBuf[2048]{};
                int n = recv(client, reqBuf, sizeof(reqBuf) - 1, 0);
                if (n > 0) {
                    std::string req(reqBuf, static_cast<size_t>(n));
                    bool isHead = (req.rfind("HEAD ", 0) == 0);
                    uint64_t rStart = 0;
                    uint64_t rEnd = totalSize - 1;
                    bool hasRange = false;

                    auto rPos = req.find("Range: bytes=");
                    if (rPos == std::string::npos) rPos = req.find("range: bytes=");
                    if (rPos != std::string::npos) {
                        rPos += 13;
                        auto dash = req.find('-', rPos);
                        if (dash != std::string::npos) {
                            try {
                                rStart = std::stoull(req.substr(rPos, dash - rPos));
                                size_t ePos = dash + 1;
                                if (ePos < req.size() && std::isdigit(static_cast<unsigned char>(req[ePos]))) {
                                    rEnd = std::min<uint64_t>(totalSize - 1, std::stoull(req.substr(ePos)));
                                }
                                hasRange = (rStart <= rEnd && rStart < totalSize);
                            } catch (...) {}
                        }
                    }

                    uint64_t sliceLen = (rEnd >= rStart) ? (rEnd - rStart + 1) : 0;
                    char hdr[512];
                    if (hasRange) {
                        snprintf(hdr, sizeof(hdr),
                                 "HTTP/1.1 206 Partial Content\r\n"
                                 "Accept-Ranges: bytes\r\n"
                                 "Content-Range: bytes %llu-%llu/%llu\r\n"
                                 "Content-Length: %llu\r\n"
                                 "Content-Type: application/octet-stream\r\n"
                                 "Connection: close\r\n\r\n",
                                 rStart, rEnd, totalSize, sliceLen);
                    } else {
                        snprintf(hdr, sizeof(hdr),
                                 "HTTP/1.1 200 OK\r\n"
                                 "Accept-Ranges: bytes\r\n"
                                 "Content-Length: %llu\r\n"
                                 "Content-Type: application/octet-stream\r\n"
                                 "Connection: close\r\n\r\n",
                                 totalSize);
                    }
                    send(client, hdr, static_cast<int>(strlen(hdr)), 0);

                    if (!isHead) {
                        constexpr uint64_t kBuf = 512 * 1024;
                        uint64_t cur = rStart;
                        std::vector<uint8_t> bytes;
                        while (cur <= rEnd && !stopProxy_.load()) {
                            uint64_t step = std::min(kBuf, rEnd - cur + 1);
                            if (!FetchByteRange(url, dataStart + cur, dataStart + cur + step - 1, bytes) || bytes.empty()) break;
                            int sent = send(client, reinterpret_cast<const char*>(bytes.data()), static_cast<int>(bytes.size()), 0);
                            if (sent <= 0) break;
                            cur += bytes.size();
                        }
                    }
                }
                closesocket(client);
            }).detach();
        }
    });

    std::wstring leaf = std::filesystem::path(entry.name).filename().wstring();
    return L"http://127.0.0.1:" + std::to_wstring(port) + L"/" + Downloader::SanitizeFileName(leaf);
}

} // namespace drop
