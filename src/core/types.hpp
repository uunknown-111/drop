#pragma once

#include <windows.h>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace drop {

constexpr int kDownloadWidthDip  = 500;
constexpr int kDownloadHeightDip = 288;
constexpr int kFinderWidthDip    = 500;
constexpr int kFinderHeightDip   = 288;
constexpr int kMaxChunks         = 8;

// Custom WM_APP messages posted from worker threads to UI window
constexpr UINT WM_DROP_LINK_CHECKED      = WM_APP + 101;
constexpr UINT WM_DROP_PROGRESS_UPDATE   = WM_APP + 102;
constexpr UINT WM_DROP_DOWNLOAD_DONE     = WM_APP + 103;
constexpr UINT WM_DROP_SCAN_DONE         = WM_APP + 104;
constexpr UINT WM_DROP_ERROR             = WM_APP + 105;
constexpr UINT WM_DROP_SUB_BATCH_READY   = WM_APP + 106;
constexpr UINT WM_DROP_ZIP_INSPECTED     = WM_APP + 107;
constexpr UINT WM_DROP_ONLINE_SUBS_READY = WM_APP + 108;
constexpr UINT WM_DROP_ZIP_EXTRACT_DONE  = WM_APP + 109;
constexpr UINT WM_DROP_SUB_DOWNLOAD_DONE = WM_APP + 110;
constexpr UINT WM_DROP_VLC_STATUS_READY  = WM_APP + 111;
constexpr UINT WM_DROP_VLC_APPLY_DONE    = WM_APP + 112;

enum class AppMode {
    Download,
    Subtitles
};

enum class AppStage {
    Idle,
    Checking,
    Ready,
    Downloading,
    Paused,
    Scanning,
    Clean,
    Threat,
    Error
};

enum class DownloadMode {
    Chunk,
    Normal
};

enum class DownloadStatus {
    Completed,
    Paused,
    Cancelled,
    Failed
};

enum class SubtitleMode {
    BanglaAI,
    BanglaFree,
    Original,
    Off
};

enum class HwDecodeMode {
    Auto,
    D3D11VA,
    DXVA2,
    Software
};

enum class AiProvider {
    Gemini,
    Groq
};

struct ResumeChunk {
    uint64_t start = 0;
    uint64_t end = 0;
    uint64_t received = 0;
};

struct DownloadResumeInfo {
    std::wstring stagingPath;
    uint64_t totalBytes = 0;
    uint64_t downloadedBytes = 0;
    int numChunks = 1;
    std::array<ResumeChunk, kMaxChunks> chunks{};
    bool canRangeResume = false;
};

struct LinkInfo {
    bool valid = false;
    std::wstring finalUrl;
    std::wstring fileName;
    uint64_t contentLength = 0;
    bool supportsRanges = false;
    bool isVideo = false;
    bool isZip = false;
    std::wstring errorMessage;
};

struct ProgressSnapshot {
    uint64_t downloadedBytes = 0;
    uint64_t totalBytes = 0;
    double speedBytesPerSec = 0.0;
    int activeChunks = 1;
    std::array<float, kMaxChunks> chunkProgress{};
};

struct ScanOutcome {
    bool clean = true;
    bool skipped = false;
    std::wstring reason;
    std::wstring stagingPath;
    std::wstring finalPath;
};

struct TrackInfo {
    int id = -1;
    std::wstring name;
    bool selected = false;
};

struct SubtitleCue {
    int64_t startMs = 0;
    int64_t endMs = 0;
    std::wstring originalText;
    std::wstring banglaText;
};

struct OnlineSubResult {
    std::wstring title;
    std::wstring language;
    std::wstring downloadUrl;
};

struct ZipEntryInfo {
    std::wstring name;
    uint64_t compressedSize = 0;
    uint64_t uncompressedSize = 0;
    uint64_t localHeaderOffset = 0;
    uint16_t method = 0; // 0 = Store (direct seekable), 8 = Deflate
    bool isVideo = false;
};

struct HistoryEntry {
    std::wstring title;
    std::wstring source;
    std::wstring kind;     // L"video", L"stream", L"download"
    std::wstring subLang;  // L"bn", L"en", L"off"
    int64_t lastPosMs = 0;
    int64_t durationMs = 0;
    uint64_t fileSize = 0;
};

struct PlayerSettings {
    HwDecodeMode hwDecode = HwDecodeMode::Auto;
    int networkCacheMs = 1500;
    int maxVolumePct = 200;
    bool preferAiTranslate = true;
    AiProvider aiProvider = AiProvider::Gemini;
    std::wstring aiApiKey;
    float subFontSize = 20.0f;
    std::wstring aspectRatio; // empty = Default, "16:9", "4:3", "21:9"
    bool alwaysOnTop = false;
};

struct ThemePalette {
    bool isDark = true;

    struct Color {
        float r, g, b, a;
    };

    Color bg;
    Color surface;
    Color surfaceHover;
    Color inputBg;
    Color inputFocusBorder;
    Color textPrimary;
    Color textSecondary;
    Color textMuted;
    Color primaryBtnBg;
    Color primaryBtnText;
    Color pillActiveBg;
    Color pillActiveText;
    Color waveBack;
    Color waveMid;
    Color waveFront;
    Color chunkTrack;
    Color chunkFill;
    Color accentClean;
    Color accentThreat;
};

inline std::wstring FormatBytes(uint64_t bytes) {
    const wchar_t* units[] = { L"B", L"KB", L"MB", L"GB", L"TB" };
    double value = static_cast<double>(bytes);
    int idx = 0;
    while (value >= 1024.0 && idx < 4) {
        value /= 1024.0;
        ++idx;
    }
    wchar_t buf[64]{};
    if (idx == 0) {
        swprintf_s(buf, L"%llu %s", static_cast<unsigned long long>(bytes), units[idx]);
    } else {
        swprintf_s(buf, L"%.1f %s", value, units[idx]);
    }
    return buf;
}

inline std::wstring FormatSpeed(double bytesPerSec) {
    if (bytesPerSec <= 0.0) return L"0.0 MB/s";
    if (bytesPerSec >= 1024.0 * 1024.0) {
        wchar_t buf[64]{};
        swprintf_s(buf, L"%.1f MB/s", bytesPerSec / (1024.0 * 1024.0));
        return buf;
    }
    wchar_t buf[64]{};
    swprintf_s(buf, L"%.0f KB/s", bytesPerSec / 1024.0);
    return buf;
}

inline std::wstring FormatDurationMs(int64_t ms) {
    if (ms < 0) ms = 0;
    int64_t totalSec = ms / 1000;
    int64_t hrs = totalSec / 3600;
    int64_t mins = (totalSec % 3600) / 60;
    int64_t secs = totalSec % 60;
    wchar_t buf[32]{};
    if (hrs > 0) {
        swprintf_s(buf, L"%lld:%02lld:%02lld", hrs, mins, secs);
    } else {
        swprintf_s(buf, L"%02lld:%02lld", mins, secs);
    }
    return buf;
}

inline bool IsVideoFileExtension(const std::wstring& pathOrName) {
    auto dot = pathOrName.find_last_of(L'.');
    if (dot == std::wstring::npos) return false;
    std::wstring ext;
    for (size_t i = dot; i < pathOrName.size(); ++i) {
        wchar_t c = pathOrName[i];
        if (c == L'?' || c == L'#') break;
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
        ext.push_back(c);
    }
    return ext == L".mp4" || ext == L".mkv" || ext == L".webm" || ext == L".avi" ||
           ext == L".mov" || ext == L".m4v" || ext == L".ts"   || ext == L".m3u8" ||
           ext == L".flv" || ext == L".wmv";
}

inline bool IsSubtitleFileExtension(const std::wstring& pathOrName) {
    auto dot = pathOrName.find_last_of(L'.');
    if (dot == std::wstring::npos) return false;
    std::wstring ext;
    for (size_t i = dot; i < pathOrName.size(); ++i) {
        wchar_t c = pathOrName[i];
        if (c == L'?' || c == L'#') break;
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
        ext.push_back(c);
    }
    return ext == L".srt" || ext == L".vtt" || ext == L".ass" || ext == L".ssa";
}

inline bool IsZipFileExtension(const std::wstring& pathOrName) {
    auto dot = pathOrName.find_last_of(L'.');
    if (dot == std::wstring::npos) return false;
    std::wstring ext;
    for (size_t i = dot; i < pathOrName.size(); ++i) {
        wchar_t c = pathOrName[i];
        if (c == L'?' || c == L'#') break;
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
        ext.push_back(c);
    }
    return ext == L".zip";
}

} // namespace drop
