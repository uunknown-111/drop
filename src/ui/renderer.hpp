#pragma once

#include "core/types.hpp"
#include <d2d1_1.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <string>
#include <vector>

namespace drop {

enum class HitTarget {
    None,
    DragArea,
    MinimizeBtn,
    CloseBtn,
    ModeDownloadTab,
    ModeSubtitlesTab,
    SettingsBtn,

    // Downloader targets
    UrlInput,
    ClearUrlBtn,
    PasteBtn,
    ModeChunkBtn,
    ModeNormalBtn,
    SafeToggleBtn,
    FolderBtn,
    DlCancelBtn,
    DlPauseBtn,
    PrimaryActionBtn,
    SecondaryActionBtn,

    // Subtitle Finder targets
    SubQueryInput,
    SubClearBtn,
    SubSearchBtn,
    SubLangBanglaBtn,
    SubLangEngBtn,
    SubBrowseSrtBtn,
    SubChooseVideoBtn,
    SubSaveBtn,
    SubPlayVlcBtn,
    SubApplyRow0,
    SubApplyRow1,
    SubApplyRow2,

    // ZIP overlay targets
    ZipCloseBtn,
    ZipActionItem0,
    ZipActionItem1,
    ZipActionItem2,
    ZipActionItem3,
    ZipActionItem4,

    // Settings overlay targets
    SetCloseBtn,
    SetLiveSyncBtn,
    SetForceThemeBtn,
    SetFolderBtn,
    SetDefaultLangBtn
};

constexpr int kSubVisibleRows = 3;
constexpr int kZipVisibleRows = 5;

struct UiLayoutRects {
    // Header
    D2D1_RECT_F modeDownloadTab{};
    D2D1_RECT_F modeSubtitlesTab{};
    D2D1_RECT_F settingsBtn{};
    D2D1_RECT_F minimizeBtn{};
    D2D1_RECT_F closeBtn{};

    // Downloader
    D2D1_RECT_F urlInput{};
    D2D1_RECT_F clearUrlBtn{};
    D2D1_RECT_F pasteBtn{};
    D2D1_RECT_F modeChunkBtn{};
    D2D1_RECT_F modeNormalBtn{};
    D2D1_RECT_F safeToggleBtn{};
    D2D1_RECT_F folderBtn{};
    D2D1_RECT_F dlCancelBtn{};
    D2D1_RECT_F dlPauseBtn{};
    D2D1_RECT_F primaryBtn{};
    D2D1_RECT_F secondaryBtn{};

    // Subtitle Finder
    D2D1_RECT_F subQueryInput{};
    D2D1_RECT_F subClearBtn{};
    D2D1_RECT_F subSearchBtn{};
    D2D1_RECT_F subLangBanglaBtn{};
    D2D1_RECT_F subLangEngBtn{};
    D2D1_RECT_F subBrowseSrtBtn{};
    D2D1_RECT_F subApplyBtns[kSubVisibleRows]{};
    D2D1_RECT_F subChooseVideoBtn{};
    D2D1_RECT_F subSaveBtn{};
    D2D1_RECT_F subPlayVlcBtn{};

    // ZIP overlay
    D2D1_RECT_F zipPanel{};
    D2D1_RECT_F zipCloseBtn{};
    D2D1_RECT_F zipActionBtns[kZipVisibleRows]{};

    // Settings overlay
    D2D1_RECT_F settingsPanel{};
    D2D1_RECT_F setCloseBtn{};
    D2D1_RECT_F setLiveSyncBtn{};
    D2D1_RECT_F setForceThemeBtn{};
    D2D1_RECT_F setFolderBtn{};
    D2D1_RECT_F setDefaultLangBtn{};
};

struct RenderState {
    AppMode appMode = AppMode::Download;
    AppStage stage = AppStage::Idle;
    DownloadMode mode = DownloadMode::Chunk;
    bool safeMode = true;
    bool inputFocused = false;
    bool urlAllSelected = false;
    HitTarget hovered = HitTarget::None;

    std::wstring urlText;
    std::wstring downloadFolderName = L"Downloads";
    LinkInfo linkInfo;
    ProgressSnapshot progress;
    ScanOutcome scanOutcome;
    std::wstring errorMessage;

    // Subtitle Finder & VLC integration state
    std::wstring subQueryText;
    bool subQueryFocused = false;
    bool subQueryAllSelected = false;
    bool subTargetBangla = true;
    bool subSearching = false;
    bool subTranslating = false;
    bool subHasLoaded = false;
    bool subHasBangla = false;
    size_t subCueCount = 0;
    size_t subTranslatedCount = 0;
    std::wstring subStatusText;
    std::wstring subLoadedLabel;
    std::vector<OnlineSubResult> onlineSubs;
    int subScrollOffset = 0;

    std::wstring attachedVideoLabel;
    bool hasAttachedVideo = false;
    bool vlcInstalled = false;
    bool vlcLiveConnected = false;
    std::wstring vlcNowPlayingTitle;
    bool liveVlcSyncConfigured = false;

    // ZIP Range Inspector overlay
    bool zipOverlayOpen = false;
    bool zipLoading = false;
    std::wstring zipStatusText;
    std::vector<ZipEntryInfo> zipEntries;
    int zipScrollOffset = 0;

    // Settings overlay
    bool settingsOverlayOpen = false;
    PlayerSettings playerSettings{};
    int themeOverride = 0; // 0 = System, 1 = Dark, 2 = Light

    // Physics / animation state
    float timeSec = 0.0f;
    float visualProgress = 0.0f;
    float waveOpacity = 0.0f;
    float shimmerPhase = 0.0f;
    float scanPhase = 0.0f;
};

class Renderer {
public:
    Renderer() = default;
    ~Renderer() = default;

    bool Initialize(HWND hwnd, float dpi);
    void Resize(UINT widthPx, UINT heightPx, float dpi);
    void SetPalette(const ThemePalette& palette);

    void Render(const RenderState& state);
    void RenderToDC(HDC hdc, const RECT& rect, const RenderState& state);
    void RenderToTarget(ID2D1RenderTarget* rt, const RenderState& state);
    void UpdateLayout(const RenderState& state);
    HitTarget HitTest(float dipX, float dipY, const RenderState& state) const;
    const UiLayoutRects& GetLayout() const { return layout_; }
    float GetViewWidthDip() const { return viewW_; }
    float GetViewHeightDip() const { return viewH_; }

private:
    bool CreateDeviceResources(HWND hwnd);
    void DiscardDeviceResources();
    void ComputeLayout(const RenderState& state) const;

    static D2D1_COLOR_F ToD2D(const ThemePalette::Color& c, float alphaMul = 1.0f);

    void DrawScene(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, const RenderState& state);
    void DrawLiquidWaves(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, const RenderState& state);
    void DrawHeader(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, const RenderState& state);
    void DrawDownloaderBody(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, const RenderState& state);
    void DrawDownloaderFooter(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, const RenderState& state);
    void DrawSubtitleFinderView(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, const RenderState& state);
    void DrawZipOverlay(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, const RenderState& state);
    void DrawSettingsOverlay(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, const RenderState& state);

    void DrawDropLogo(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, float cx, float cy, float size, D2D1_COLOR_F color);
    void DrawShieldIcon(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, float cx, float cy, float size, D2D1_COLOR_F color, bool filled);
    void DrawFolderIcon(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, float cx, float cy, float size, D2D1_COLOR_F color);
    void DrawCheckIcon(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, float cx, float cy, float size, D2D1_COLOR_F color);
    void DrawWarningIcon(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, float cx, float cy, float size, D2D1_COLOR_F color);
    void DrawGearIcon(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, float cx, float cy, float size, D2D1_COLOR_F color);

    HWND hwnd_ = nullptr;
    float dpi_ = 96.0f;
    float viewW_ = static_cast<float>(kDownloadWidthDip);
    float viewH_ = static_cast<float>(kDownloadHeightDip);
    ThemePalette palette_{};
    mutable UiLayoutRects layout_{};

    Microsoft::WRL::ComPtr<ID2D1Factory1> d2dFactory_;
    Microsoft::WRL::ComPtr<ID2D1HwndRenderTarget> rt_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
    Microsoft::WRL::ComPtr<IDWriteFactory> dwrite_;

    Microsoft::WRL::ComPtr<IDWriteTextFormat> fontBrand_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fontStatus_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fontBody_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fontBodyBold_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fontSmall_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fontSmallLeft_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fontSmallRight_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fontMetric_;
};

} // namespace drop
