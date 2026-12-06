#pragma once

#include "core/types.hpp"
#include "net/downloader.hpp"
#include "net/zip_inspector.hpp"
#include "subtitles/sub_engine.hpp"
#include "ui/renderer.hpp"
#include "vlc/vlc_launcher.hpp"

#include <windows.h>
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace drop {

class DropWindow {
public:
    DropWindow() = default;
    ~DropWindow();

    bool Create(HINSTANCE hInstance);
    void Show(int nCmdShow);
    void OpenStartupArgument(const wchar_t* cmdLine);
    HWND GetHwnd() const { return hwnd_; }

private:
    static LRESULT CALLBACK StaticWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT HandleMessage(UINT msg, WPARAM wp, LPARAM lp);

    // Rendering & animations
    void UpdateThemePalette();
    void ApplyWindowCornerAndTheme();
    void RequestRedraw();
    bool NeedsAnimation() const;
    void UpdateAnimationTimer();
    void StepAnimation();

    // Persistence
    void LoadPersistedState();
    void SaveSettings() const;
    void SaveResumeMeta(const DownloadResumeInfo& info) const;
    void ClearResumeMeta() const;
    void UpdateFolderDisplayName();

    // Interaction helpers
    void HandleHitClick(HitTarget target, float dipX, float dipY);
    void HandleMouseWheel(int delta, float dipX, float dipY);
    void HandleCharInput(wchar_t ch);
    bool HandleKeyDown(WPARAM vk);
    void PasteFromClipboard(bool autoCheck);
    void ChooseDownloadFolder();

    // Downloader actions
    void TriggerLinkCheck(bool autoStartDownloadAfter);
    void StartDownloadNow(const DownloadResumeInfo* resumeFrom = nullptr);
    void PauseDownloadNow();
    void ResumeDownloadNow();
    void StartScanAsync(const std::wstring& stagingPath);
    void ResetToIdle(bool clearSavedUrl = true);

    // Subtitle Finder & VLC actions
    void UpdateVlcPollTimer();
    void RefreshVlcEnvironmentStatusAsync();
    void ChooseVideoFileDialog();
    void BrowseLocalSubtitleDialog();
    void AttachVideoSource(const std::wstring& source, bool isUrl, bool autoSearchSubs, const std::wstring& displayTitle = L"");
    void TriggerSubtitleSearch();
    void ApplyOnlineSubtitleRow(size_t index);
    void TriggerBanglaTranslation(bool applyAfterFinish);
    std::wstring BuildExportSubtitlePath(bool bangla) const;
    void SaveSubtitleFileToDisk();
    void PlayAttachedInVlc();
    void ApplyActiveSubtitleToVlc();

    // ZIP Range Inspector
    void OpenZipInspector(const std::wstring& url, uint64_t knownSize);

    float PxToDip(int px) const { return static_cast<float>(px) * 96.0f / (dpi_ > 0.0f ? dpi_ : 96.0f); }
    int DipToPx(float dip) const { return static_cast<int>(dip * (dpi_ > 0.0f ? dpi_ : 96.0f) / 96.0f + 0.5f); }

    HINSTANCE hInstance_ = nullptr;
    HWND hwnd_ = nullptr;
    float dpi_ = 96.0f;
    bool mouseTracking_ = false;
    ULONGLONG lastAnimTickMs_ = 0;
    bool animTimerActive_ = false;
    bool vlcPollTimerActive_ = false;

    Renderer renderer_;
    RenderState state_;
    Downloader downloader_;
    SubtitleEngine subEngine_;
    ZipInspector zipInspector_;

    std::wstring attachedVideoSource_;
    bool attachedVideoIsUrl_ = false;
    std::wstring activeExportedSubPath_;

    std::wstring downloadDir_;
    DownloadResumeInfo resumeInfo_;
    uint64_t lastCheckpointBytes_ = 0;
    bool autoStartAfterCheck_ = false;
    bool pendingApplyAfterTranslate_ = false;

    std::mutex pendingMutex_;
    LinkInfo pendingLinkInfo_;
    ProgressSnapshot pendingProgress_;
    DownloadResumeInfo pendingResumeSnapshot_;
    DownloadStatus pendingDlStatus_ = DownloadStatus::Failed;
    std::wstring pendingError_;
    ScanOutcome pendingScan_;

    std::vector<ZipEntryInfo> pendingZipEntries_;
    std::wstring pendingZipErr_;
    std::wstring pendingZipExtractPath_;

    std::vector<OnlineSubResult> pendingOnlineSubs_;
    std::wstring pendingSubStatus_;
    size_t pendingSubTranslatedCount_ = 0;
    bool pendingSubOk_ = false;
    bool pendingApplyReadyOk_ = false;

    bool pendingVlcInstalled_ = false;
    bool pendingVlcSyncCfg_ = false;
    VlcStatus pendingVlcStatus_{};
    bool pendingVlcApplyConnected_ = false;
    std::wstring pendingVlcApplyStatus_;

    std::thread scanThread_;
    std::thread subDlThread_;
    std::thread vlcPollThread_;
    std::thread vlcApplyThread_;
    std::atomic<bool> vlcPollBusy_{ false };
    std::atomic<bool> closing_{ false };
};

} // namespace drop
