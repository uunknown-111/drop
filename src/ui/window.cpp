#include "ui/window.hpp"
#include "core/theme.hpp"
#include "core/utf.hpp"
#include "resource.hpp"
#include "security/scanner.hpp"

#include <commdlg.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>

#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

namespace drop {

namespace {
constexpr wchar_t kWndClassName[] = L"DropNativePopupWnd";
constexpr UINT_PTR kAnimTimerId = 1;
constexpr UINT_PTR kVlcPollTimerId = 2;
constexpr UINT kAnimIntervalMs = 16;
constexpr UINT kVlcPollIntervalMs = 2200;
constexpr uint64_t kCheckpointIntervalBytes = 512 * 1024;

std::wstring GetSettingsFilePath() {
    return (std::filesystem::path(Downloader::GetAppDataDirectory()) / L"settings.ini").wstring();
}

std::wstring GetResumeMetaFilePath() {
    return (std::filesystem::path(Downloader::GetStagingDirectory()) / L"active_resume.meta").wstring();
}

std::wstring ReadClipboardString(HWND hwnd) {
    if (!OpenClipboard(hwnd)) return {};
    std::wstring res;
    HANDLE hData = GetClipboardData(CF_UNICODETEXT);
    if (hData) {
        const wchar_t* text = static_cast<const wchar_t*>(GlobalLock(hData));
        if (text) {
            res = text;
            GlobalUnlock(hData);
        }
    }
    CloseClipboard();
    res.erase(std::remove_if(res.begin(), res.end(), [](wchar_t c) { return c == L'\r' || c == L'\n'; }), res.end());
    auto first = res.find_first_not_of(L" \t");
    if (first == std::wstring::npos) return {};
    auto last = res.find_last_not_of(L" \t");
    return res.substr(first, last - first + 1);
}

void WriteClipboardString(HWND hwnd, const std::wstring& text) {
    if (text.empty() || !OpenClipboard(hwnd)) return;
    EmptyClipboard();
    size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (hMem) {
        void* dst = GlobalLock(hMem);
        if (dst) {
            memcpy(dst, text.c_str(), bytes);
            GlobalUnlock(hMem);
            SetClipboardData(CF_UNICODETEXT, hMem);
        } else {
            GlobalFree(hMem);
        }
    }
    CloseClipboard();
}

bool LooksLikeUrl(const std::wstring& s) {
    if (s.size() < 7) return false;
    auto starts = [&](const wchar_t* pfx) {
        size_t n = wcslen(pfx);
        return s.size() >= n && _wcsnicmp(s.c_str(), pfx, n) == 0;
    };
    return starts(L"http://") || starts(L"https://");
}

std::wstring StripOuterQuotes(std::wstring s) {
    auto first = s.find_first_not_of(L" \t\r\n");
    if (first == std::wstring::npos) return {};
    auto last = s.find_last_not_of(L" \t\r\n");
    s = s.substr(first, last - first + 1);
    if (s.size() >= 2 && s.front() == L'"' && s.back() == L'"') {
        s = s.substr(1, s.size() - 2);
    }
    return s;
}

bool IsClickableTarget(HitTarget t) {
    return t != HitTarget::None && t != HitTarget::DragArea &&
           t != HitTarget::UrlInput && t != HitTarget::SubQueryInput;
}
} // namespace

DropWindow::~DropWindow() {
    closing_.store(true);
    downloader_.Cancel();
    zipInspector_.StopStreamProxy();
    if (scanThread_.joinable()) scanThread_.join();
    if (subDlThread_.joinable()) subDlThread_.join();
    if (vlcPollThread_.joinable()) vlcPollThread_.join();
    if (vlcApplyThread_.joinable()) vlcApplyThread_.join();
}

bool DropWindow::Create(HINSTANCE hInstance) {
    hInstance_ = hInstance;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = StaticWndProc;
    wc.hInstance = hInstance;
    wc.hIcon = LoadIconW(hInstance, MAKEINTRESOURCEW(IDI_DROP_ICON));
    wc.hIconSm = wc.hIcon;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kWndClassName;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    UINT sysDpi = GetDpiForSystem();
    dpi_ = static_cast<float>(sysDpi > 0 ? sysDpi : 96);
    int winW = DipToPx(static_cast<float>(kDownloadWidthDip));
    int winH = DipToPx(static_cast<float>(kDownloadHeightDip));

    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int x = work.left + ((work.right - work.left) - winW) / 2;
    int y = work.top + ((work.bottom - work.top) - winH) / 2;

    hwnd_ = CreateWindowExW(
        WS_EX_ACCEPTFILES,
        kWndClassName,
        L"Drop",
        WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU,
        x, y, winW, winH,
        nullptr, nullptr, hInstance, this
    );
    if (!hwnd_) return false;

    UINT wDpi = GetDpiForWindow(hwnd_);
    if (wDpi > 0) {
        dpi_ = static_cast<float>(wDpi);
        int scaledW = DipToPx(static_cast<float>(kDownloadWidthDip));
        int scaledH = DipToPx(static_cast<float>(kDownloadHeightDip));
        if (scaledW != winW || scaledH != winH) {
            x = work.left + ((work.right - work.left) - scaledW) / 2;
            y = work.top + ((work.bottom - work.top) - scaledH) / 2;
            SetWindowPos(hwnd_, nullptr, x, y, scaledW, scaledH, SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }

    LoadPersistedState();
    UpdateThemePalette();
    ApplyWindowCornerAndTheme();

    if (!renderer_.Initialize(hwnd_, dpi_)) return false;
    renderer_.SetPalette(ThemeManager::GetPalette(
        state_.themeOverride == 1 ? true : (state_.themeOverride == 2 ? false : ThemeManager::IsSystemDarkMode())));

    // Run non-blocking startup checks
    RefreshVlcEnvironmentStatusAsync();
    UpdateAnimationTimer();
    UpdateVlcPollTimer();
    return true;
}

void DropWindow::Show(int nCmdShow) {
    if (!hwnd_) return;
    ShowWindow(hwnd_, nCmdShow);
    UpdateWindow(hwnd_);
}

void DropWindow::OpenStartupArgument(const wchar_t* cmdLine) {
    if (!cmdLine || !*cmdLine) return;
    std::wstring arg = StripOuterQuotes(cmdLine);
    if (arg.empty()) return;

    if (LooksLikeUrl(arg)) {
        state_.appMode = AppMode::Download;
        state_.urlText = arg;
        TriggerLinkCheck(false);
        return;
    }

    std::error_code ec;
    if (std::filesystem::exists(arg, ec)) {
        if (IsSubtitleFileExtension(arg)) {
            state_.appMode = AppMode::Subtitles;
            if (subEngine_.LoadFromFile(arg)) {
                state_.onlineSubs.clear();
                state_.subScrollOffset = 0;
                state_.subHasLoaded = true;
                state_.subHasBangla = subEngine_.HasBangla();
                state_.subCueCount = subEngine_.CueCount();
                state_.subTranslatedCount = subEngine_.TranslatedCount();
                state_.subLoadedLabel = std::filesystem::path(arg).filename().wstring();
                state_.subStatusText = L"Loaded local subtitle";
                if (state_.subTargetBangla && !state_.subHasBangla) TriggerBanglaTranslation(true);
            }
            RequestRedraw();
        } else {
            state_.appMode = AppMode::Subtitles;
            AttachVideoSource(arg, false, true);
        }
    }
}

void DropWindow::UpdateThemePalette() {
    bool isDark = (state_.themeOverride == 1)
        ? true
        : ((state_.themeOverride == 2) ? false : ThemeManager::IsSystemDarkMode());
    renderer_.SetPalette(ThemeManager::GetPalette(isDark));
}

void DropWindow::ApplyWindowCornerAndTheme() {
    if (!hwnd_) return;
    int cornerPref = 2; // DWMWCP_ROUND
    DwmSetWindowAttribute(hwnd_, DWMWA_WINDOW_CORNER_PREFERENCE, &cornerPref, sizeof(cornerPref));
    BOOL useDark = (state_.themeOverride == 1)
        ? TRUE
        : ((state_.themeOverride == 2) ? FALSE : (ThemeManager::IsSystemDarkMode() ? TRUE : FALSE));
    DwmSetWindowAttribute(hwnd_, DWMWA_USE_IMMERSIVE_DARK_MODE, &useDark, sizeof(useDark));
}

void DropWindow::RequestRedraw() {
    UpdateAnimationTimer();
    UpdateVlcPollTimer();
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

bool DropWindow::NeedsAnimation() const {
    if (IsIconic(hwnd_)) return false;
    if (state_.settingsOverlayOpen || state_.zipOverlayOpen) return false;
    if (state_.appMode == AppMode::Subtitles) {
        return state_.subSearching || state_.subTranslating;
    }
    if (state_.waveOpacity > 0.005f) return true;
    return state_.stage == AppStage::Checking ||
           state_.stage == AppStage::Downloading ||
           state_.stage == AppStage::Paused ||
           state_.stage == AppStage::Scanning ||
           state_.stage == AppStage::Clean;
}

void DropWindow::UpdateAnimationTimer() {
    if (!hwnd_) return;
    bool want = NeedsAnimation();
    if (want && !animTimerActive_) {
        lastAnimTickMs_ = GetTickCount64();
        SetTimer(hwnd_, kAnimTimerId, kAnimIntervalMs, nullptr);
        animTimerActive_ = true;
    } else if (!want && animTimerActive_) {
        KillTimer(hwnd_, kAnimTimerId);
        animTimerActive_ = false;
    }
}

void DropWindow::StepAnimation() {
    ULONGLONG now = GetTickCount64();
    float dt = (lastAnimTickMs_ > 0 && now >= lastAnimTickMs_)
        ? static_cast<float>(now - lastAnimTickMs_) / 1000.0f
        : (1.0f / 60.0f);
    lastAnimTickMs_ = now;
    dt = std::clamp(dt, 0.001f, 0.05f);

    state_.timeSec += dt;
    state_.shimmerPhase = std::fmod(state_.shimmerPhase + dt * 0.85f, 1.0f);
    state_.scanPhase = std::fmod(state_.scanPhase + dt * 0.65f, 1.0f);

    float targetProg = 0.0f;
    float targetWave = 0.0f;
    if (state_.appMode == AppMode::Download && !state_.settingsOverlayOpen && !state_.zipOverlayOpen) {
        if (state_.stage == AppStage::Downloading || state_.stage == AppStage::Paused) {
            targetProg = (state_.progress.totalBytes > 0)
                ? std::clamp(static_cast<float>(state_.progress.downloadedBytes) / static_cast<float>(state_.progress.totalBytes), 0.0f, 1.0f)
                : 0.35f;
            targetWave = (state_.stage == AppStage::Downloading) ? 1.0f : 0.55f;
        } else if (state_.stage == AppStage::Scanning || state_.stage == AppStage::Clean) {
            targetProg = 1.0f;
            targetWave = (state_.stage == AppStage::Scanning) ? 0.65f : 0.38f;
        }
    }

    float progAlpha = std::min(1.0f, dt * 8.0f);
    float waveAlpha = std::min(1.0f, dt * 6.0f);
    state_.visualProgress += (targetProg - state_.visualProgress) * progAlpha;
    state_.waveOpacity += (targetWave - state_.waveOpacity) * waveAlpha;
    if (targetWave == 0.0f && state_.waveOpacity < 0.005f) state_.waveOpacity = 0.0f;

    UpdateAnimationTimer();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void DropWindow::UpdateVlcPollTimer() {
    if (!hwnd_) return;
    bool want = !IsIconic(hwnd_) && (state_.appMode == AppMode::Subtitles || state_.settingsOverlayOpen);
    if (want && !vlcPollTimerActive_) {
        SetTimer(hwnd_, kVlcPollTimerId, kVlcPollIntervalMs, nullptr);
        vlcPollTimerActive_ = true;
    } else if (!want && vlcPollTimerActive_) {
        KillTimer(hwnd_, kVlcPollTimerId);
        vlcPollTimerActive_ = false;
    }
}

void DropWindow::UpdateFolderDisplayName() {
    std::filesystem::path p(downloadDir_);
    std::wstring name = p.filename().wstring();
    if (name.empty()) name = downloadDir_;
    if (name.empty()) name = L"Downloads";
    state_.downloadFolderName = name;
}

void DropWindow::SaveSettings() const {
    std::ofstream ofs(GetSettingsFilePath(), std::ios::binary | std::ios::trunc);
    if (!ofs) return;
    ofs << "downloadDir=" << WideToUtf8(downloadDir_) << "\n";
    ofs << "lastUrl=" << WideToUtf8(state_.urlText) << "\n";
    ofs << "subTargetBangla=" << (state_.subTargetBangla ? 1 : 0) << "\n";
    ofs << "themeOverride=" << state_.themeOverride << "\n";
    ofs << "safeMode=" << (state_.safeMode ? 1 : 0) << "\n";
}

void DropWindow::SaveResumeMeta(const DownloadResumeInfo& info) const {
    if (info.stagingPath.empty()) return;
    std::ofstream ofs(GetResumeMetaFilePath(), std::ios::binary | std::ios::trunc);
    if (!ofs) return;
    ofs << "url=" << WideToUtf8(state_.urlText) << "\n";
    ofs << "finalUrl=" << WideToUtf8(state_.linkInfo.finalUrl) << "\n";
    ofs << "fileName=" << WideToUtf8(state_.linkInfo.fileName) << "\n";
    ofs << "mode=" << (state_.mode == DownloadMode::Chunk ? 1 : 0) << "\n";
    ofs << "safeMode=" << (state_.safeMode ? 1 : 0) << "\n";
    ofs << "supportsRanges=" << (state_.linkInfo.supportsRanges ? 1 : 0) << "\n";
    ofs << "canRangeResume=" << (info.canRangeResume ? 1 : 0) << "\n";
    ofs << "stagingPath=" << WideToUtf8(info.stagingPath) << "\n";
    ofs << "totalBytes=" << info.totalBytes << "\n";
    ofs << "downloadedBytes=" << info.downloadedBytes << "\n";
    ofs << "numChunks=" << info.numChunks << "\n";
    for (int i = 0; i < info.numChunks && i < kMaxChunks; ++i) {
        ofs << "chunk" << i << "=" << info.chunks[i].start << "," << info.chunks[i].end << "," << info.chunks[i].received << "\n";
    }
}

void DropWindow::ClearResumeMeta() const {
    DeleteFileW(GetResumeMetaFilePath().c_str());
}

void DropWindow::LoadPersistedState() {
    downloadDir_ = SecurityScanner::GetDownloadsFolder();
    std::wstring savedUrl;

    {
        std::ifstream ifs(GetSettingsFilePath(), std::ios::binary);
        std::string line;
        while (std::getline(ifs, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = line.substr(0, eq);
            std::string v = line.substr(eq + 1);
            try {
                if (k == "downloadDir" && !v.empty()) {
                    std::wstring dir = Utf8ToWide(v);
                    std::error_code ec;
                    if (std::filesystem::exists(dir, ec)) downloadDir_ = dir;
                } else if (k == "lastUrl" && !v.empty()) {
                    savedUrl = Utf8ToWide(v);
                } else if (k == "subTargetBangla") {
                    state_.subTargetBangla = (std::stoi(v) != 0);
                } else if (k == "themeOverride") {
                    state_.themeOverride = std::clamp(std::stoi(v), 0, 2);
                } else if (k == "safeMode") {
                    state_.safeMode = (std::stoi(v) != 0);
                }
            } catch (...) {}
        }
    }
    UpdateFolderDisplayName();

    std::ifstream mfs(GetResumeMetaFilePath(), std::ios::binary);
    if (mfs) {
        LinkInfo info{};
        DownloadResumeInfo resume{};
        DownloadMode mode = DownloadMode::Chunk;
        bool safeMode = true;
        std::wstring url;
        std::string line;
        while (std::getline(mfs, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = line.substr(0, eq);
            std::string v = line.substr(eq + 1);
            try {
                if (k == "url") url = Utf8ToWide(v);
                else if (k == "finalUrl") info.finalUrl = Utf8ToWide(v);
                else if (k == "fileName") info.fileName = Utf8ToWide(v);
                else if (k == "mode") mode = (std::stoi(v) != 0) ? DownloadMode::Chunk : DownloadMode::Normal;
                else if (k == "safeMode") safeMode = (std::stoi(v) != 0);
                else if (k == "supportsRanges") info.supportsRanges = (std::stoi(v) != 0);
                else if (k == "canRangeResume") resume.canRangeResume = (std::stoi(v) != 0);
                else if (k == "stagingPath") resume.stagingPath = Utf8ToWide(v);
                else if (k == "totalBytes") { info.contentLength = std::stoull(v); resume.totalBytes = info.contentLength; }
                else if (k == "downloadedBytes") resume.downloadedBytes = std::stoull(v);
                else if (k == "numChunks") resume.numChunks = std::clamp(std::stoi(v), 1, kMaxChunks);
                else if (k.rfind("chunk", 0) == 0 && k.size() == 6) {
                    int idx = k[5] - '0';
                    if (idx >= 0 && idx < kMaxChunks) {
                        std::stringstream ss(v);
                        std::string a, b, c;
                        if (std::getline(ss, a, ',') && std::getline(ss, b, ',') && std::getline(ss, c)) {
                            resume.chunks[idx].start = std::stoull(a);
                            resume.chunks[idx].end = std::stoull(b);
                            resume.chunks[idx].received = std::stoull(c);
                        }
                    }
                }
            } catch (...) {}
        }
        mfs.close();

        bool partExists = !resume.stagingPath.empty() &&
                          (GetFileAttributesW(resume.stagingPath.c_str()) != INVALID_FILE_ATTRIBUTES);
        if (partExists && resume.canRangeResume && resume.downloadedBytes > 0 && !info.finalUrl.empty()) {
            info.valid = true;
            state_.urlText = url.empty() ? info.finalUrl : url;
            state_.linkInfo = info;
            state_.mode = mode;
            state_.safeMode = safeMode;
            resumeInfo_ = resume;
            state_.progress.totalBytes = resume.totalBytes;
            state_.progress.downloadedBytes = resume.downloadedBytes;
            state_.progress.activeChunks = resume.numChunks;
            for (int i = 0; i < resume.numChunks; ++i) {
                uint64_t len = (resume.chunks[i].end >= resume.chunks[i].start)
                    ? (resume.chunks[i].end - resume.chunks[i].start + 1) : 0;
                state_.progress.chunkProgress[i] = (len > 0)
                    ? std::min(1.0f, static_cast<float>(resume.chunks[i].received) / static_cast<float>(len))
                    : 0.0f;
            }
            state_.stage = AppStage::Paused;
            if (resume.totalBytes > 0) {
                state_.visualProgress = std::clamp(static_cast<float>(resume.downloadedBytes) / static_cast<float>(resume.totalBytes), 0.0f, 1.0f);
                state_.waveOpacity = 0.55f;
            }
            return;
        }
        if (!resume.stagingPath.empty()) SecurityScanner::DeleteStagedFile(resume.stagingPath);
        ClearResumeMeta();
        if (!url.empty()) savedUrl = url;
    }
    if (!savedUrl.empty()) state_.urlText = savedUrl;
}

void DropWindow::RefreshVlcEnvironmentStatusAsync() {
    if (closing_.load()) return;
    if (vlcPollBusy_.exchange(true)) return;
    if (vlcPollThread_.joinable()) vlcPollThread_.join();
    vlcPollThread_ = std::thread([this]() {
        bool installed = VlcLauncher::IsVlcInstalled();
        bool syncCfg = VlcLauncher::IsLiveSyncConfigured();
        VlcStatus vs = installed ? VlcLauncher::QueryLiveStatus() : VlcStatus{};
        {
            std::lock_guard<std::mutex> lock(pendingMutex_);
            pendingVlcInstalled_ = installed;
            pendingVlcSyncCfg_ = syncCfg;
            pendingVlcStatus_ = vs;
        }
        vlcPollBusy_.store(false);
        if (!closing_.load() && hwnd_) PostMessageW(hwnd_, WM_DROP_VLC_STATUS_READY, 0, 0);
    });
}

void DropWindow::PasteFromClipboard(bool autoCheck) {
    std::wstring clip = ReadClipboardString(hwnd_);
    if (clip.empty()) return;

    if (state_.appMode == AppMode::Subtitles) {
        state_.subQueryText = clip;
        state_.subQueryFocused = true;
        state_.subQueryAllSelected = false;
        if (autoCheck) TriggerSubtitleSearch();
        else RequestRedraw();
        return;
    }

    if (state_.stage == AppStage::Downloading || state_.stage == AppStage::Paused ||
        state_.stage == AppStage::Scanning || state_.stage == AppStage::Clean ||
        state_.stage == AppStage::Threat) {
        ResetToIdle(false);
    }

    state_.urlText = clip;
    state_.inputFocused = true;
    state_.urlAllSelected = false;
    SaveSettings();
    if (autoCheck && LooksLikeUrl(clip)) {
        TriggerLinkCheck(false);
    } else {
        RequestRedraw();
    }
}

void DropWindow::ChooseDownloadFolder() {
    std::wstring picked = SecurityScanner::PickFolderDialog(hwnd_, downloadDir_);
    if (!picked.empty()) {
        downloadDir_ = picked;
        UpdateFolderDisplayName();
        SaveSettings();
        RequestRedraw();
    }
}

void DropWindow::TriggerLinkCheck(bool autoStartDownloadAfter) {
    if (state_.urlText.empty()) return;
    autoStartAfterCheck_ = autoStartDownloadAfter;
    state_.stage = AppStage::Checking;
    state_.errorMessage.clear();
    state_.urlAllSelected = false;
    SaveSettings();
    RequestRedraw();

    downloader_.CheckLinkAsync(state_.urlText, [this](const LinkInfo& info) {
        {
            std::lock_guard<std::mutex> lock(pendingMutex_);
            pendingLinkInfo_ = info;
        }
        if (!closing_.load() && hwnd_) PostMessageW(hwnd_, WM_DROP_LINK_CHECKED, 0, 0);
    });
}

void DropWindow::StartDownloadNow(const DownloadResumeInfo* resumeFrom) {
    if (!state_.linkInfo.valid) {
        TriggerLinkCheck(true);
        return;
    }
    if (!resumeFrom) {
        ClearResumeMeta();
        resumeInfo_ = DownloadResumeInfo{};
        state_.progress = ProgressSnapshot{};
        state_.visualProgress = 0.0f;
        lastCheckpointBytes_ = 0;
    } else {
        lastCheckpointBytes_ = resumeFrom->downloadedBytes;
    }
    state_.stage = AppStage::Downloading;
    state_.inputFocused = false;
    state_.urlAllSelected = false;
    SaveSettings();
    RequestRedraw();

    downloader_.StartDownloadAsync(
        state_.linkInfo,
        state_.mode,
        [this](const ProgressSnapshot& snap, const DownloadResumeInfo& rInfo) {
            {
                std::lock_guard<std::mutex> lock(pendingMutex_);
                pendingProgress_ = snap;
                pendingResumeSnapshot_ = rInfo;
            }
            if (!closing_.load() && hwnd_) PostMessageW(hwnd_, WM_DROP_PROGRESS_UPDATE, 0, 0);
        },
        [this](DownloadStatus status, const DownloadResumeInfo& rInfo, const std::wstring& err) {
            {
                std::lock_guard<std::mutex> lock(pendingMutex_);
                pendingDlStatus_ = status;
                pendingResumeSnapshot_ = rInfo;
                pendingError_ = err;
            }
            if (!closing_.load() && hwnd_) PostMessageW(hwnd_, WM_DROP_DOWNLOAD_DONE, 0, 0);
        },
        resumeFrom
    );
}

void DropWindow::PauseDownloadNow() {
    if (state_.stage == AppStage::Downloading) downloader_.Pause();
}

void DropWindow::ResumeDownloadNow() {
    if (state_.stage == AppStage::Paused) StartDownloadNow(&resumeInfo_);
}

void DropWindow::StartScanAsync(const std::wstring& stagingPath) {
    if (scanThread_.joinable()) scanThread_.join();
    ClearResumeMeta();

    const std::wstring destDir = downloadDir_;
    const std::wstring folderLabel = state_.downloadFolderName.empty() ? L"Downloads" : state_.downloadFolderName;

    if (!state_.safeMode) {
        std::wstring finalPath;
        if (SecurityScanner::MoveToFolder(stagingPath, destDir, state_.linkInfo.fileName, finalPath)) {
            state_.scanOutcome.clean = true;
            state_.scanOutcome.skipped = true;
            state_.scanOutcome.stagingPath = stagingPath;
            state_.scanOutcome.finalPath = finalPath;
            state_.scanOutcome.reason = L"Saved directly to " + folderLabel + L" (scan off)";
            state_.stage = AppStage::Clean;
        } else {
            SecurityScanner::DeleteStagedFile(stagingPath);
            state_.errorMessage = L"Could not move file to destination folder";
            state_.stage = AppStage::Error;
        }
        RequestRedraw();
        return;
    }

    state_.stage = AppStage::Scanning;
    RequestRedraw();

    std::wstring targetName = state_.linkInfo.fileName;
    scanThread_ = std::thread([this, stagingPath, targetName, destDir, folderLabel]() {
        ScanOutcome outcome = SecurityScanner::ScanStagedFile(stagingPath, targetName);
        if (outcome.clean) {
            std::wstring finalPath;
            if (SecurityScanner::MoveToFolder(stagingPath, destDir, targetName, finalPath)) {
                outcome.finalPath = finalPath;
            } else {
                outcome.clean = false;
                outcome.reason = L"Clean file, but failed to move to " + folderLabel;
            }
        }
        {
            std::lock_guard<std::mutex> lock(pendingMutex_);
            pendingScan_ = outcome;
        }
        if (!closing_.load() && hwnd_) PostMessageW(hwnd_, WM_DROP_SCAN_DONE, 0, 0);
    });
}

void DropWindow::ResetToIdle(bool clearSavedUrl) {
    downloader_.Cancel();
    if (!resumeInfo_.stagingPath.empty()) SecurityScanner::DeleteStagedFile(resumeInfo_.stagingPath);
    ClearResumeMeta();
    resumeInfo_ = DownloadResumeInfo{};
    state_.stage = AppStage::Idle;
    if (clearSavedUrl) {
        state_.urlText.clear();
        SaveSettings();
    }
    state_.linkInfo = LinkInfo{};
    state_.progress = ProgressSnapshot{};
    state_.scanOutcome = ScanOutcome{};
    state_.errorMessage.clear();
    state_.urlAllSelected = false;
    state_.visualProgress = 0.0f;
    RequestRedraw();
}

void DropWindow::ChooseVideoFileDialog() {
    wchar_t fileBuf[MAX_PATH]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd_;
    ofn.lpstrFilter = L"Video Files\0*.mp4;*.mkv;*.webm;*.avi;*.mov;*.m4v;*.ts\0All Files\0*.*\0";
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) {
        AttachVideoSource(fileBuf, false, true);
    }
}

void DropWindow::BrowseLocalSubtitleDialog() {
    wchar_t fileBuf[MAX_PATH]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd_;
    ofn.lpstrFilter = L"Subtitles\0*.srt;*.vtt;*.ass;*.ssa\0All Files\0*.*\0";
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) {
        if (subEngine_.LoadFromFile(fileBuf)) {
            state_.onlineSubs.clear();
            state_.subScrollOffset = 0;
            state_.subHasLoaded = true;
            state_.subHasBangla = subEngine_.HasBangla();
            state_.subCueCount = subEngine_.CueCount();
            state_.subTranslatedCount = subEngine_.TranslatedCount();
            state_.subLoadedLabel = std::filesystem::path(fileBuf).filename().wstring();
            state_.subStatusText = L"Loaded local subtitle";
            if (state_.subTargetBangla && !state_.subHasBangla) {
                TriggerBanglaTranslation(true);
            } else {
                ApplyActiveSubtitleToVlc();
            }
            RequestRedraw();
        }
    }
}

void DropWindow::AttachVideoSource(const std::wstring& source, bool isUrl, bool autoSearchSubs, const std::wstring& displayTitle) {
    if (source.empty()) return;
    attachedVideoSource_ = source;
    attachedVideoIsUrl_ = isUrl;
    state_.hasAttachedVideo = true;
    std::wstring label = !displayTitle.empty()
        ? displayTitle
        : (isUrl ? source : std::filesystem::path(source).filename().wstring());
    state_.attachedVideoLabel = label;

    std::wstring stem = std::filesystem::path(label).stem().wstring();
    std::wstring cleanQ = SubtitleEngine::CleanTitleForQuery(stem);
    if (!cleanQ.empty()) state_.subQueryText = cleanQ;

    if (!isUrl && subEngine_.TryAutoLoadAdjacent(source)) {
        state_.onlineSubs.clear();
        state_.subScrollOffset = 0;
        state_.subHasLoaded = true;
        state_.subHasBangla = subEngine_.HasBangla();
        state_.subCueCount = subEngine_.CueCount();
        state_.subTranslatedCount = subEngine_.TranslatedCount();
        state_.subLoadedLabel = std::filesystem::path(subEngine_.ActiveFilePath()).filename().wstring();
        activeExportedSubPath_ = subEngine_.ActiveFilePath();
        state_.subStatusText = L"Local subtitle loaded";
    }
    if (autoSearchSubs && !state_.subQueryText.empty()) {
        TriggerSubtitleSearch();
    } else {
        RequestRedraw();
    }
}

void DropWindow::TriggerSubtitleSearch() {
    if (state_.subQueryText.empty() || state_.subSearching) return;
    state_.subSearching = true;
    state_.onlineSubs.clear();
    state_.subScrollOffset = 0;
    state_.subStatusText = L"Searching subtitles...";
    RequestRedraw();

    subEngine_.SearchOnlineAsync(state_.subQueryText, [this](const std::vector<OnlineSubResult>& res, const std::wstring& err) {
        {
            std::lock_guard<std::mutex> lock(pendingMutex_);
            pendingOnlineSubs_ = res;
            pendingSubStatus_ = res.empty()
                ? (err.empty() ? L"No subtitles found" : err)
                : (L"Found " + std::to_wstring(res.size()) + L" matching .srt files");
        }
        if (!closing_.load() && hwnd_) PostMessageW(hwnd_, WM_DROP_ONLINE_SUBS_READY, 0, 0);
    });
}

void DropWindow::ApplyOnlineSubtitleRow(size_t index) {
    if (index >= state_.onlineSubs.size()) return;
    if (subDlThread_.joinable()) subDlThread_.join();
    const OnlineSubResult chosen = state_.onlineSubs[index];
    std::wstring hint = attachedVideoSource_.empty() ? chosen.title : attachedVideoSource_;
    state_.subStatusText = L"Downloading .srt...";
    RequestRedraw();

    subDlThread_ = std::thread([this, chosen, hint]() {
        bool ok = subEngine_.DownloadAndLoadOnlineSub(chosen.downloadUrl, hint);
        {
            std::lock_guard<std::mutex> lock(pendingMutex_);
            pendingApplyReadyOk_ = ok;
            pendingSubStatus_ = ok ? chosen.title : L"Failed to download .srt";
        }
        if (!closing_.load() && hwnd_) PostMessageW(hwnd_, WM_DROP_SUB_DOWNLOAD_DONE, 0, 0);
    });
}

void DropWindow::TriggerBanglaTranslation(bool applyAfterFinish) {
    if (!subEngine_.HasCues()) return;
    pendingApplyAfterTranslate_ = applyAfterFinish;
    state_.subTranslating = true;
    state_.subStatusText = L"Translating to বাংলা...";
    RequestRedraw();

    std::wstring srcId = attachedVideoSource_.empty() ? subEngine_.ActiveFilePath() : attachedVideoSource_;
    subEngine_.TranslateToBanglaAsync(
        state_.playerSettings,
        srcId,
        false,
        [this](size_t translated, size_t, bool finished, const std::wstring& statusText) {
            {
                std::lock_guard<std::mutex> lock(pendingMutex_);
                pendingSubOk_ = finished;
                pendingSubStatus_ = statusText;
                pendingSubTranslatedCount_ = translated;
            }
            if (!closing_.load() && hwnd_) PostMessageW(hwnd_, WM_DROP_SUB_BATCH_READY, 0, 0);
        }
    );
}

std::wstring DropWindow::BuildExportSubtitlePath(bool bangla) const {
    std::wstring suffix = bangla ? L".bn.srt" : L".en.srt";
    if (!attachedVideoSource_.empty() && !attachedVideoIsUrl_) {
        std::filesystem::path vp(attachedVideoSource_);
        return (vp.parent_path() / (vp.stem().wstring() + suffix)).wstring();
    }
    std::wstring baseName = state_.subQueryText.empty() ? L"drop_subtitle" : Downloader::SanitizeFileName(state_.subQueryText);
    return (std::filesystem::path(downloadDir_) / (baseName + suffix)).wstring();
}

void DropWindow::SaveSubtitleFileToDisk() {
    if (!subEngine_.HasCues()) {
        state_.subStatusText = L"Load a subtitle first";
        RequestRedraw();
        return;
    }
    bool useBn = state_.subTargetBangla && subEngine_.HasBangla();
    std::wstring outPath = BuildExportSubtitlePath(useBn);
    if (subEngine_.ExportSrt(outPath, useBn)) {
        activeExportedSubPath_ = outPath;
        state_.subStatusText = L"Saved: " + std::filesystem::path(outPath).filename().wstring();
    } else {
        state_.subStatusText = L"Failed saving .srt file";
    }
    RequestRedraw();
}

void DropWindow::ApplyActiveSubtitleToVlc() {
    state_.vlcInstalled = VlcLauncher::IsVlcInstalled();
    if (!state_.vlcInstalled) {
        state_.subStatusText = L"VLC Media Player is not installed";
        RequestRedraw();
        return;
    }
    if (!subEngine_.HasCues()) {
        state_.subStatusText = L"No subtitle loaded";
        RequestRedraw();
        return;
    }

    bool useBn = state_.subTargetBangla && subEngine_.HasBangla();
    std::wstring srtPath = BuildExportSubtitlePath(useBn);
    if (!subEngine_.ExportSrt(srtPath, useBn)) {
        srtPath = (std::filesystem::path(Downloader::GetAppDataDirectory()) / L"subs" / (useBn ? L"drop_live.bn.srt" : L"drop_live.en.srt")).wstring();
        subEngine_.ExportSrt(srtPath, useBn);
    }
    activeExportedSubPath_ = srtPath;

    if (vlcApplyThread_.joinable()) vlcApplyThread_.join();
    bool hasVideo = state_.hasAttachedVideo;
    std::wstring videoSrc = attachedVideoSource_;
    state_.subStatusText = L"Applying subtitle to VLC...";
    RequestRedraw();

    vlcApplyThread_ = std::thread([this, srtPath, useBn, hasVideo, videoSrc]() {
        bool liveOk = VlcLauncher::ApplySubtitleLive(srtPath);
        bool launchOk = false;
        if (!liveOk && hasVideo) {
            launchOk = VlcLauncher::LaunchVideo(videoSrc, srtPath);
        }
        std::wstring msg;
        if (liveOk) {
            msg = useBn ? L"Applied বাংলা subtitle to live VLC!" : L"Applied English subtitle to live VLC!";
        } else if (hasVideo) {
            msg = launchOk ? L"Launched VLC with subtitle" : L"Could not launch VLC";
        } else {
            msg = L"Saved .srt — Enable Live Sync or Choose Video";
        }
        {
            std::lock_guard<std::mutex> lock(pendingMutex_);
            pendingVlcApplyConnected_ = liveOk;
            pendingVlcApplyStatus_ = msg;
        }
        if (!closing_.load() && hwnd_) PostMessageW(hwnd_, WM_DROP_VLC_APPLY_DONE, 0, 0);
    });
}

void DropWindow::PlayAttachedInVlc() {
    state_.vlcInstalled = VlcLauncher::IsVlcInstalled();
    if (!state_.vlcInstalled) {
        state_.subStatusText = L"VLC Media Player is not installed";
        RequestRedraw();
        return;
    }
    std::wstring subToUse;
    if (subEngine_.HasCues()) {
        bool useBn = state_.subTargetBangla && subEngine_.HasBangla();
        subToUse = BuildExportSubtitlePath(useBn);
        if (!subEngine_.ExportSrt(subToUse, useBn)) {
            subToUse = (std::filesystem::path(Downloader::GetAppDataDirectory()) / L"subs" / L"drop_live.srt").wstring();
            subEngine_.ExportSrt(subToUse, useBn);
        }
        activeExportedSubPath_ = subToUse;
    }

    if (state_.hasAttachedVideo) {
        if (VlcLauncher::LaunchVideo(attachedVideoSource_, subToUse)) {
            state_.subStatusText = subToUse.empty() ? L"Opened in VLC" : L"Opened in VLC with subtitle";
        } else {
            state_.subStatusText = L"Failed to start VLC";
        }
        RequestRedraw();
    } else if (!subToUse.empty()) {
        ApplyActiveSubtitleToVlc();
    } else {
        state_.subStatusText = L"Choose a video or apply a subtitle first";
        RequestRedraw();
    }
}

void DropWindow::OpenZipInspector(const std::wstring& url, uint64_t knownSize) {
    state_.zipOverlayOpen = true;
    state_.zipLoading = true;
    state_.zipEntries.clear();
    state_.zipScrollOffset = 0;
    state_.zipStatusText = L"Reading remote ZIP index...";
    RequestRedraw();

    zipInspector_.InspectAsync(url, knownSize, [this](const std::vector<ZipEntryInfo>& entries, const std::wstring& err) {
        {
            std::lock_guard<std::mutex> lock(pendingMutex_);
            pendingZipEntries_ = entries;
            pendingZipErr_ = err;
        }
        if (!closing_.load() && hwnd_) PostMessageW(hwnd_, WM_DROP_ZIP_INSPECTED, 0, 0);
    });
}

void DropWindow::HandleHitClick(HitTarget target, float, float) {
    switch (target) {
        case HitTarget::DragArea:
            state_.inputFocused = false;
            state_.subQueryFocused = false;
            state_.urlAllSelected = false;
            state_.subQueryAllSelected = false;
            RequestRedraw();
            ReleaseCapture();
            SendMessageW(hwnd_, WM_NCLBUTTONDOWN, HTCAPTION, 0);
            return;

        case HitTarget::CloseBtn:
            DestroyWindow(hwnd_);
            return;

        case HitTarget::MinimizeBtn:
            ShowWindow(hwnd_, SW_MINIMIZE);
            return;

        case HitTarget::SettingsBtn:
            state_.settingsOverlayOpen = !state_.settingsOverlayOpen;
            if (state_.settingsOverlayOpen) {
                state_.zipOverlayOpen = false;
                RefreshVlcEnvironmentStatusAsync();
            }
            RequestRedraw();
            return;

        case HitTarget::ModeDownloadTab:
            state_.settingsOverlayOpen = false;
            state_.zipOverlayOpen = false;
            state_.appMode = AppMode::Download;
            state_.subQueryFocused = false;
            RequestRedraw();
            return;

        case HitTarget::ModeSubtitlesTab:
            state_.settingsOverlayOpen = false;
            state_.zipOverlayOpen = false;
            state_.appMode = AppMode::Subtitles;
            state_.inputFocused = false;
            RefreshVlcEnvironmentStatusAsync();
            RequestRedraw();
            return;

        // Downloader controls
        case HitTarget::UrlInput:
            state_.inputFocused = true;
            state_.subQueryFocused = false;
            state_.urlAllSelected = false;
            RequestRedraw();
            return;

        case HitTarget::ClearUrlBtn:
            ResetToIdle(true);
            state_.inputFocused = true;
            RequestRedraw();
            return;

        case HitTarget::PasteBtn:
            PasteFromClipboard(true);
            return;

        case HitTarget::ModeChunkBtn:
            state_.mode = DownloadMode::Chunk;
            RequestRedraw();
            return;

        case HitTarget::ModeNormalBtn:
            state_.mode = DownloadMode::Normal;
            RequestRedraw();
            return;

        case HitTarget::SafeToggleBtn:
            state_.safeMode = !state_.safeMode;
            SaveSettings();
            RequestRedraw();
            return;

        case HitTarget::FolderBtn:
            ChooseDownloadFolder();
            return;

        case HitTarget::DlCancelBtn:
            ResetToIdle(false);
            return;

        case HitTarget::DlPauseBtn:
            if (state_.stage == AppStage::Downloading) PauseDownloadNow();
            else if (state_.stage == AppStage::Paused) ResumeDownloadNow();
            return;

        case HitTarget::PrimaryActionBtn:
            if (state_.stage == AppStage::Checking) {
                downloader_.Cancel();
                ResetToIdle(false);
            } else if (state_.stage == AppStage::Ready) {
                StartDownloadNow(nullptr);
            } else if (state_.stage == AppStage::Clean) {
                if (state_.linkInfo.isVideo && !state_.scanOutcome.finalPath.empty()) {
                    state_.appMode = AppMode::Subtitles;
                    AttachVideoSource(state_.scanOutcome.finalPath, false, false);
                    PlayAttachedInVlc();
                } else if (!state_.scanOutcome.finalPath.empty()) {
                    SecurityScanner::RevealInExplorer(state_.scanOutcome.finalPath);
                }
            } else if (state_.stage == AppStage::Threat) {
                if (!state_.scanOutcome.stagingPath.empty()) {
                    SecurityScanner::DeleteStagedFile(state_.scanOutcome.stagingPath);
                }
                ResetToIdle(false);
            } else {
                TriggerLinkCheck(true);
            }
            return;

        case HitTarget::SecondaryActionBtn:
            if (state_.stage == AppStage::Ready && state_.linkInfo.isVideo) {
                std::wstring streamUrl = state_.linkInfo.finalUrl.empty() ? state_.urlText : state_.linkInfo.finalUrl;
                state_.appMode = AppMode::Subtitles;
                AttachVideoSource(streamUrl, true, true, state_.linkInfo.fileName);
                VlcLauncher::LaunchVideo(streamUrl, activeExportedSubPath_);
                RequestRedraw();
            } else if (state_.stage == AppStage::Ready && state_.linkInfo.isZip) {
                std::wstring url = state_.linkInfo.finalUrl.empty() ? state_.urlText : state_.linkInfo.finalUrl;
                OpenZipInspector(url, state_.linkInfo.contentLength);
            } else if (state_.stage == AppStage::Clean) {
                ResetToIdle(true);
            } else if (state_.stage == AppStage::Threat) {
                std::wstring finalPath;
                if (!state_.scanOutcome.stagingPath.empty() &&
                    SecurityScanner::MoveToFolder(state_.scanOutcome.stagingPath, downloadDir_, state_.linkInfo.fileName, finalPath)) {
                    state_.scanOutcome.clean = true;
                    state_.scanOutcome.finalPath = finalPath;
                    state_.scanOutcome.reason = L"Moved manually to " + (state_.downloadFolderName.empty() ? L"Downloads" : state_.downloadFolderName);
                    state_.stage = AppStage::Clean;
                } else {
                    state_.stage = AppStage::Error;
                    state_.errorMessage = L"Could not move staged file";
                }
                RequestRedraw();
            }
            return;

        // Subtitle Finder controls
        case HitTarget::SubQueryInput:
            state_.subQueryFocused = true;
            state_.inputFocused = false;
            state_.subQueryAllSelected = false;
            RequestRedraw();
            return;

        case HitTarget::SubClearBtn:
            state_.subQueryText.clear();
            state_.subQueryAllSelected = false;
            state_.onlineSubs.clear();
            state_.subScrollOffset = 0;
            state_.subQueryFocused = true;
            RequestRedraw();
            return;

        case HitTarget::SubSearchBtn:
            TriggerSubtitleSearch();
            return;

        case HitTarget::SubLangBanglaBtn:
        case HitTarget::SubLangEngBtn: {
            bool wantBn = (target == HitTarget::SubLangBanglaBtn);
            if (state_.subTargetBangla != wantBn) {
                state_.subTargetBangla = wantBn;
                SaveSettings();
                if (wantBn && subEngine_.HasCues() && !subEngine_.HasBangla() && !state_.subTranslating) {
                    TriggerBanglaTranslation(true);
                } else if (subEngine_.HasCues()) {
                    ApplyActiveSubtitleToVlc();
                } else {
                    RequestRedraw();
                }
            }
            return;
        }

        case HitTarget::SubBrowseSrtBtn:
            BrowseLocalSubtitleDialog();
            return;

        case HitTarget::SubChooseVideoBtn:
            ChooseVideoFileDialog();
            return;

        case HitTarget::SubSaveBtn:
            SaveSubtitleFileToDisk();
            return;

        case HitTarget::SubPlayVlcBtn:
            PlayAttachedInVlc();
            return;

        case HitTarget::SubApplyRow0:
        case HitTarget::SubApplyRow1:
        case HitTarget::SubApplyRow2: {
            int row = static_cast<int>(target) - static_cast<int>(HitTarget::SubApplyRow0);
            ApplyOnlineSubtitleRow(static_cast<size_t>(state_.subScrollOffset + row));
            return;
        }

        // ZIP overlay
        case HitTarget::ZipCloseBtn:
            state_.zipOverlayOpen = false;
            RequestRedraw();
            return;

        case HitTarget::ZipActionItem0:
        case HitTarget::ZipActionItem1:
        case HitTarget::ZipActionItem2:
        case HitTarget::ZipActionItem3:
        case HitTarget::ZipActionItem4: {
            int row = static_cast<int>(target) - static_cast<int>(HitTarget::ZipActionItem0);
            size_t idx = static_cast<size_t>(state_.zipScrollOffset + row);
            if (idx < state_.zipEntries.size()) {
                const auto& entry = state_.zipEntries[idx];
                std::wstring srcUrl = state_.linkInfo.finalUrl.empty() ? state_.urlText : state_.linkInfo.finalUrl;
                if (entry.method == 0 && entry.isVideo) {
                    std::wstring proxyUrl = zipInspector_.StartLocalStreamProxy(srcUrl, entry);
                    if (!proxyUrl.empty()) {
                        state_.zipOverlayOpen = false;
                        state_.appMode = AppMode::Subtitles;
                        std::wstring vName = std::filesystem::path(entry.name).filename().wstring();
                        AttachVideoSource(proxyUrl, true, true, vName);
                        VlcLauncher::LaunchVideo(proxyUrl, activeExportedSubPath_);
                        RequestRedraw();
                    }
                } else if (entry.method == 0) {
                    state_.zipStatusText = L"Extracting " + std::filesystem::path(entry.name).filename().wstring() + L"...";
                    RequestRedraw();
                    zipInspector_.ExtractEntryAsync(srcUrl, entry, downloadDir_,
                        [this](bool ok, const std::wstring& savedPath, const std::wstring& err) {
                            {
                                std::lock_guard<std::mutex> lock(pendingMutex_);
                                pendingZipExtractPath_ = ok ? savedPath : L"";
                                pendingZipErr_ = ok ? L"" : err;
                            }
                            if (!closing_.load() && hwnd_) PostMessageW(hwnd_, WM_DROP_ZIP_EXTRACT_DONE, 0, 0);
                        });
                }
            }
            return;
        }

        // Settings overlay
        case HitTarget::SetCloseBtn:
            state_.settingsOverlayOpen = false;
            RequestRedraw();
            return;

        case HitTarget::SetLiveSyncBtn: {
            bool wantSync = !state_.liveVlcSyncConfigured;
            if (VlcLauncher::SetLiveSyncConfigured(wantSync)) {
                state_.liveVlcSyncConfigured = wantSync;
                RefreshVlcEnvironmentStatusAsync();
            }
            RequestRedraw();
            return;
        }

        case HitTarget::SetForceThemeBtn:
            state_.themeOverride = (state_.themeOverride + 1) % 3;
            UpdateThemePalette();
            ApplyWindowCornerAndTheme();
            SaveSettings();
            RequestRedraw();
            return;

        case HitTarget::SetFolderBtn:
            ChooseDownloadFolder();
            return;

        case HitTarget::SetDefaultLangBtn:
            state_.subTargetBangla = !state_.subTargetBangla;
            SaveSettings();
            RequestRedraw();
            return;

        default:
            return;
    }
}

void DropWindow::HandleMouseWheel(int delta, float, float) {
    int step = (delta > 0) ? -1 : 1;
    if (state_.zipOverlayOpen && state_.zipEntries.size() > static_cast<size_t>(kZipVisibleRows)) {
        int maxOff = static_cast<int>(state_.zipEntries.size()) - kZipVisibleRows;
        int next = std::clamp(state_.zipScrollOffset + step, 0, maxOff);
        if (next != state_.zipScrollOffset) {
            state_.zipScrollOffset = next;
            RequestRedraw();
        }
    } else if (!state_.settingsOverlayOpen && !state_.zipOverlayOpen &&
               state_.appMode == AppMode::Subtitles && state_.onlineSubs.size() > static_cast<size_t>(kSubVisibleRows)) {
        int maxOff = static_cast<int>(state_.onlineSubs.size()) - kSubVisibleRows;
        int next = std::clamp(state_.subScrollOffset + step, 0, maxOff);
        if (next != state_.subScrollOffset) {
            state_.subScrollOffset = next;
            RequestRedraw();
        }
    }
}

void DropWindow::HandleCharInput(wchar_t ch) {
    if (ch < 32 || ch == 127) return;
    if (state_.appMode == AppMode::Download && state_.inputFocused && state_.stage != AppStage::Checking) {
        if (state_.urlAllSelected) {
            state_.urlText.clear();
            state_.urlAllSelected = false;
        }
        state_.urlText.push_back(ch);
        if (state_.stage == AppStage::Ready || state_.stage == AppStage::Error) {
            state_.stage = AppStage::Idle;
            state_.errorMessage.clear();
        }
        RequestRedraw();
    } else if (state_.appMode == AppMode::Subtitles && state_.subQueryFocused) {
        if (state_.subQueryAllSelected) {
            state_.subQueryText.clear();
            state_.subQueryAllSelected = false;
        }
        state_.subQueryText.push_back(ch);
        RequestRedraw();
    }
}

bool DropWindow::HandleKeyDown(WPARAM vk) {
    bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;

    if (vk == VK_ESCAPE) {
        if (state_.settingsOverlayOpen) {
            state_.settingsOverlayOpen = false;
            RequestRedraw();
            return true;
        }
        if (state_.zipOverlayOpen) {
            state_.zipOverlayOpen = false;
            RequestRedraw();
            return true;
        }
        if (state_.urlAllSelected || state_.subQueryAllSelected) {
            state_.urlAllSelected = false;
            state_.subQueryAllSelected = false;
            RequestRedraw();
            return true;
        }
        return false;
    }

    if (ctrl && (vk == 'A' || vk == 'a')) {
        if (state_.appMode == AppMode::Download && !state_.urlText.empty()) {
            state_.inputFocused = true;
            state_.urlAllSelected = true;
            RequestRedraw();
            return true;
        }
        if (state_.appMode == AppMode::Subtitles && !state_.subQueryText.empty()) {
            state_.subQueryFocused = true;
            state_.subQueryAllSelected = true;
            RequestRedraw();
            return true;
        }
        return false;
    }

    if (ctrl && (vk == 'V' || vk == 'v')) {
        PasteFromClipboard(state_.appMode == AppMode::Download);
        return true;
    }

    if (ctrl && (vk == 'C' || vk == 'c')) {
        if (state_.appMode == AppMode::Download && !state_.urlText.empty()) {
            WriteClipboardString(hwnd_, state_.urlText);
            return true;
        }
        if (state_.appMode == AppMode::Subtitles && !state_.subQueryText.empty()) {
            WriteClipboardString(hwnd_, state_.subQueryText);
            return true;
        }
        return false;
    }

    if (vk == VK_BACK) {
        if (state_.appMode == AppMode::Download && state_.inputFocused && state_.stage != AppStage::Checking) {
            if (state_.urlAllSelected) {
                state_.urlText.clear();
                state_.urlAllSelected = false;
            } else if (!state_.urlText.empty()) {
                state_.urlText.pop_back();
            }
            if (state_.stage == AppStage::Ready || state_.stage == AppStage::Error) {
                state_.stage = AppStage::Idle;
                state_.errorMessage.clear();
            }
            RequestRedraw();
            return true;
        }
        if (state_.appMode == AppMode::Subtitles && state_.subQueryFocused) {
            if (state_.subQueryAllSelected) {
                state_.subQueryText.clear();
                state_.subQueryAllSelected = false;
            } else if (!state_.subQueryText.empty()) {
                state_.subQueryText.pop_back();
            }
            RequestRedraw();
            return true;
        }
        return false;
    }

    if (vk == VK_RETURN) {
        if (state_.appMode == AppMode::Download) {
            if (state_.stage == AppStage::Ready) StartDownloadNow(nullptr);
            else if (state_.stage == AppStage::Idle || state_.stage == AppStage::Error) TriggerLinkCheck(true);
            return true;
        }
        if (state_.appMode == AppMode::Subtitles) {
            TriggerSubtitleSearch();
            return true;
        }
    }
    return false;
}

LRESULT CALLBACK DropWindow::StaticWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    DropWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<DropWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<DropWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->HandleMessage(msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT DropWindow::HandleMessage(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd_, &ps);
            renderer_.Render(state_);
            EndPaint(hwnd_, &ps);
            return 0;
        }

        case WM_MOUSEMOVE: {
            if (!mouseTracking_) {
                TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd_, 0 };
                TrackMouseEvent(&tme);
                mouseTracking_ = true;
            }
            float dipX = PxToDip(GET_X_LPARAM(lp));
            float dipY = PxToDip(GET_Y_LPARAM(lp));
            HitTarget next = renderer_.HitTest(dipX, dipY, state_);
            if (next != state_.hovered) {
                state_.hovered = next;
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            mouseTracking_ = false;
            if (state_.hovered != HitTarget::None) {
                state_.hovered = HitTarget::None;
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return 0;

        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT) {
                if (state_.hovered == HitTarget::UrlInput || state_.hovered == HitTarget::SubQueryInput) {
                    SetCursor(LoadCursorW(nullptr, IDC_IBEAM));
                } else if (IsClickableTarget(state_.hovered)) {
                    SetCursor(LoadCursorW(nullptr, IDC_HAND));
                } else {
                    SetCursor(LoadCursorW(nullptr, IDC_ARROW));
                }
                return TRUE;
            }
            break;

        case WM_LBUTTONDOWN: {
            SetFocus(hwnd_);
            float dipX = PxToDip(GET_X_LPARAM(lp));
            float dipY = PxToDip(GET_Y_LPARAM(lp));
            HitTarget t = renderer_.HitTest(dipX, dipY, state_);
            HandleHitClick(t, dipX, dipY);
            return 0;
        }

        case WM_LBUTTONDBLCLK: {
            float dipX = PxToDip(GET_X_LPARAM(lp));
            float dipY = PxToDip(GET_Y_LPARAM(lp));
            HitTarget t = renderer_.HitTest(dipX, dipY, state_);
            if (t == HitTarget::UrlInput && !state_.urlText.empty()) {
                state_.inputFocused = true;
                state_.urlAllSelected = true;
                RequestRedraw();
            } else if (t == HitTarget::SubQueryInput && !state_.subQueryText.empty()) {
                state_.subQueryFocused = true;
                state_.subQueryAllSelected = true;
                RequestRedraw();
            }
            return 0;
        }

        case WM_RBUTTONUP: {
            float dipX = PxToDip(GET_X_LPARAM(lp));
            float dipY = PxToDip(GET_Y_LPARAM(lp));
            HitTarget t = renderer_.HitTest(dipX, dipY, state_);
            if (t == HitTarget::UrlInput || (state_.appMode == AppMode::Download && t == HitTarget::DragArea &&
                (state_.stage == AppStage::Idle || state_.stage == AppStage::Ready || state_.stage == AppStage::Error))) {
                PasteFromClipboard(true);
            } else if (t == HitTarget::SubQueryInput) {
                PasteFromClipboard(false);
            }
            return 0;
        }

        case WM_MOUSEWHEEL: {
            POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            ScreenToClient(hwnd_, &pt);
            HandleMouseWheel(GET_WHEEL_DELTA_WPARAM(wp), PxToDip(pt.x), PxToDip(pt.y));
            return 0;
        }

        case WM_KEYDOWN:
            if (HandleKeyDown(wp)) return 0;
            break;

        case WM_CHAR:
            HandleCharInput(static_cast<wchar_t>(wp));
            return 0;

        case WM_SIZE: {
            UINT w = LOWORD(lp);
            UINT h = HIWORD(lp);
            if (w > 0 && h > 0) renderer_.Resize(w, h, dpi_);
            UpdateAnimationTimer();
            UpdateVlcPollTimer();
            if (wp == SIZE_MINIMIZED && state_.stage != AppStage::Downloading) {
                SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
            }
            return 0;
        }

        case WM_ACTIVATE:
            if (LOWORD(wp) == WA_INACTIVE && !NeedsAnimation()) {
                SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
            }
            return 0;

        case WM_DPICHANGED: {
            dpi_ = static_cast<float>(HIWORD(wp));
            auto* suggested = reinterpret_cast<RECT*>(lp);
            int w = DipToPx(static_cast<float>(kDownloadWidthDip));
            int h = DipToPx(static_cast<float>(kDownloadHeightDip));
            SetWindowPos(hwnd_, nullptr, suggested->left, suggested->top, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
            RECT rc{};
            GetClientRect(hwnd_, &rc);
            renderer_.Resize(static_cast<UINT>(rc.right - rc.left), static_cast<UINT>(rc.bottom - rc.top), dpi_);
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }

        case WM_SETTINGCHANGE:
            UpdateThemePalette();
            ApplyWindowCornerAndTheme();
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;

        case WM_DROPFILES: {
            HDROP hDrop = reinterpret_cast<HDROP>(wp);
            wchar_t path[MAX_PATH]{};
            if (DragQueryFileW(hDrop, 0, path, MAX_PATH)) {
                std::wstring dropped(path);
                state_.settingsOverlayOpen = false;
                state_.zipOverlayOpen = false;
                state_.appMode = AppMode::Subtitles;
                RefreshVlcEnvironmentStatusAsync();
                if (IsSubtitleFileExtension(dropped)) {
                    if (subEngine_.LoadFromFile(dropped)) {
                        state_.onlineSubs.clear();
                        state_.subScrollOffset = 0;
                        state_.subHasLoaded = true;
                        state_.subHasBangla = subEngine_.HasBangla();
                        state_.subCueCount = subEngine_.CueCount();
                        state_.subTranslatedCount = subEngine_.TranslatedCount();
                        state_.subLoadedLabel = std::filesystem::path(dropped).filename().wstring();
                        state_.subStatusText = L"Loaded local subtitle";
                        if (state_.subTargetBangla && !state_.subHasBangla) TriggerBanglaTranslation(true);
                        else ApplyActiveSubtitleToVlc();
                        RequestRedraw();
                    }
                } else {
                    AttachVideoSource(dropped, false, true);
                }
            }
            DragFinish(hDrop);
            return 0;
        }

        case WM_TIMER:
            if (wp == kAnimTimerId) {
                StepAnimation();
                return 0;
            }
            if (wp == kVlcPollTimerId) {
                RefreshVlcEnvironmentStatusAsync();
                return 0;
            }
            break;

        case WM_DROP_LINK_CHECKED: {
            LinkInfo info{};
            {
                std::lock_guard<std::mutex> lock(pendingMutex_);
                info = pendingLinkInfo_;
            }
            if (!info.valid) {
                state_.stage = AppStage::Error;
                state_.errorMessage = info.errorMessage.empty() ? L"Link invalid or unreachable" : info.errorMessage;
                RequestRedraw();
                return 0;
            }
            state_.linkInfo = info;
            state_.stage = AppStage::Ready;
            state_.mode = (info.supportsRanges && (info.contentLength == 0 || info.contentLength >= 512 * 1024))
                ? DownloadMode::Chunk : DownloadMode::Normal;
            if (autoStartAfterCheck_) {
                autoStartAfterCheck_ = false;
                StartDownloadNow(nullptr);
            } else {
                RequestRedraw();
            }
            return 0;
        }

        case WM_DROP_PROGRESS_UPDATE: {
            ProgressSnapshot snap{};
            DownloadResumeInfo rInfo{};
            {
                std::lock_guard<std::mutex> lock(pendingMutex_);
                snap = pendingProgress_;
                rInfo = pendingResumeSnapshot_;
            }
            if (state_.stage == AppStage::Downloading) {
                state_.progress = snap;
                resumeInfo_ = rInfo;
                if (rInfo.canRangeResume && rInfo.downloadedBytes >= lastCheckpointBytes_ + kCheckpointIntervalBytes) {
                    lastCheckpointBytes_ = rInfo.downloadedBytes;
                    SaveResumeMeta(rInfo);
                }
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return 0;
        }

        case WM_DROP_DOWNLOAD_DONE: {
            DownloadStatus status{};
            DownloadResumeInfo rInfo{};
            std::wstring err;
            {
                std::lock_guard<std::mutex> lock(pendingMutex_);
                status = pendingDlStatus_;
                rInfo = pendingResumeSnapshot_;
                err = pendingError_;
            }
            if (status == DownloadStatus::Paused) {
                resumeInfo_ = rInfo;
                SaveResumeMeta(rInfo);
                state_.stage = AppStage::Paused;
                RequestRedraw();
            } else if (status == DownloadStatus::Completed) {
                StartScanAsync(rInfo.stagingPath);
            } else if (status == DownloadStatus::Cancelled) {
                ResetToIdle(false);
            } else {
                ClearResumeMeta();
                state_.stage = AppStage::Error;
                state_.errorMessage = err.empty() ? L"Download interrupted" : err;
                RequestRedraw();
            }
            return 0;
        }

        case WM_DROP_SCAN_DONE: {
            ScanOutcome outcome{};
            {
                std::lock_guard<std::mutex> lock(pendingMutex_);
                outcome = pendingScan_;
            }
            state_.scanOutcome = outcome;
            state_.stage = outcome.clean ? AppStage::Clean : AppStage::Threat;
            RequestRedraw();
            return 0;
        }

        case WM_DROP_ZIP_INSPECTED: {
            std::vector<ZipEntryInfo> entries;
            std::wstring err;
            {
                std::lock_guard<std::mutex> lock(pendingMutex_);
                entries = std::move(pendingZipEntries_);
                err = pendingZipErr_;
            }
            state_.zipLoading = false;
            state_.zipEntries = std::move(entries);
            state_.zipScrollOffset = 0;
            state_.zipStatusText = !err.empty()
                ? err
                : (state_.zipEntries.empty() ? L"No files found in ZIP" : (std::to_wstring(state_.zipEntries.size()) + L" files in ZIP"));
            RequestRedraw();
            return 0;
        }

        case WM_DROP_ZIP_EXTRACT_DONE: {
            std::wstring err, outPath;
            {
                std::lock_guard<std::mutex> lock(pendingMutex_);
                err = pendingZipErr_;
                outPath = pendingZipExtractPath_;
            }
            state_.zipStatusText = (err.empty() && !outPath.empty())
                ? (L"Saved: " + std::filesystem::path(outPath).filename().wstring())
                : (err.empty() ? L"Extraction failed" : err);
            RequestRedraw();
            return 0;
        }

        case WM_DROP_ONLINE_SUBS_READY: {
            std::wstring status;
            {
                std::lock_guard<std::mutex> lock(pendingMutex_);
                state_.onlineSubs = std::move(pendingOnlineSubs_);
                status = pendingSubStatus_;
            }
            state_.subSearching = false;
            state_.subScrollOffset = 0;
            state_.subStatusText = status;
            RequestRedraw();
            return 0;
        }

        case WM_DROP_SUB_DOWNLOAD_DONE: {
            bool ok = false;
            std::wstring name;
            {
                std::lock_guard<std::mutex> lock(pendingMutex_);
                ok = pendingApplyReadyOk_;
                name = pendingSubStatus_;
            }
            if (!ok) {
                state_.subStatusText = name.empty() ? L"Download failed" : name;
                RequestRedraw();
                return 0;
            }
            state_.onlineSubs.clear();
            state_.subScrollOffset = 0;
            state_.subHasLoaded = true;
            state_.subHasBangla = subEngine_.HasBangla();
            state_.subCueCount = subEngine_.CueCount();
            state_.subTranslatedCount = subEngine_.TranslatedCount();
            state_.subLoadedLabel = name;

            if (state_.subTargetBangla && !state_.subHasBangla) {
                TriggerBanglaTranslation(true);
            } else {
                ApplyActiveSubtitleToVlc();
            }
            RequestRedraw();
            return 0;
        }

        case WM_DROP_SUB_BATCH_READY: {
            bool doneOk = false;
            std::wstring status;
            size_t translated = 0;
            {
                std::lock_guard<std::mutex> lock(pendingMutex_);
                doneOk = pendingSubOk_;
                status = pendingSubStatus_;
                translated = pendingSubTranslatedCount_;
            }
            state_.subHasBangla = subEngine_.HasBangla();
            state_.subTranslatedCount = doneOk ? subEngine_.TranslatedCount() : translated;
            state_.subStatusText = status;
            if (doneOk) {
                state_.subTranslating = false;
                if (pendingApplyAfterTranslate_) {
                    pendingApplyAfterTranslate_ = false;
                    ApplyActiveSubtitleToVlc();
                }
            }
            RequestRedraw();
            return 0;
        }

        case WM_DROP_VLC_STATUS_READY: {
            bool installed = false, syncCfg = false;
            VlcStatus vs{};
            {
                std::lock_guard<std::mutex> lock(pendingMutex_);
                installed = pendingVlcInstalled_;
                syncCfg = pendingVlcSyncCfg_;
                vs = pendingVlcStatus_;
            }
            bool changed = (state_.vlcInstalled != installed) ||
                           (state_.liveVlcSyncConfigured != syncCfg) ||
                           (state_.vlcLiveConnected != vs.reachable) ||
                           (state_.vlcNowPlayingTitle != vs.currentTitle);
            state_.vlcInstalled = installed;
            state_.liveVlcSyncConfigured = syncCfg;
            state_.vlcLiveConnected = vs.reachable;
            state_.vlcNowPlayingTitle = vs.currentTitle;
            if (state_.subQueryText.empty() && !vs.currentTitle.empty()) {
                state_.subQueryText = SubtitleEngine::CleanTitleForQuery(std::filesystem::path(vs.currentTitle).stem().wstring());
                changed = true;
            }
            if (changed) RequestRedraw();
            return 0;
        }

        case WM_DROP_VLC_APPLY_DONE: {
            bool connected = false;
            std::wstring statusMsg;
            {
                std::lock_guard<std::mutex> lock(pendingMutex_);
                connected = pendingVlcApplyConnected_;
                statusMsg = pendingVlcApplyStatus_;
            }
            if (connected) state_.vlcLiveConnected = true;
            state_.subStatusText = statusMsg;
            RequestRedraw();
            return 0;
        }

        case WM_DESTROY:
            closing_.store(true);
            SaveSettings();
            if (animTimerActive_) { KillTimer(hwnd_, kAnimTimerId); animTimerActive_ = false; }
            if (vlcPollTimerActive_) { KillTimer(hwnd_, kVlcPollTimerId); vlcPollTimerActive_ = false; }
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

} // namespace drop
