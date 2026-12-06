#pragma once

#include "core/types.hpp"
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace drop {

class SubtitleEngine {
public:
    using BatchCallback = std::function<void(size_t translatedCount, size_t totalCount, bool finished, const std::wstring& statusText)>;
    using OnlineCallback = std::function<void(const std::vector<OnlineSubResult>& results, const std::wstring& error)>;

    SubtitleEngine() = default;
    ~SubtitleEngine();

    void Clear();
    bool LoadFromFile(const std::wstring& path);
    bool TryAutoLoadAdjacent(const std::wstring& videoPath);
    bool HasCues() const;
    bool HasBangla() const;
    size_t CueCount() const;
    size_t TranslatedCount() const;
    std::wstring ActiveFilePath() const;
    std::wstring LastTranslatedFilePath() const;
    bool ExportSrt(const std::wstring& destPath, bool useBangla) const;

    // Binary-search active cue with optional delay offset
    bool GetCueAt(int64_t timeMs, int64_t delayMs, SubtitleCue& outCue) const;

    // Translate loaded English cues into বাংলা (AI Gemini/Groq or Free fallback) with disk cache
    void TranslateToBanglaAsync(
        const PlayerSettings& settings,
        const std::wstring& videoSourceId,
        bool forceRetranslate,
        BatchCallback cb
    );

    // Search online subtitles (OpenSubtitles / YIFY public endpoints via WinHTTP)
    void SearchOnlineAsync(const std::wstring& query, OnlineCallback cb);
    bool DownloadAndLoadOnlineSub(const std::wstring& url, const std::wstring& saveHint);

    static bool ParseSrtOrVtt(const std::string& utf8Content, std::vector<SubtitleCue>& outCues);
    static bool SaveBanglaSrt(const std::wstring& path, const std::vector<SubtitleCue>& cues);
    static std::wstring CleanTitleForQuery(const std::wstring& rawTitle);

private:
    void CancelTranslation();
    static std::wstring GetSubtitleCachePath(const std::wstring& videoSourceId);

    mutable std::mutex mutex_;
    std::vector<SubtitleCue> cues_;
    std::wstring activeFilePath_;
    std::wstring lastTranslatedPath_;
    bool hasBangla_ = false;
    size_t translatedCount_ = 0;

    std::atomic<bool> cancelTranslate_{ false };
    std::thread translateThread_;
    std::thread searchThread_;
};

} // namespace drop
