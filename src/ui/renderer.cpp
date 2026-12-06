#include "ui/renderer.hpp"
#include <algorithm>
#include <cmath>
#include <cwchar>

namespace drop {

namespace {
constexpr float kPi = 3.14159265358979323846f;

bool PtInRectF(const D2D1_RECT_F& r, float x, float y) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

std::wstring GetInlineStatusText(const RenderState& s) {
    if (s.settingsOverlayOpen) return L"Settings";
    if (s.zipOverlayOpen) return L"ZIP Range Inspector";
    if (s.appMode == AppMode::Subtitles) {
        if (!s.subStatusText.empty()) return s.subStatusText;
        if (s.subTranslating) return L"Translating to বাংলা...";
        if (s.subSearching) return L"Searching OpenSubtitles...";
        if (s.vlcLiveConnected) return L"Live VLC connected";
        return s.vlcInstalled ? L"VLC ready" : L"VLC not installed";
    }
    switch (s.stage) {
        case AppStage::Idle:        return L"Ready for link";
        case AppStage::Checking:    return L"Checking link...";
        case AppStage::Ready:
            if (s.linkInfo.isVideo) return L"Video ready";
            if (s.linkInfo.isZip)   return L"ZIP ready";
            return L"Link ready";
        case AppStage::Downloading: return s.mode == DownloadMode::Chunk ? L"Chunk downloading..." : L"Downloading...";
        case AppStage::Paused:      return L"Paused";
        case AppStage::Scanning:    return L"Scanning in Temp...";
        case AppStage::Clean:       return L"Saved to " + (s.downloadFolderName.empty() ? L"Downloads" : s.downloadFolderName);
        case AppStage::Threat:      return L"Threat detected";
        case AppStage::Error:       return L"Failed";
    }
    return L"";
}
} // namespace

D2D1_COLOR_F Renderer::ToD2D(const ThemePalette::Color& c, float alphaMul) {
    return D2D1::ColorF(c.r, c.g, c.b, std::clamp(c.a * alphaMul, 0.0f, 1.0f));
}

bool Renderer::Initialize(HWND hwnd, float dpi) {
    hwnd_ = hwnd;
    dpi_ = dpi;

    D2D1_FACTORY_OPTIONS opts{};
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &opts, &d2dFactory_))) {
        return false;
    }
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf())))) {
        return false;
    }

    auto makeFont = [&](const wchar_t* family, float size, DWRITE_FONT_WEIGHT weight,
                        DWRITE_TEXT_ALIGNMENT align, Microsoft::WRL::ComPtr<IDWriteTextFormat>& out) {
        dwrite_->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                                  DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &out);
        if (out) {
            out->SetTextAlignment(align);
            out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            DWRITE_TRIMMING trim{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
            Microsoft::WRL::ComPtr<IDWriteInlineObject> ellipsis;
            dwrite_->CreateEllipsisTrimmingSign(out.Get(), &ellipsis);
            out->SetTrimming(&trim, ellipsis.Get());
        }
    };

    makeFont(L"Segoe UI Variable Display", 15.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING,  fontBrand_);
    makeFont(L"Segoe UI Variable Text",    11.5f, DWRITE_FONT_WEIGHT_NORMAL,    DWRITE_TEXT_ALIGNMENT_LEADING,  fontStatus_);
    makeFont(L"Segoe UI Variable Text",    13.0f, DWRITE_FONT_WEIGHT_NORMAL,    DWRITE_TEXT_ALIGNMENT_LEADING,  fontBody_);
    makeFont(L"Segoe UI Variable Text",    13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING,  fontBodyBold_);
    makeFont(L"Segoe UI Variable Text",    11.5f, DWRITE_FONT_WEIGHT_MEDIUM,    DWRITE_TEXT_ALIGNMENT_CENTER,   fontSmall_);
    makeFont(L"Segoe UI Variable Text",    11.5f, DWRITE_FONT_WEIGHT_MEDIUM,    DWRITE_TEXT_ALIGNMENT_LEADING,  fontSmallLeft_);
    makeFont(L"Segoe UI Variable Text",    11.5f, DWRITE_FONT_WEIGHT_MEDIUM,    DWRITE_TEXT_ALIGNMENT_TRAILING, fontSmallRight_);
    makeFont(L"Segoe UI Variable Display", 22.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_TRAILING, fontMetric_);

    return CreateDeviceResources(hwnd);
}

bool Renderer::CreateDeviceResources(HWND hwnd) {
    if (rt_) return true;

    RECT rc{};
    GetClientRect(hwnd, &rc);
    UINT wPx = std::max<UINT>(1, static_cast<UINT>(rc.right - rc.left));
    UINT hPx = std::max<UINT>(1, static_cast<UINT>(rc.bottom - rc.top));
    viewW_ = static_cast<float>(wPx) * 96.0f / std::max(96.0f, dpi_);
    viewH_ = static_cast<float>(hPx) * 96.0f / std::max(96.0f, dpi_);

    D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties();
    rtProps.dpiX = dpi_;
    rtProps.dpiY = dpi_;

    HRESULT hr = d2dFactory_->CreateHwndRenderTarget(
        rtProps,
        D2D1::HwndRenderTargetProperties(hwnd, D2D1::SizeU(wPx, hPx), D2D1_PRESENT_OPTIONS_NONE),
        &rt_
    );
    if (FAILED(hr)) return false;

    rt_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    rt_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    hr = rt_->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f), &brush_);
    return SUCCEEDED(hr);
}

void Renderer::DiscardDeviceResources() {
    brush_.Reset();
    rt_.Reset();
}

void Renderer::Resize(UINT widthPx, UINT heightPx, float dpi) {
    dpi_ = dpi;
    UINT w = std::max<UINT>(1, widthPx);
    UINT h = std::max<UINT>(1, heightPx);
    viewW_ = static_cast<float>(w) * 96.0f / std::max(96.0f, dpi_);
    viewH_ = static_cast<float>(h) * 96.0f / std::max(96.0f, dpi_);
    if (rt_) {
        rt_->SetDpi(dpi_, dpi_);
        rt_->Resize(D2D1::SizeU(w, h));
    }
}

void Renderer::UpdateLayout(const RenderState& state) {
    ComputeLayout(state);
}

void Renderer::SetPalette(const ThemePalette& palette) {
    palette_ = palette;
}

void Renderer::ComputeLayout(const RenderState& state) const {
    const float W = viewW_;
    const float H = viewH_;
    const float pad = 18.0f;

    // Header buttons
    layout_.closeBtn    = D2D1::RectF(W - pad - 26.0f, 14.0f, W - pad, 40.0f);
    layout_.minimizeBtn = D2D1::RectF(W - pad - 56.0f, 14.0f, W - pad - 30.0f, 40.0f);
    layout_.settingsBtn = D2D1::RectF(W - pad - 88.0f, 14.0f, W - pad - 60.0f, 40.0f);

    // Header pill [Download | Subtitles] anchored neatly left of Settings
    float pillW = 156.0f;
    float pillLeft = std::max(216.0f, W - pad - 96.0f - pillW);
    layout_.modeDownloadTab  = D2D1::RectF(pillLeft + 3.0f,  16.0f, pillLeft + 77.0f,  38.0f);
    layout_.modeSubtitlesTab = D2D1::RectF(pillLeft + 77.0f, 16.0f, pillLeft + 153.0f, 38.0f);

    // Downloader layout (500x288)
    layout_.urlInput = D2D1::RectF(pad, 62.0f, W - pad, 104.0f);
    layout_.pasteBtn = D2D1::RectF(W - pad - 58.0f, 69.0f, W - pad - 7.0f, 97.0f);
    layout_.clearUrlBtn = D2D1::RectF(W - pad - 86.0f, 69.0f, W - pad - 62.0f, 97.0f);

    const float footY1 = H - 52.0f;
    const float footY2 = H - 18.0f;
    bool hasSpecialAction = (state.stage == AppStage::Ready && (state.linkInfo.isVideo || state.linkInfo.isZip));

    if (hasSpecialAction) {
        layout_.modeChunkBtn  = D2D1::RectF(pad + 3.0f,   footY1 + 3.0f, pad + 56.0f,  footY2 - 3.0f);
        layout_.modeNormalBtn = D2D1::RectF(pad + 58.0f,  footY1 + 3.0f, pad + 114.0f, footY2 - 3.0f);
        layout_.safeToggleBtn = D2D1::RectF(pad + 120.0f, footY1, pad + 174.0f, footY2);
        layout_.folderBtn     = D2D1::RectF(pad + 180.0f, footY1, pad + 260.0f, footY2);
        layout_.secondaryBtn  = D2D1::RectF(W - pad - 196.0f, footY1, W - pad - 102.0f, footY2);
        layout_.primaryBtn    = D2D1::RectF(W - pad - 96.0f,  footY1, W - pad,          footY2);
    } else {
        layout_.modeChunkBtn  = D2D1::RectF(pad + 3.0f,   footY1 + 3.0f, pad + 64.0f,  footY2 - 3.0f);
        layout_.modeNormalBtn = D2D1::RectF(pad + 66.0f,  footY1 + 3.0f, pad + 129.0f, footY2 - 3.0f);
        layout_.safeToggleBtn = D2D1::RectF(pad + 138.0f, footY1, pad + 200.0f, footY2);
        layout_.folderBtn     = D2D1::RectF(pad + 208.0f, footY1, pad + 310.0f, footY2);
        layout_.primaryBtn    = D2D1::RectF(W - pad - 116.0f, footY1, W - pad, footY2);
        layout_.secondaryBtn  = D2D1::RectF(W - pad - 234.0f, footY1, W - pad - 124.0f, footY2);
    }
    layout_.dlCancelBtn  = D2D1::RectF(W - pad - 184.0f, footY1, W - pad - 104.0f, footY2);
    layout_.dlPauseBtn   = D2D1::RectF(W - pad - 96.0f,  footY1, W - pad,          footY2);

    // Subtitle Finder compact layout (fixed 500x288)
    layout_.subSearchBtn  = D2D1::RectF(W - pad - 82.0f, 52.0f, W - pad, 86.0f);
    layout_.subQueryInput = D2D1::RectF(pad, 52.0f, layout_.subSearchBtn.left - 8.0f, 86.0f);
    layout_.subClearBtn   = D2D1::RectF(layout_.subQueryInput.right - 28.0f, 57.0f, layout_.subQueryInput.right - 4.0f, 81.0f);

    layout_.subLangBanglaBtn = D2D1::RectF(pad + 3.0f,   95.0f, pad + 82.0f,  115.0f);
    layout_.subLangEngBtn    = D2D1::RectF(pad + 84.0f,  95.0f, pad + 148.0f, 115.0f);
    layout_.subBrowseSrtBtn  = D2D1::RectF(pad + 156.0f, 92.0f, pad + 240.0f, 118.0f);

    float rowTop = 128.0f;
    for (int i = 0; i < kSubVisibleRows; ++i) {
        layout_.subApplyBtns[i] = D2D1::RectF(W - pad - 104.0f, rowTop + i * 33.0f + 3.0f,
                                              W - pad - 6.0f,   rowTop + i * 33.0f + 26.0f);
    }

    const float subFootY1 = H - 46.0f;
    const float subFootY2 = H - 16.0f;
    layout_.subPlayVlcBtn     = D2D1::RectF(W - pad - 98.0f,  subFootY1, W - pad,          subFootY2);
    layout_.subSaveBtn        = D2D1::RectF(W - pad - 178.0f, subFootY1, W - pad - 104.0f, subFootY2);
    layout_.subChooseVideoBtn = D2D1::RectF(W - pad - 258.0f, subFootY1, W - pad - 184.0f, subFootY2);

    // ZIP overlay (fixed 500x288)
    layout_.zipPanel = D2D1::RectF(pad, 48.0f, W - pad, H - 14.0f);
    layout_.zipCloseBtn = D2D1::RectF(layout_.zipPanel.right - 68.0f, layout_.zipPanel.top + 8.0f,
                                      layout_.zipPanel.right - 12.0f, layout_.zipPanel.top + 32.0f);
    float zTop = layout_.zipPanel.top + 42.0f;
    for (int i = 0; i < kZipVisibleRows; ++i) {
        layout_.zipActionBtns[i] = D2D1::RectF(layout_.zipPanel.right - 106.0f, zTop + i * 33.0f + 2.0f,
                                               layout_.zipPanel.right - 12.0f,  zTop + i * 33.0f + 26.0f);
    }

    // Settings overlay (fixed 500x288, clean 4-row single column, zero API key clutter)
    layout_.settingsPanel = D2D1::RectF(pad, 48.0f, W - pad, H - 14.0f);
    layout_.setCloseBtn = D2D1::RectF(layout_.settingsPanel.right - 68.0f, layout_.settingsPanel.top + 8.0f,
                                      layout_.settingsPanel.right - 12.0f, layout_.settingsPanel.top + 32.0f);

    float sR = layout_.settingsPanel.right - 14.0f;
    float y0 = layout_.settingsPanel.top + 42.0f;
    float rowStep = 36.0f;
    auto mkRightBtn = [&](int row, float w) {
        float y = y0 + row * rowStep;
        return D2D1::RectF(sR - w, y, sR, y + 26.0f);
    };

    layout_.setLiveSyncBtn    = mkRightBtn(0, 146.0f);
    layout_.setForceThemeBtn  = mkRightBtn(1, 146.0f);
    layout_.setFolderBtn      = mkRightBtn(2, 146.0f);
    layout_.setDefaultLangBtn = mkRightBtn(3, 146.0f);
}

HitTarget Renderer::HitTest(float x, float y, const RenderState& state) const {
    ComputeLayout(state);

    if (PtInRectF(layout_.closeBtn, x, y))         return HitTarget::CloseBtn;
    if (PtInRectF(layout_.minimizeBtn, x, y))      return HitTarget::MinimizeBtn;
    if (PtInRectF(layout_.settingsBtn, x, y))      return HitTarget::SettingsBtn;
    if (PtInRectF(layout_.modeDownloadTab, x, y))  return HitTarget::ModeDownloadTab;
    if (PtInRectF(layout_.modeSubtitlesTab, x, y)) return HitTarget::ModeSubtitlesTab;

    if (state.settingsOverlayOpen) {
        if (PtInRectF(layout_.setCloseBtn, x, y))       return HitTarget::SetCloseBtn;
        if (PtInRectF(layout_.setLiveSyncBtn, x, y))    return HitTarget::SetLiveSyncBtn;
        if (PtInRectF(layout_.setForceThemeBtn, x, y))  return HitTarget::SetForceThemeBtn;
        if (PtInRectF(layout_.setFolderBtn, x, y))      return HitTarget::SetFolderBtn;
        if (PtInRectF(layout_.setDefaultLangBtn, x, y)) return HitTarget::SetDefaultLangBtn;
        return (y < 48.0f) ? HitTarget::DragArea : HitTarget::None;
    }

    if (state.zipOverlayOpen) {
        if (PtInRectF(layout_.zipCloseBtn, x, y)) return HitTarget::ZipCloseBtn;
        for (int i = 0; i < kZipVisibleRows; ++i) {
            if (static_cast<size_t>(state.zipScrollOffset + i) < state.zipEntries.size() &&
                PtInRectF(layout_.zipActionBtns[i], x, y)) {
                return static_cast<HitTarget>(static_cast<int>(HitTarget::ZipActionItem0) + i);
            }
        }
        return (y < 48.0f) ? HitTarget::DragArea : HitTarget::None;
    }

    if (state.appMode == AppMode::Subtitles) {
        if (!state.subQueryText.empty() && PtInRectF(layout_.subClearBtn, x, y)) return HitTarget::SubClearBtn;
        if (PtInRectF(layout_.subQueryInput, x, y))     return HitTarget::SubQueryInput;
        if (PtInRectF(layout_.subSearchBtn, x, y))      return HitTarget::SubSearchBtn;
        if (PtInRectF(layout_.subLangBanglaBtn, x, y))  return HitTarget::SubLangBanglaBtn;
        if (PtInRectF(layout_.subLangEngBtn, x, y))     return HitTarget::SubLangEngBtn;
        if (PtInRectF(layout_.subBrowseSrtBtn, x, y))   return HitTarget::SubBrowseSrtBtn;
        if (PtInRectF(layout_.subChooseVideoBtn, x, y)) return HitTarget::SubChooseVideoBtn;
        if (PtInRectF(layout_.subSaveBtn, x, y))        return HitTarget::SubSaveBtn;
        if (PtInRectF(layout_.subPlayVlcBtn, x, y))     return HitTarget::SubPlayVlcBtn;
        for (int i = 0; i < kSubVisibleRows; ++i) {
            if (static_cast<size_t>(state.subScrollOffset + i) < state.onlineSubs.size() &&
                PtInRectF(layout_.subApplyBtns[i], x, y)) {
                return static_cast<HitTarget>(static_cast<int>(HitTarget::SubApplyRow0) + i);
            }
        }
        return (y < 48.0f) ? HitTarget::DragArea : HitTarget::None;
    }

    // Downloader mode
    if (state.stage == AppStage::Idle || state.stage == AppStage::Ready || state.stage == AppStage::Error) {
        if (!state.urlText.empty() && PtInRectF(layout_.clearUrlBtn, x, y)) return HitTarget::ClearUrlBtn;
        if (PtInRectF(layout_.pasteBtn, x, y))      return HitTarget::PasteBtn;
        if (PtInRectF(layout_.urlInput, x, y))      return HitTarget::UrlInput;
        if (PtInRectF(layout_.modeChunkBtn, x, y))  return HitTarget::ModeChunkBtn;
        if (PtInRectF(layout_.modeNormalBtn, x, y)) return HitTarget::ModeNormalBtn;
        if (PtInRectF(layout_.safeToggleBtn, x, y)) return HitTarget::SafeToggleBtn;
        if (PtInRectF(layout_.folderBtn, x, y))     return HitTarget::FolderBtn;
        if (PtInRectF(layout_.primaryBtn, x, y))    return HitTarget::PrimaryActionBtn;
        if (state.stage == AppStage::Ready && (state.linkInfo.isVideo || state.linkInfo.isZip) &&
            PtInRectF(layout_.secondaryBtn, x, y)) {
            return HitTarget::SecondaryActionBtn;
        }
    } else if (state.stage == AppStage::Checking) {
        if (PtInRectF(layout_.primaryBtn, x, y)) return HitTarget::PrimaryActionBtn;
    } else if (state.stage == AppStage::Downloading || state.stage == AppStage::Paused) {
        if (PtInRectF(layout_.dlPauseBtn, x, y))  return HitTarget::DlPauseBtn;
        if (PtInRectF(layout_.dlCancelBtn, x, y)) return HitTarget::DlCancelBtn;
    } else if (state.stage == AppStage::Clean || state.stage == AppStage::Threat) {
        if (PtInRectF(layout_.primaryBtn, x, y))   return HitTarget::PrimaryActionBtn;
        if (PtInRectF(layout_.secondaryBtn, x, y)) return HitTarget::SecondaryActionBtn;
    }

    return HitTarget::DragArea;
}

void Renderer::Render(const RenderState& state) {
    if (!CreateDeviceResources(hwnd_)) return;
    DrawScene(rt_.Get(), brush_.Get(), state);
    HRESULT hr = rt_->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) DiscardDeviceResources();
}

void Renderer::RenderToDC(HDC hdc, const RECT& rect, const RenderState& state) {
    if (!d2dFactory_ || !hdc) return;
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
        dpi_, dpi_
    );
    Microsoft::WRL::ComPtr<ID2D1DCRenderTarget> dcRt;
    if (FAILED(d2dFactory_->CreateDCRenderTarget(&props, &dcRt))) return;
    if (FAILED(dcRt->BindDC(hdc, &rect))) return;

    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> dcBrush;
    if (FAILED(dcRt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f), &dcBrush))) return;

    dcRt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    dcRt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    DrawScene(dcRt.Get(), dcBrush.Get(), state);
    dcRt->EndDraw();
}

void Renderer::RenderToTarget(ID2D1RenderTarget* rt, const RenderState& state) {
    if (!rt) return;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> b;
    if (FAILED(rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f), &b))) return;
    rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    DrawScene(rt, b.Get(), state);
    rt->EndDraw();
}

void Renderer::DrawScene(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, const RenderState& state) {
    ComputeLayout(state);

    rt->BeginDraw();
    rt->Clear(ToD2D(palette_.bg));

    if (state.appMode == AppMode::Download && state.waveOpacity > 0.005f &&
        !state.settingsOverlayOpen && !state.zipOverlayOpen) {
        DrawLiquidWaves(rt, brush, state);
    }

    DrawHeader(rt, brush, state);

    if (state.settingsOverlayOpen) {
        DrawSettingsOverlay(rt, brush, state);
    } else if (state.zipOverlayOpen) {
        DrawZipOverlay(rt, brush, state);
    } else if (state.appMode == AppMode::Subtitles) {
        DrawSubtitleFinderView(rt, brush, state);
    } else {
        DrawDownloaderBody(rt, brush, state);
        DrawDownloaderFooter(rt, brush, state);
    }
}

void Renderer::DrawLiquidWaves(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, const RenderState& state) {
    const float W = viewW_;
    const float H = viewH_;
    float level = std::clamp(state.visualProgress, 0.0f, 1.0f);
    float baseY = H + 10.0f - level * (H + 16.0f);
    float edgeDamp = std::sin(std::clamp(level, 0.03f, 0.97f) * kPi);
    float baseAmp = (state.mode == DownloadMode::Chunk ? 8.5f : 5.5f) * (0.45f + 0.55f * edgeDamp);
    float speedMul = (state.mode == DownloadMode::Chunk) ? 2.8f : 1.75f;

    struct WaveSpec { ThemePalette::Color color; float ampMul; float freq; float speed; float phase; float yOff; };
    WaveSpec layers[3] = {
        { palette_.waveBack,  1.15f, 0.0155f, speedMul * 0.72f, 0.0f, -6.0f },
        { palette_.waveMid,   0.95f, 0.0195f, -speedMul * 0.95f, 1.8f, -2.0f },
        { palette_.waveFront, 0.80f, 0.0235f, speedMul * 1.25f, 3.5f,  2.0f },
    };

    constexpr int kSteps = 32;
    const float dx = W / static_cast<float>(kSteps);
    Microsoft::WRL::ComPtr<ID2D1Factory> factory;
    rt->GetFactory(&factory);
    if (!factory) return;

    for (const auto& layer : layers) {
        Microsoft::WRL::ComPtr<ID2D1PathGeometry> path;
        if (FAILED(factory->CreatePathGeometry(&path))) continue;
        Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
        if (FAILED(path->Open(&sink))) continue;

        float amp = baseAmp * layer.ampMul;
        float t = state.timeSec * layer.speed + layer.phase;
        sink->BeginFigure(D2D1::Point2F(0.0f, baseY + layer.yOff + std::sin(t) * amp), D2D1_FIGURE_BEGIN_FILLED);
        for (int i = 1; i <= kSteps; ++i) {
            float x = static_cast<float>(i) * dx;
            float y = baseY + layer.yOff + std::sin(x * layer.freq + t) * amp +
                      std::cos(x * layer.freq * 0.55f - t * 0.7f) * (amp * 0.35f);
            sink->AddLine(D2D1::Point2F(x, y));
        }
        sink->AddLine(D2D1::Point2F(W, H + 4.0f));
        sink->AddLine(D2D1::Point2F(0.0f, H + 4.0f));
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        sink->Close();

        brush->SetColor(ToD2D(layer.color, state.waveOpacity));
        rt->FillGeometry(path.Get(), brush);
    }
}

void Renderer::DrawHeader(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, const RenderState& state) {
    const float pad = 20.0f;
    DrawDropLogo(rt, brush, pad + 7.5f, 27.0f, 14.0f, ToD2D(palette_.textPrimary));

    brush->SetColor(ToD2D(palette_.textPrimary));
    D2D1_RECT_F brandRect = D2D1::RectF(pad + 19.0f, 13.0f, pad + 64.0f, 41.0f);
    rt->DrawTextW(L"Drop", 4, fontBrand_.Get(), brandRect, brush);

    ThemePalette::Color dotCol = palette_.textMuted;
    if (state.stage == AppStage::Ready || state.stage == AppStage::Downloading || state.stage == AppStage::Scanning ||
        (state.appMode == AppMode::Subtitles && (state.vlcLiveConnected || state.subHasLoaded))) {
        dotCol = palette_.accentClean;
    } else if (state.stage == AppStage::Clean) {
        dotCol = palette_.accentClean;
    } else if (state.stage == AppStage::Threat || state.stage == AppStage::Error ||
               (state.appMode == AppMode::Subtitles && !state.vlcInstalled)) {
        dotCol = palette_.accentThreat;
    }

    float pulse = 1.0f;
    if (state.stage == AppStage::Checking || state.stage == AppStage::Downloading || state.stage == AppStage::Scanning ||
        state.subSearching || state.subTranslating) {
        pulse = 0.50f + 0.50f * std::sin(state.timeSec * 5.0f);
        dotCol = palette_.textPrimary;
    }
    brush->SetColor(ToD2D(dotCol, pulse));
    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(pad + 64.0f, 27.5f), 2.7f, 2.7f), brush);

    std::wstring status = GetInlineStatusText(state);
    float statusMaxX = layout_.modeDownloadTab.left - 12.0f;
    if (statusMaxX > pad + 74.0f) {
        brush->SetColor(ToD2D(palette_.textSecondary));
        D2D1_RECT_F statusRect = D2D1::RectF(pad + 73.0f, 13.0f, statusMaxX, 41.0f);
        rt->DrawTextW(status.c_str(), static_cast<UINT32>(status.size()), fontStatus_.Get(), statusRect, brush);
    }

    // Centered [Download | Subtitles] pill
    D2D1_RECT_F segBg = D2D1::RectF(layout_.modeDownloadTab.left - 3.0f, layout_.modeDownloadTab.top - 3.0f,
                                    layout_.modeSubtitlesTab.right + 3.0f, layout_.modeSubtitlesTab.bottom + 3.0f);
    brush->SetColor(ToD2D(palette_.surface));
    rt->FillRoundedRectangle(D2D1::RoundedRect(segBg, 9.0f, 9.0f), brush);

    D2D1_RECT_F activeTab = (state.appMode == AppMode::Download) ? layout_.modeDownloadTab : layout_.modeSubtitlesTab;
    brush->SetColor(ToD2D(palette_.pillActiveBg));
    rt->FillRoundedRectangle(D2D1::RoundedRect(activeTab, 6.5f, 6.5f), brush);

    brush->SetColor(ToD2D(state.appMode == AppMode::Download ? palette_.pillActiveText : palette_.textSecondary));
    rt->DrawTextW(L"Download", 8, fontSmall_.Get(), layout_.modeDownloadTab, brush);
    brush->SetColor(ToD2D(state.appMode == AppMode::Subtitles ? palette_.pillActiveText : palette_.textSecondary));
    rt->DrawTextW(L"Subtitles", 9, fontSmall_.Get(), layout_.modeSubtitlesTab, brush);

    if (state.hovered == HitTarget::SettingsBtn || state.settingsOverlayOpen) {
        brush->SetColor(ToD2D(palette_.surfaceHover));
        rt->FillRoundedRectangle(D2D1::RoundedRect(layout_.settingsBtn, 7.0f, 7.0f), brush);
    }
    DrawGearIcon(rt, brush,
                 (layout_.settingsBtn.left + layout_.settingsBtn.right) * 0.5f,
                 (layout_.settingsBtn.top + layout_.settingsBtn.bottom) * 0.5f,
                 12.5f,
                 ToD2D((state.hovered == HitTarget::SettingsBtn || state.settingsOverlayOpen) ? palette_.textPrimary : palette_.textSecondary));

    if (state.hovered == HitTarget::MinimizeBtn) {
        brush->SetColor(ToD2D(palette_.surfaceHover));
        rt->FillRoundedRectangle(D2D1::RoundedRect(layout_.minimizeBtn, 7.0f, 7.0f), brush);
    }
    brush->SetColor(ToD2D(state.hovered == HitTarget::MinimizeBtn ? palette_.textPrimary : palette_.textSecondary));
    float mx = (layout_.minimizeBtn.left + layout_.minimizeBtn.right) * 0.5f;
    float my = (layout_.minimizeBtn.top + layout_.minimizeBtn.bottom) * 0.5f;
    rt->DrawLine(D2D1::Point2F(mx - 5.0f, my), D2D1::Point2F(mx + 5.0f, my), brush, 1.5f);

    if (state.hovered == HitTarget::CloseBtn) {
        brush->SetColor(ToD2D(palette_.surfaceHover));
        rt->FillRoundedRectangle(D2D1::RoundedRect(layout_.closeBtn, 7.0f, 7.0f), brush);
    }
    brush->SetColor(ToD2D(state.hovered == HitTarget::CloseBtn ? palette_.textPrimary : palette_.textSecondary));
    float cx = (layout_.closeBtn.left + layout_.closeBtn.right) * 0.5f;
    float cy = (layout_.closeBtn.top + layout_.closeBtn.bottom) * 0.5f;
    rt->DrawLine(D2D1::Point2F(cx - 4.5f, cy - 4.5f), D2D1::Point2F(cx + 4.5f, cy + 4.5f), brush, 1.5f);
    rt->DrawLine(D2D1::Point2F(cx + 4.5f, cy - 4.5f), D2D1::Point2F(cx - 4.5f, cy + 4.5f), brush, 1.5f);
}

void Renderer::DrawDownloaderBody(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, const RenderState& state) {
    const float W = viewW_;
    const float pad = 20.0f;

    if (state.stage == AppStage::Idle || state.stage == AppStage::Checking ||
        state.stage == AppStage::Ready || state.stage == AppStage::Error) {
        brush->SetColor(ToD2D(palette_.inputBg));
        rt->FillRoundedRectangle(D2D1::RoundedRect(layout_.urlInput, 11.0f, 11.0f), brush);

        if (state.inputFocused) {
            brush->SetColor(ToD2D(palette_.inputFocusBorder));
            rt->DrawRoundedRectangle(D2D1::RoundedRect(layout_.urlInput, 11.0f, 11.0f), brush, 1.2f);
        }

        float textRightLimit = state.urlText.empty() ? (layout_.pasteBtn.left - 8.0f) : (layout_.clearUrlBtn.left - 6.0f);
        D2D1_RECT_F textRect = D2D1::RectF(layout_.urlInput.left + 14.0f, layout_.urlInput.top,
                                           std::max(layout_.urlInput.left + 40.0f, textRightLimit), layout_.urlInput.bottom);

        if (state.urlText.empty()) {
            brush->SetColor(ToD2D(palette_.textMuted));
            const wchar_t* ph = L"Paste URL, or drop a video / .zip / .srt anywhere...";
            rt->DrawTextW(ph, static_cast<UINT32>(wcslen(ph)), fontBody_.Get(), textRect, brush);
        } else {
            std::wstring display = state.urlText;
            if (display.size() > 46) display = L"..." + display.substr(display.size() - 43);

            if (state.urlAllSelected) {
                Microsoft::WRL::ComPtr<IDWriteTextLayout> tl;
                float maxW = std::max(1.0f, textRect.right - textRect.left);
                float maxH = std::max(1.0f, textRect.bottom - textRect.top);
                if (SUCCEEDED(dwrite_->CreateTextLayout(display.c_str(), static_cast<UINT32>(display.size()),
                                                        fontBody_.Get(), maxW, maxH, &tl))) {
                    DWRITE_TEXT_METRICS metrics{};
                    if (SUCCEEDED(tl->GetMetrics(&metrics))) {
                        float selW = std::min(maxW, metrics.widthIncludingTrailingWhitespace + 6.0f);
                        float midY = (textRect.top + textRect.bottom) * 0.5f;
                        brush->SetColor(ToD2D(palette_.textPrimary, 0.18f));
                        rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(textRect.left - 2.0f, midY - 11.0f, textRect.left + selW, midY + 11.0f), 4.0f, 4.0f), brush);
                    }
                }
            }

            brush->SetColor(ToD2D(palette_.textPrimary));
            rt->DrawTextW(display.c_str(), static_cast<UINT32>(display.size()), fontBody_.Get(), textRect, brush);

            if (state.inputFocused && state.stage != AppStage::Checking && !state.urlAllSelected) {
                Microsoft::WRL::ComPtr<IDWriteTextLayout> tl;
                float maxW = std::max(1.0f, textRect.right - textRect.left);
                float maxH = std::max(1.0f, textRect.bottom - textRect.top);
                if (SUCCEEDED(dwrite_->CreateTextLayout(display.c_str(), static_cast<UINT32>(display.size()),
                                                        fontBody_.Get(), maxW, maxH, &tl))) {
                    DWRITE_TEXT_METRICS metrics{};
                    if (SUCCEEDED(tl->GetMetrics(&metrics))) {
                        float caretX = std::min(textRect.right - 2.0f, textRect.left + metrics.widthIncludingTrailingWhitespace + 1.5f);
                        float midY = (textRect.top + textRect.bottom) * 0.5f;
                        rt->DrawLine(D2D1::Point2F(caretX, midY - 8.5f), D2D1::Point2F(caretX, midY + 8.5f), brush, 1.3f);
                    }
                }
            }

            if (state.hovered == HitTarget::ClearUrlBtn) {
                brush->SetColor(ToD2D(palette_.surfaceHover));
                rt->FillRoundedRectangle(D2D1::RoundedRect(layout_.clearUrlBtn, 6.0f, 6.0f), brush);
            }
            brush->SetColor(ToD2D(palette_.textSecondary));
            float clx = (layout_.clearUrlBtn.left + layout_.clearUrlBtn.right) * 0.5f;
            float cly = (layout_.clearUrlBtn.top + layout_.clearUrlBtn.bottom) * 0.5f;
            rt->DrawLine(D2D1::Point2F(clx - 3.5f, cly - 3.5f), D2D1::Point2F(clx + 3.5f, cly + 3.5f), brush, 1.3f);
            rt->DrawLine(D2D1::Point2F(clx + 3.5f, cly - 3.5f), D2D1::Point2F(clx - 3.5f, cly + 3.5f), brush, 1.3f);
        }

        brush->SetColor(ToD2D(state.hovered == HitTarget::PasteBtn ? palette_.surfaceHover : palette_.surface));
        rt->FillRoundedRectangle(D2D1::RoundedRect(layout_.pasteBtn, 7.0f, 7.0f), brush);
        brush->SetColor(ToD2D(palette_.textPrimary));
        rt->DrawTextW(L"Paste", 5, fontSmall_.Get(), layout_.pasteBtn, brush);

        D2D1_RECT_F metaRect = D2D1::RectF(pad + 2.0f, 120.0f, W - pad, 178.0f);
        if (state.stage == AppStage::Checking) {
            D2D1_RECT_F track = D2D1::RectF(pad, 136.0f, W - pad, 140.0f);
            brush->SetColor(ToD2D(palette_.chunkTrack));
            rt->FillRoundedRectangle(D2D1::RoundedRect(track, 2.0f, 2.0f), brush);

            float span = (W - 2 * pad);
            float barW = span * 0.34f;
            float xStart = pad + (state.shimmerPhase * (span + barW)) - barW;
            D2D1_RECT_F glow = D2D1::RectF(std::max(pad, xStart), 136.0f, std::min(W - pad, xStart + barW), 140.0f);
            if (glow.right > glow.left) {
                brush->SetColor(ToD2D(palette_.textPrimary, 0.7f));
                rt->FillRoundedRectangle(D2D1::RoundedRect(glow, 2.0f, 2.0f), brush);
            }
            brush->SetColor(ToD2D(palette_.textSecondary));
            D2D1_RECT_F sub = D2D1::RectF(pad + 2.0f, 148.0f, W - pad, 172.0f);
            const wchar_t* msg = L"Validating link, size, parallel ranges & media type...";
            rt->DrawTextW(msg, static_cast<UINT32>(wcslen(msg)), fontStatus_.Get(), sub, brush);
        } else if (state.stage == AppStage::Ready) {
            brush->SetColor(ToD2D(palette_.textPrimary));
            D2D1_RECT_F nameRect = D2D1::RectF(pad + 2.0f, 120.0f, W - pad, 144.0f);
            rt->DrawTextW(state.linkInfo.fileName.c_str(), static_cast<UINT32>(state.linkInfo.fileName.size()),
                           fontBodyBold_.Get(), nameRect, brush);

            std::wstring sub = (state.linkInfo.contentLength > 0 ? FormatBytes(state.linkInfo.contentLength) : L"Unknown size");
            if (state.linkInfo.isVideo) sub += L"  ·  Streamable directly in VLC";
            else if (state.linkInfo.isZip) sub += L"  ·  ZIP Archive (Stream video via Range Proxy)";
            else if (state.linkInfo.supportsRanges && state.linkInfo.contentLength >= 512 * 1024) sub += L"  ·  8-Chunk parallel ready";
            else sub += L"  ·  Normal stream";

            brush->SetColor(ToD2D(palette_.textSecondary));
            D2D1_RECT_F subRect = D2D1::RectF(pad + 2.0f, 144.0f, W - pad, 168.0f);
            rt->DrawTextW(sub.c_str(), static_cast<UINT32>(sub.size()), fontStatus_.Get(), subRect, brush);
        } else if (state.stage == AppStage::Error) {
            brush->SetColor(ToD2D(palette_.accentThreat));
            rt->DrawTextW(state.errorMessage.c_str(), static_cast<UINT32>(state.errorMessage.size()),
                           fontStatus_.Get(), metaRect, brush);
        } else {
            brush->SetColor(ToD2D(palette_.textMuted));
            const wchar_t* hint = L"Ctrl+A selects URL · Right-click pastes · Drop video/.zip to open in VLC + find বাংলা subs";
            rt->DrawTextW(hint, static_cast<UINT32>(wcslen(hint)), fontStatus_.Get(), metaRect, brush);
        }
    }
    else if (state.stage == AppStage::Downloading || state.stage == AppStage::Paused) {
        brush->SetColor(ToD2D(palette_.textPrimary));
        D2D1_RECT_F nameRect = D2D1::RectF(pad, 68.0f, W - pad - 96.0f, 94.0f);
        rt->DrawTextW(state.linkInfo.fileName.c_str(), static_cast<UINT32>(state.linkInfo.fileName.size()),
                       fontBodyBold_.Get(), nameRect, brush);

        std::wstring pctStr = L"...";
        if (state.progress.totalBytes > 0) {
            int pct = static_cast<int>(std::round(std::clamp(state.visualProgress, 0.0f, 1.0f) * 100.0f));
            pctStr = std::to_wstring(pct) + L"%";
        }
        D2D1_RECT_F pctRect = D2D1::RectF(W - pad - 96.0f, 64.0f, W - pad, 98.0f);
        rt->DrawTextW(pctStr.c_str(), static_cast<UINT32>(pctStr.size()), fontMetric_.Get(), pctRect, brush);

        std::wstring leftMetric = (state.stage == AppStage::Paused) ? L"Paused" : FormatSpeed(state.progress.speedBytesPerSec);
        std::wstring stats = leftMetric + L"  ·  " + FormatBytes(state.progress.downloadedBytes);
        if (state.progress.totalBytes > 0) stats += L" / " + FormatBytes(state.progress.totalBytes);
        brush->SetColor(ToD2D(palette_.textSecondary));
        D2D1_RECT_F statRect = D2D1::RectF(pad, 98.0f, W - pad, 122.0f);
        rt->DrawTextW(stats.c_str(), static_cast<UINT32>(stats.size()), fontStatus_.Get(), statRect, brush);

        int bars = (state.mode == DownloadMode::Chunk) ? std::max(1, state.progress.activeChunks) : 1;
        float gap = (bars > 1) ? 5.0f : 0.0f;
        float totalW = W - 2.0f * pad;
        float barW = (totalW - gap * static_cast<float>(bars - 1)) / static_cast<float>(bars);
        float barY = 148.0f;
        float barH = 5.0f;

        for (int i = 0; i < bars; ++i) {
            float bx = pad + static_cast<float>(i) * (barW + gap);
            D2D1_RECT_F track = D2D1::RectF(bx, barY, bx + barW, barY + barH);
            brush->SetColor(ToD2D(palette_.chunkTrack));
            rt->FillRoundedRectangle(D2D1::RoundedRect(track, 2.5f, 2.5f), brush);

            float fillRatio = (bars == 1) ? state.visualProgress : state.progress.chunkProgress[i];
            fillRatio = std::clamp(fillRatio, 0.0f, 1.0f);
            if (fillRatio > 0.005f) {
                D2D1_RECT_F fill = D2D1::RectF(bx, barY, bx + barW * fillRatio, barY + barH);
                brush->SetColor(ToD2D(palette_.chunkFill, state.stage == AppStage::Paused ? 0.55f : 1.0f));
                rt->FillRoundedRectangle(D2D1::RoundedRect(fill, 2.5f, 2.5f), brush);
            }
        }
    }
    else if (state.stage == AppStage::Scanning) {
        float cx = pad + 30.0f;
        float cy = 124.0f;
        for (int r = 0; r < 3; ++r) {
            float p = std::fmod(state.scanPhase + r * 0.333f, 1.0f);
            float radius = 14.0f + p * 26.0f;
            brush->SetColor(ToD2D(palette_.textPrimary, (1.0f - p) * 0.45f));
            rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), radius, radius), brush, 1.3f);
        }
        DrawShieldIcon(rt, brush, cx, cy, 18.0f, ToD2D(palette_.textPrimary), false);

        brush->SetColor(ToD2D(palette_.textPrimary));
        D2D1_RECT_F titleRect = D2D1::RectF(pad + 76.0f, 102.0f, W - pad, 126.0f);
        const wchar_t* title = L"Checking file in Temp staging...";
        rt->DrawTextW(title, static_cast<UINT32>(wcslen(title)), fontBodyBold_.Get(), titleRect, brush);

        brush->SetColor(ToD2D(palette_.textSecondary));
        D2D1_RECT_F subRect = D2D1::RectF(pad + 76.0f, 126.0f, W - pad, 150.0f);
        const wchar_t* sub = L"Magic-byte verification + Windows Defender scan";
        rt->DrawTextW(sub, static_cast<UINT32>(wcslen(sub)), fontStatus_.Get(), subRect, brush);
    }
    else if (state.stage == AppStage::Clean) {
        float cx = pad + 24.0f;
        float cy = 120.0f;
        brush->SetColor(ToD2D(palette_.accentClean, 0.16f));
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 22.0f, 22.0f), brush);
        DrawCheckIcon(rt, brush, cx, cy, 16.0f, ToD2D(palette_.accentClean));

        brush->SetColor(ToD2D(palette_.textPrimary));
        D2D1_RECT_F nameRect = D2D1::RectF(pad + 62.0f, 98.0f, W - pad, 122.0f);
        rt->DrawTextW(state.linkInfo.fileName.c_str(), static_cast<UINT32>(state.linkInfo.fileName.size()),
                       fontBodyBold_.Get(), nameRect, brush);

        brush->SetColor(ToD2D(palette_.textSecondary));
        D2D1_RECT_F subRect = D2D1::RectF(pad + 62.0f, 122.0f, W - pad, 146.0f);
        rt->DrawTextW(state.scanOutcome.reason.c_str(), static_cast<UINT32>(state.scanOutcome.reason.size()),
                       fontStatus_.Get(), subRect, brush);
    }
    else if (state.stage == AppStage::Threat) {
        float cx = pad + 24.0f;
        float cy = 120.0f;
        brush->SetColor(ToD2D(palette_.accentThreat, 0.18f));
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 22.0f, 22.0f), brush);
        DrawWarningIcon(rt, brush, cx, cy, 16.0f, ToD2D(palette_.accentThreat));

        brush->SetColor(ToD2D(palette_.textPrimary));
        D2D1_RECT_F titleRect = D2D1::RectF(pad + 62.0f, 94.0f, W - pad, 118.0f);
        const wchar_t* t = L"Flagged in Temp — held before moving";
        rt->DrawTextW(t, static_cast<UINT32>(wcslen(t)), fontBodyBold_.Get(), titleRect, brush);

        brush->SetColor(ToD2D(palette_.accentThreat));
        D2D1_RECT_F subRect = D2D1::RectF(pad + 62.0f, 118.0f, W - pad, 146.0f);
        rt->DrawTextW(state.scanOutcome.reason.c_str(), static_cast<UINT32>(state.scanOutcome.reason.size()),
                       fontStatus_.Get(), subRect, brush);
    }
}

void Renderer::DrawDownloaderFooter(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, const RenderState& state) {
    const float pad = 20.0f;
    const float H = viewH_;
    const float footY1 = H - 54.0f;
    const float footY2 = H - 20.0f;

    if (state.stage == AppStage::Idle || state.stage == AppStage::Ready || state.stage == AppStage::Error) {
        D2D1_RECT_F segBg = D2D1::RectF(layout_.modeChunkBtn.left - 3.0f, footY1, layout_.modeNormalBtn.right + 3.0f, footY2);
        brush->SetColor(ToD2D(palette_.surface));
        rt->FillRoundedRectangle(D2D1::RoundedRect(segBg, 10.0f, 10.0f), brush);

        D2D1_RECT_F activePill = (state.mode == DownloadMode::Chunk) ? layout_.modeChunkBtn : layout_.modeNormalBtn;
        brush->SetColor(ToD2D(palette_.pillActiveBg));
        rt->FillRoundedRectangle(D2D1::RoundedRect(activePill, 7.5f, 7.5f), brush);

        brush->SetColor(ToD2D(state.mode == DownloadMode::Chunk ? palette_.pillActiveText : palette_.textSecondary));
        rt->DrawTextW(L"Chunk", 5, fontSmall_.Get(), layout_.modeChunkBtn, brush);

        brush->SetColor(ToD2D(state.mode == DownloadMode::Normal ? palette_.pillActiveText : palette_.textSecondary));
        rt->DrawTextW(L"Normal", 6, fontSmall_.Get(), layout_.modeNormalBtn, brush);

        brush->SetColor(ToD2D(state.safeMode ? palette_.surfaceHover : palette_.surface));
        rt->FillRoundedRectangle(D2D1::RoundedRect(layout_.safeToggleBtn, 10.0f, 10.0f), brush);
        DrawShieldIcon(rt, brush, layout_.safeToggleBtn.left + 14.0f, (footY1 + footY2) * 0.5f, 10.0f,
                       ToD2D(state.safeMode ? palette_.textPrimary : palette_.textMuted), state.safeMode);
        D2D1_RECT_F safeTxt = D2D1::RectF(layout_.safeToggleBtn.left + 21.0f, footY1, layout_.safeToggleBtn.right - 4.0f, footY2);
        brush->SetColor(ToD2D(state.safeMode ? palette_.textPrimary : palette_.textMuted));
        rt->DrawTextW(L"Safe", 4, fontSmall_.Get(), safeTxt, brush);

        brush->SetColor(ToD2D(state.hovered == HitTarget::FolderBtn ? palette_.surfaceHover : palette_.surface));
        rt->FillRoundedRectangle(D2D1::RoundedRect(layout_.folderBtn, 10.0f, 10.0f), brush);
        DrawFolderIcon(rt, brush, layout_.folderBtn.left + 14.0f, (footY1 + footY2) * 0.5f, 10.5f,
                       ToD2D(palette_.textSecondary));
        std::wstring folderLabel = state.downloadFolderName.empty() ? L"Downloads" : state.downloadFolderName;
        D2D1_RECT_F folderTxt = D2D1::RectF(layout_.folderBtn.left + 24.0f, footY1, layout_.folderBtn.right - 6.0f, footY2);
        brush->SetColor(ToD2D(palette_.textPrimary));
        rt->DrawTextW(folderLabel.c_str(), static_cast<UINT32>(folderLabel.size()), fontStatus_.Get(), folderTxt, brush);

        if (state.stage == AppStage::Ready && (state.linkInfo.isVideo || state.linkInfo.isZip)) {
            brush->SetColor(ToD2D(state.hovered == HitTarget::SecondaryActionBtn ? palette_.surfaceHover : palette_.surface));
            rt->FillRoundedRectangle(D2D1::RoundedRect(layout_.secondaryBtn, 10.0f, 10.0f), brush);
            brush->SetColor(ToD2D(palette_.textPrimary));
            const wchar_t* secLbl = state.linkInfo.isVideo ? L"Stream in VLC" : L"Inspect ZIP";
            rt->DrawTextW(secLbl, static_cast<UINT32>(wcslen(secLbl)), fontSmall_.Get(), layout_.secondaryBtn, brush);
        }

        bool canDownload = !state.urlText.empty();
        brush->SetColor(ToD2D(palette_.primaryBtnBg, canDownload ? (state.hovered == HitTarget::PrimaryActionBtn ? 0.88f : 1.0f) : 0.30f));
        rt->FillRoundedRectangle(D2D1::RoundedRect(layout_.primaryBtn, 10.0f, 10.0f), brush);
        brush->SetColor(ToD2D(palette_.primaryBtnText, canDownload ? 1.0f : 0.7f));
        const wchar_t* dlLabel = (state.stage == AppStage::Ready) ? L"Download" : L"Check & Go";
        rt->DrawTextW(dlLabel, static_cast<UINT32>(wcslen(dlLabel)), fontSmall_.Get(), layout_.primaryBtn, brush);
    }
    else if (state.stage == AppStage::Checking) {
        D2D1_RECT_F infoRect = D2D1::RectF(pad, footY1, layout_.primaryBtn.left - 12.0f, footY2);
        brush->SetColor(ToD2D(palette_.textMuted));
        const wchar_t* tag = state.safeMode ? L"Temp staging · Auto scan on finish" : L"Direct download · Scan off";
        rt->DrawTextW(tag, static_cast<UINT32>(wcslen(tag)), fontStatus_.Get(), infoRect, brush);

        brush->SetColor(ToD2D(state.hovered == HitTarget::PrimaryActionBtn ? palette_.surfaceHover : palette_.surface));
        rt->FillRoundedRectangle(D2D1::RoundedRect(layout_.primaryBtn, 10.0f, 10.0f), brush);
        brush->SetColor(ToD2D(palette_.textPrimary));
        rt->DrawTextW(L"Cancel", 6, fontSmall_.Get(), layout_.primaryBtn, brush);
    }
    else if (state.stage == AppStage::Downloading || state.stage == AppStage::Paused) {
        D2D1_RECT_F infoRect = D2D1::RectF(pad, footY1, layout_.dlCancelBtn.left - 10.0f, footY2);
        brush->SetColor(ToD2D(palette_.textMuted));
        const wchar_t* tag = (state.stage == AppStage::Paused)
            ? (state.linkInfo.supportsRanges ? L"Paused · Ready to resume" : L"Paused · Restarts on resume")
            : (state.safeMode ? L"Temp staging · Auto scan" : L"Direct save · Scan off");
        rt->DrawTextW(tag, static_cast<UINT32>(wcslen(tag)), fontStatus_.Get(), infoRect, brush);

        brush->SetColor(ToD2D(state.hovered == HitTarget::DlCancelBtn ? palette_.surfaceHover : palette_.surface));
        rt->FillRoundedRectangle(D2D1::RoundedRect(layout_.dlCancelBtn, 10.0f, 10.0f), brush);
        brush->SetColor(ToD2D(palette_.textSecondary));
        rt->DrawTextW(L"Cancel", 6, fontSmall_.Get(), layout_.dlCancelBtn, brush);

        bool isPaused = (state.stage == AppStage::Paused);
        brush->SetColor(ToD2D(palette_.primaryBtnBg, state.hovered == HitTarget::DlPauseBtn ? 0.88f : 1.0f));
        rt->FillRoundedRectangle(D2D1::RoundedRect(layout_.dlPauseBtn, 10.0f, 10.0f), brush);
        brush->SetColor(ToD2D(palette_.primaryBtnText));
        const wchar_t* prLabel = isPaused ? L"Resume" : L"Pause";
        rt->DrawTextW(prLabel, static_cast<UINT32>(wcslen(prLabel)), fontSmall_.Get(), layout_.dlPauseBtn, brush);
    }
    else if (state.stage == AppStage::Clean) {
        brush->SetColor(ToD2D(state.hovered == HitTarget::SecondaryActionBtn ? palette_.surfaceHover : palette_.surface));
        rt->FillRoundedRectangle(D2D1::RoundedRect(layout_.secondaryBtn, 10.0f, 10.0f), brush);
        brush->SetColor(ToD2D(palette_.textPrimary));
        rt->DrawTextW(L"New Link", 8, fontSmall_.Get(), layout_.secondaryBtn, brush);

        brush->SetColor(ToD2D(palette_.primaryBtnBg, state.hovered == HitTarget::PrimaryActionBtn ? 0.88f : 1.0f));
        rt->FillRoundedRectangle(D2D1::RoundedRect(layout_.primaryBtn, 10.0f, 10.0f), brush);
        brush->SetColor(ToD2D(palette_.primaryBtnText));
        const wchar_t* openLbl = state.linkInfo.isVideo ? L"Play in VLC" : L"Open Folder";
        rt->DrawTextW(openLbl, static_cast<UINT32>(wcslen(openLbl)), fontSmall_.Get(), layout_.primaryBtn, brush);
    }
    else if (state.stage == AppStage::Threat) {
        brush->SetColor(ToD2D(state.hovered == HitTarget::SecondaryActionBtn ? palette_.surfaceHover : palette_.surface));
        rt->FillRoundedRectangle(D2D1::RoundedRect(layout_.secondaryBtn, 10.0f, 10.0f), brush);
        brush->SetColor(ToD2D(palette_.textPrimary));
        rt->DrawTextW(L"Force Keep", 10, fontSmall_.Get(), layout_.secondaryBtn, brush);

        brush->SetColor(ToD2D(palette_.accentThreat, state.hovered == HitTarget::PrimaryActionBtn ? 0.86f : 1.0f));
        rt->FillRoundedRectangle(D2D1::RoundedRect(layout_.primaryBtn, 10.0f, 10.0f), brush);
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f));
        rt->DrawTextW(L"Delete & Clean", 14, fontSmall_.Get(), layout_.primaryBtn, brush);
    }
}

void Renderer::DrawSubtitleFinderView(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, const RenderState& state) {
    const float W = viewW_;
    const float H = viewH_;
    const float pad = 18.0f;

    // 1. Search Input Box + [Find Subs]
    brush->SetColor(ToD2D(palette_.inputBg));
    rt->FillRoundedRectangle(D2D1::RoundedRect(layout_.subQueryInput, 9.0f, 9.0f), brush);
    if (state.subQueryFocused) {
        brush->SetColor(ToD2D(palette_.inputFocusBorder));
        rt->DrawRoundedRectangle(D2D1::RoundedRect(layout_.subQueryInput, 9.0f, 9.0f), brush, 1.2f);
    }

    float qRight = state.subQueryText.empty() ? (layout_.subQueryInput.right - 10.0f) : (layout_.subClearBtn.left - 4.0f);
    D2D1_RECT_F qRect = D2D1::RectF(layout_.subQueryInput.left + 12.0f, layout_.subQueryInput.top,
                                     std::max(layout_.subQueryInput.left + 32.0f, qRight), layout_.subQueryInput.bottom);

    if (state.subQueryText.empty()) {
        brush->SetColor(ToD2D(palette_.textMuted));
        const wchar_t* ph = L"Movie / series name, or drop video / .srt...";
        rt->DrawTextW(ph, static_cast<UINT32>(wcslen(ph)), fontBody_.Get(), qRect, brush);
    } else {
        std::wstring disp = state.subQueryText;
        if (disp.size() > 42) disp = L"..." + disp.substr(disp.size() - 39);
        if (state.subQueryAllSelected) {
            Microsoft::WRL::ComPtr<IDWriteTextLayout> tl;
            float maxW = std::max(1.0f, qRect.right - qRect.left);
            float maxH = std::max(1.0f, qRect.bottom - qRect.top);
            if (SUCCEEDED(dwrite_->CreateTextLayout(disp.c_str(), static_cast<UINT32>(disp.size()), fontBody_.Get(), maxW, maxH, &tl))) {
                DWRITE_TEXT_METRICS m{};
                if (SUCCEEDED(tl->GetMetrics(&m))) {
                    float midY = (qRect.top + qRect.bottom) * 0.5f;
                    brush->SetColor(ToD2D(palette_.textPrimary, 0.18f));
                    rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(qRect.left - 2.0f, midY - 10.0f, qRect.left + std::min(maxW, m.widthIncludingTrailingWhitespace + 6.0f), midY + 10.0f), 4.0f, 4.0f), brush);
                }
            }
        }
        brush->SetColor(ToD2D(palette_.textPrimary));
        rt->DrawTextW(disp.c_str(), static_cast<UINT32>(disp.size()), fontBody_.Get(), qRect, brush);
        if (state.subQueryFocused && !state.subQueryAllSelected) {
            Microsoft::WRL::ComPtr<IDWriteTextLayout> tl;
            float maxW = std::max(1.0f, qRect.right - qRect.left);
            float maxH = std::max(1.0f, qRect.bottom - qRect.top);
            if (SUCCEEDED(dwrite_->CreateTextLayout(disp.c_str(), static_cast<UINT32>(disp.size()), fontBody_.Get(), maxW, maxH, &tl))) {
                DWRITE_TEXT_METRICS m{};
                if (SUCCEEDED(tl->GetMetrics(&m))) {
                    float cx = std::min(qRect.right - 2.0f, qRect.left + m.widthIncludingTrailingWhitespace + 1.5f);
                    float midY = (qRect.top + qRect.bottom) * 0.5f;
                    rt->DrawLine(D2D1::Point2F(cx, midY - 8.0f), D2D1::Point2F(cx, midY + 8.0f), brush, 1.3f);
                }
            }
        }
        if (state.hovered == HitTarget::SubClearBtn) {
            brush->SetColor(ToD2D(palette_.surfaceHover));
            rt->FillRoundedRectangle(D2D1::RoundedRect(layout_.subClearBtn, 6.0f, 6.0f), brush);
        }
        brush->SetColor(ToD2D(palette_.textSecondary));
        float clx = (layout_.subClearBtn.left + layout_.subClearBtn.right) * 0.5f;
        float cly = (layout_.subClearBtn.top + layout_.subClearBtn.bottom) * 0.5f;
        rt->DrawLine(D2D1::Point2F(clx - 3.5f, cly - 3.5f), D2D1::Point2F(clx + 3.5f, cly + 3.5f), brush, 1.3f);
        rt->DrawLine(D2D1::Point2F(clx + 3.5f, cly - 3.5f), D2D1::Point2F(clx - 3.5f, cly + 3.5f), brush, 1.3f);
    }

    bool canSearch = !state.subQueryText.empty() && !state.subSearching;
    brush->SetColor(ToD2D(palette_.primaryBtnBg, canSearch ? (state.hovered == HitTarget::SubSearchBtn ? 0.88f : 1.0f) : 0.35f));
    rt->FillRoundedRectangle(D2D1::RoundedRect(layout_.subSearchBtn, 8.5f, 8.5f), brush);
    brush->SetColor(ToD2D(palette_.primaryBtnText));
    rt->DrawTextW(state.subSearching ? L"Searching" : L"Find Subs", state.subSearching ? 9 : 9, fontSmall_.Get(), layout_.subSearchBtn, brush);

    // 2. Output Language Pill [বাংলা Auto | English] + [+ Local .srt] + Compact VLC Badge
    D2D1_RECT_F langBg = D2D1::RectF(pad, 92.0f, layout_.subLangEngBtn.right + 3.0f, 118.0f);
    brush->SetColor(ToD2D(palette_.surface));
    rt->FillRoundedRectangle(D2D1::RoundedRect(langBg, 7.5f, 7.5f), brush);

    D2D1_RECT_F actLang = state.subTargetBangla ? layout_.subLangBanglaBtn : layout_.subLangEngBtn;
    brush->SetColor(ToD2D(palette_.pillActiveBg));
    rt->FillRoundedRectangle(D2D1::RoundedRect(actLang, 5.5f, 5.5f), brush);

    brush->SetColor(ToD2D(state.subTargetBangla ? palette_.pillActiveText : palette_.textSecondary));
    rt->DrawTextW(L"বাংলা Auto", 10, fontSmall_.Get(), layout_.subLangBanglaBtn, brush);
    brush->SetColor(ToD2D(!state.subTargetBangla ? palette_.pillActiveText : palette_.textSecondary));
    rt->DrawTextW(L"English", 7, fontSmall_.Get(), layout_.subLangEngBtn, brush);

    brush->SetColor(ToD2D(state.hovered == HitTarget::SubBrowseSrtBtn ? palette_.surfaceHover : palette_.surface));
    rt->FillRoundedRectangle(D2D1::RoundedRect(layout_.subBrowseSrtBtn, 7.5f, 7.5f), brush);
    brush->SetColor(ToD2D(palette_.textPrimary));
    rt->DrawTextW(L"+ .srt File", 11, fontSmall_.Get(), layout_.subBrowseSrtBtn, brush);

    std::wstring vlcBadge = !state.vlcInstalled
        ? L"VLC not found"
        : (state.vlcLiveConnected
            ? (state.vlcNowPlayingTitle.empty() ? L"VLC Connected" : (L"VLC: " + state.vlcNowPlayingTitle))
            : (state.liveVlcSyncConfigured ? L"VLC Sync Ready" : L"VLC Ready"));
    brush->SetColor(ToD2D(state.vlcLiveConnected ? palette_.accentClean : (!state.vlcInstalled ? palette_.accentThreat : palette_.textMuted)));
    rt->DrawTextW(vlcBadge.c_str(), static_cast<UINT32>(vlcBadge.size()), fontSmallRight_.Get(),
                  D2D1::RectF(layout_.subBrowseSrtBtn.right + 8.0f, 92.0f, W - pad, 118.0f), brush);

    // 3. Compact Results Card (y: 124..234, fits 3 scrollable rows cleanly inside 500x288)
    D2D1_RECT_F boxR = D2D1::RectF(pad, 124.0f, W - pad, H - 54.0f);
    brush->SetColor(ToD2D(palette_.inputBg));
    rt->FillRoundedRectangle(D2D1::RoundedRect(boxR, 10.0f, 10.0f), brush);

    if (state.subSearching) {
        float barY = (boxR.top + boxR.bottom) * 0.5f - 10.0f;
        D2D1_RECT_F track = D2D1::RectF(pad + 30.0f, barY, W - pad - 30.0f, barY + 4.0f);
        brush->SetColor(ToD2D(palette_.chunkTrack));
        rt->FillRoundedRectangle(D2D1::RoundedRect(track, 2.0f, 2.0f), brush);
        float span = (track.right - track.left);
        float bw = span * 0.32f;
        float xs = track.left + state.shimmerPhase * (span + bw) - bw;
        D2D1_RECT_F glow = D2D1::RectF(std::max(track.left, xs), barY, std::min(track.right, xs + bw), barY + 4.0f);
        if (glow.right > glow.left) {
            brush->SetColor(ToD2D(palette_.textPrimary, 0.8f));
            rt->FillRoundedRectangle(D2D1::RoundedRect(glow, 2.0f, 2.0f), brush);
        }
        brush->SetColor(ToD2D(palette_.textSecondary));
        std::wstring sm = L"Searching subtitles for \"" + state.subQueryText + L"\"...";
        D2D1_RECT_F msgR = D2D1::RectF(pad + 14.0f, barY + 12.0f, W - pad - 14.0f, barY + 34.0f);
        fontStatus_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        rt->DrawTextW(sm.c_str(), static_cast<UINT32>(sm.size()), fontStatus_.Get(), msgR, brush);
        fontStatus_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    } else if (!state.onlineSubs.empty()) {
        for (int i = 0; i < kSubVisibleRows; ++i) {
            size_t idx = static_cast<size_t>(state.subScrollOffset + i);
            if (idx >= state.onlineSubs.size()) break;
            const auto& item = state.onlineSubs[idx];
            D2D1_RECT_F rr = D2D1::RectF(pad + 7.0f, 128.0f + i * 33.0f, W - pad - 7.0f, 128.0f + i * 33.0f + 29.0f);
            brush->SetColor(ToD2D(palette_.surface, 0.65f));
            rt->FillRoundedRectangle(D2D1::RoundedRect(rr, 6.5f, 6.5f), brush);

            D2D1_RECT_F titleR = D2D1::RectF(rr.left + 10.0f, rr.top, layout_.subApplyBtns[i].left - 44.0f, rr.bottom);
            brush->SetColor(ToD2D(palette_.textPrimary));
            rt->DrawTextW(item.title.c_str(), static_cast<UINT32>(item.title.size()), fontSmallLeft_.Get(), titleR, brush);

            std::wstring tag = L"[" + item.language + L"]";
            D2D1_RECT_F tagR = D2D1::RectF(layout_.subApplyBtns[i].left - 42.0f, rr.top, layout_.subApplyBtns[i].left - 6.0f, rr.bottom);
            brush->SetColor(ToD2D(palette_.textSecondary));
            rt->DrawTextW(tag.c_str(), static_cast<UINT32>(tag.size()), fontSmallRight_.Get(), tagR, brush);

            HitTarget ht = static_cast<HitTarget>(static_cast<int>(HitTarget::SubApplyRow0) + i);
            bool hov = (state.hovered == ht);
            brush->SetColor(ToD2D(hov ? palette_.primaryBtnBg : palette_.surfaceHover));
            rt->FillRoundedRectangle(D2D1::RoundedRect(layout_.subApplyBtns[i], 5.5f, 5.5f), brush);
            brush->SetColor(ToD2D(hov ? palette_.primaryBtnText : palette_.textPrimary));
            const wchar_t* lbl = state.subTargetBangla ? L"বাংলা + Apply" : L"Apply VLC";
            rt->DrawTextW(lbl, static_cast<UINT32>(wcslen(lbl)), fontSmall_.Get(), layout_.subApplyBtns[i], brush);
        }
    } else {
        float midY = (boxR.top + boxR.bottom) * 0.5f;
        std::wstring heading = state.subHasLoaded
            ? (L"Loaded: " + state.subLoadedLabel + L" (" + std::to_wstring(state.subCueCount) + L" lines" +
               (state.subHasBangla ? L" · বাংলা ready)" : L")"))
            : (state.subStatusText.empty() ? L"No subtitles loaded yet" : state.subStatusText);
        std::wstring subHint = state.subTranslating
            ? (L"Translating to বাংলা: " + std::to_wstring(state.subTranslatedCount) + L" / " + std::to_wstring(state.subCueCount))
            : L"Search a movie name or drop any .mp4 / .mkv / .srt file here.";

        fontBodyBold_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        fontStatus_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        brush->SetColor(ToD2D(palette_.textPrimary));
        rt->DrawTextW(heading.c_str(), static_cast<UINT32>(heading.size()), fontBodyBold_.Get(),
                      D2D1::RectF(pad + 14.0f, midY - 22.0f, W - pad - 14.0f, midY + 2.0f), brush);
        brush->SetColor(ToD2D(palette_.textSecondary));
        rt->DrawTextW(subHint.c_str(), static_cast<UINT32>(subHint.size()), fontStatus_.Get(),
                      D2D1::RectF(pad + 14.0f, midY + 2.0f, W - pad - 14.0f, midY + 24.0f), brush);
        fontBodyBold_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        fontStatus_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    }

    // 4. Compact Bottom Action Bar
    const float footY1 = H - 46.0f;
    const float footY2 = H - 16.0f;
    std::wstring vidLbl = state.hasAttachedVideo
        ? state.attachedVideoLabel
        : (state.subHasLoaded ? (std::to_wstring(state.subCueCount) + L" lines ready") : L"No video selected");
    brush->SetColor(ToD2D(palette_.textSecondary));
    rt->DrawTextW(vidLbl.c_str(), static_cast<UINT32>(vidLbl.size()), fontStatus_.Get(),
                  D2D1::RectF(pad, footY1, layout_.subChooseVideoBtn.left - 8.0f, footY2), brush);

    brush->SetColor(ToD2D(state.hovered == HitTarget::SubChooseVideoBtn ? palette_.surfaceHover : palette_.surface));
    rt->FillRoundedRectangle(D2D1::RoundedRect(layout_.subChooseVideoBtn, 8.0f, 8.0f), brush);
    brush->SetColor(ToD2D(palette_.textPrimary));
    rt->DrawTextW(L"+ Video", 7, fontSmall_.Get(), layout_.subChooseVideoBtn, brush);

    bool canSave = state.subHasLoaded;
    brush->SetColor(ToD2D(state.hovered == HitTarget::SubSaveBtn ? palette_.surfaceHover : palette_.surface, canSave ? 1.0f : 0.40f));
    rt->FillRoundedRectangle(D2D1::RoundedRect(layout_.subSaveBtn, 8.0f, 8.0f), brush);
    brush->SetColor(ToD2D(palette_.textPrimary, canSave ? 1.0f : 0.5f));
    rt->DrawTextW(L"Save .srt", 9, fontSmall_.Get(), layout_.subSaveBtn, brush);

    bool canPlay = state.vlcInstalled && (state.hasAttachedVideo || state.subHasLoaded);
    brush->SetColor(ToD2D(palette_.primaryBtnBg, canPlay ? (state.hovered == HitTarget::SubPlayVlcBtn ? 0.88f : 1.0f) : 0.32f));
    rt->FillRoundedRectangle(D2D1::RoundedRect(layout_.subPlayVlcBtn, 8.0f, 8.0f), brush);
    brush->SetColor(ToD2D(palette_.primaryBtnText, canPlay ? 1.0f : 0.65f));
    const wchar_t* playLbl = (!state.hasAttachedVideo && state.vlcLiveConnected && state.subHasLoaded) ? L"Apply VLC" : L"Play in VLC";
    rt->DrawTextW(playLbl, static_cast<UINT32>(wcslen(playLbl)), fontSmall_.Get(), layout_.subPlayVlcBtn, brush);
}

void Renderer::DrawZipOverlay(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, const RenderState& state) {
    brush->SetColor(ToD2D(palette_.inputBg));
    rt->FillRoundedRectangle(D2D1::RoundedRect(layout_.zipPanel, 11.0f, 11.0f), brush);

    brush->SetColor(ToD2D(palette_.textPrimary));
    D2D1_RECT_F headR = D2D1::RectF(layout_.zipPanel.left + 12.0f, layout_.zipPanel.top + 6.0f,
                                    layout_.zipCloseBtn.left - 8.0f, layout_.zipPanel.top + 34.0f);
    std::wstring title = state.zipStatusText.empty() ? L"Remote ZIP Inspector" : state.zipStatusText;
    rt->DrawTextW(title.c_str(), static_cast<UINT32>(title.size()), fontBodyBold_.Get(), headR, brush);

    brush->SetColor(ToD2D(state.hovered == HitTarget::ZipCloseBtn ? palette_.surfaceHover : palette_.surface));
    rt->FillRoundedRectangle(D2D1::RoundedRect(layout_.zipCloseBtn, 7.0f, 7.0f), brush);
    brush->SetColor(ToD2D(palette_.textPrimary));
    rt->DrawTextW(L"Close", 5, fontSmall_.Get(), layout_.zipCloseBtn, brush);

    float rowTop = layout_.zipPanel.top + 42.0f;
    for (int i = 0; i < kZipVisibleRows; ++i) {
        size_t idx = static_cast<size_t>(state.zipScrollOffset + i);
        if (idx >= state.zipEntries.size()) break;
        const auto& e = state.zipEntries[idx];
        D2D1_RECT_F rowR = D2D1::RectF(layout_.zipPanel.left + 10.0f, rowTop + i * 33.0f,
                                       layout_.zipPanel.right - 10.0f, rowTop + i * 33.0f + 28.0f);
        brush->SetColor(ToD2D(palette_.surface, 0.55f));
        rt->FillRoundedRectangle(D2D1::RoundedRect(rowR, 6.5f, 6.5f), brush);

        D2D1_RECT_F nameR = D2D1::RectF(rowR.left + 10.0f, rowR.top, layout_.zipActionBtns[i].left - 74.0f, rowR.bottom);
        brush->SetColor(ToD2D(palette_.textPrimary));
        rt->DrawTextW(e.name.c_str(), static_cast<UINT32>(e.name.size()), fontSmallLeft_.Get(), nameR, brush);

        std::wstring meta = FormatBytes(e.uncompressedSize);
        D2D1_RECT_F metaR = D2D1::RectF(layout_.zipActionBtns[i].left - 72.0f, rowR.top, layout_.zipActionBtns[i].left - 6.0f, rowR.bottom);
        brush->SetColor(ToD2D(palette_.textSecondary));
        rt->DrawTextW(meta.c_str(), static_cast<UINT32>(meta.size()), fontSmallRight_.Get(), metaR, brush);

        HitTarget ht = static_cast<HitTarget>(static_cast<int>(HitTarget::ZipActionItem0) + i);
        bool canStream = (e.method == 0 && e.isVideo);
        bool canExtract = (e.method == 0);
        if (canExtract) {
            brush->SetColor(ToD2D(canStream ? palette_.primaryBtnBg : (state.hovered == ht ? palette_.surfaceHover : palette_.surface)));
            rt->FillRoundedRectangle(D2D1::RoundedRect(layout_.zipActionBtns[i], 5.5f, 5.5f), brush);
            brush->SetColor(ToD2D(canStream ? palette_.primaryBtnText : palette_.textPrimary));
            const wchar_t* act = canStream ? L"Stream VLC" : L"Extract";
            rt->DrawTextW(act, static_cast<UINT32>(wcslen(act)), fontSmall_.Get(), layout_.zipActionBtns[i], brush);
        }
    }
}

void Renderer::DrawSettingsOverlay(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, const RenderState& state) {
    brush->SetColor(ToD2D(palette_.inputBg));
    rt->FillRoundedRectangle(D2D1::RoundedRect(layout_.settingsPanel, 11.0f, 11.0f), brush);

    brush->SetColor(ToD2D(palette_.textPrimary));
    D2D1_RECT_F titleR = D2D1::RectF(layout_.settingsPanel.left + 14.0f, layout_.settingsPanel.top + 6.0f,
                                     layout_.setCloseBtn.left - 8.0f, layout_.settingsPanel.top + 34.0f);
    const wchar_t* title = L"Settings";
    rt->DrawTextW(title, static_cast<UINT32>(wcslen(title)), fontBodyBold_.Get(), titleR, brush);

    brush->SetColor(ToD2D(palette_.primaryBtnBg, state.hovered == HitTarget::SetCloseBtn ? 0.88f : 1.0f));
    rt->FillRoundedRectangle(D2D1::RoundedRect(layout_.setCloseBtn, 7.0f, 7.0f), brush);
    brush->SetColor(ToD2D(palette_.primaryBtnText));
    rt->DrawTextW(L"Done", 4, fontSmall_.Get(), layout_.setCloseBtn, brush);

    float sL = layout_.settingsPanel.left + 14.0f;
    float sR = layout_.settingsPanel.right - 14.0f;

    auto drawRow = [&](const D2D1_RECT_F& btnR, HitTarget ht, const std::wstring& label, const std::wstring& val, bool highlight = false) {
        brush->SetColor(ToD2D(palette_.textSecondary));
        D2D1_RECT_F lblR = D2D1::RectF(sL, btnR.top, btnR.left - 10.0f, btnR.bottom);
        rt->DrawTextW(label.c_str(), static_cast<UINT32>(label.size()), fontSmallLeft_.Get(), lblR, brush);

        brush->SetColor(ToD2D(highlight ? palette_.pillActiveBg : (state.hovered == ht ? palette_.surfaceHover : palette_.surface)));
        rt->FillRoundedRectangle(D2D1::RoundedRect(btnR, 7.0f, 7.0f), brush);
        brush->SetColor(ToD2D(highlight ? palette_.pillActiveText : palette_.textPrimary));
        rt->DrawTextW(val.c_str(), static_cast<UINT32>(val.size()), fontSmall_.Get(), btnR, brush);
    };

    std::wstring syncTxt   = state.liveVlcSyncConfigured ? L"Enabled (vlcrc)" : L"Enable Sync";
    std::wstring themeTxt  = (state.themeOverride == 1) ? L"Dark" : ((state.themeOverride == 2) ? L"Light" : L"System");
    std::wstring folderTxt = state.downloadFolderName.empty() ? L"Downloads" : state.downloadFolderName;
    std::wstring langTxt   = state.subTargetBangla ? L"বাংলা (Free Translate)" : L"English Only";

    drawRow(layout_.setLiveSyncBtn,    HitTarget::SetLiveSyncBtn,    L"Live VLC Subtitle Sync",  syncTxt, state.liveVlcSyncConfigured);
    drawRow(layout_.setForceThemeBtn,  HitTarget::SetForceThemeBtn,  L"Theme Appearance",        themeTxt);
    drawRow(layout_.setFolderBtn,      HitTarget::SetFolderBtn,      L"Download Folder",         folderTxt);
    drawRow(layout_.setDefaultLangBtn, HitTarget::SetDefaultLangBtn, L"Default Subtitle Output", langTxt);

    std::wstring vlcStatus = state.vlcInstalled
        ? L"VLC Media Player detected on this PC (Free offline .bn.srt ready)."
        : L"VLC Media Player NOT found on this PC.";
    brush->SetColor(ToD2D(state.vlcInstalled ? palette_.accentClean : palette_.accentThreat));
    rt->DrawTextW(vlcStatus.c_str(), static_cast<UINT32>(vlcStatus.size()), fontSmallLeft_.Get(),
                  D2D1::RectF(sL, layout_.settingsPanel.bottom - 30.0f, sR, layout_.settingsPanel.bottom - 8.0f), brush);
}

void Renderer::DrawDropLogo(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, float cx, float cy, float size, D2D1_COLOR_F color) {
    float r = size * 0.5f;
    Microsoft::WRL::ComPtr<ID2D1Factory> factory;
    rt->GetFactory(&factory);
    if (!factory) return;
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> path;
    if (FAILED(factory->CreatePathGeometry(&path))) return;
    Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(path->Open(&sink))) return;

    sink->BeginFigure(D2D1::Point2F(cx, cy - r), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(cx + r * 0.35f, cy - r * 0.45f), D2D1::Point2F(cx + r * 0.85f, cy + r * 0.05f), D2D1::Point2F(cx + r * 0.72f, cy + r * 0.48f)));
    sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(cx + r * 0.55f, cy + r * 1.05f), D2D1::Point2F(cx - r * 0.55f, cy + r * 1.05f), D2D1::Point2F(cx - r * 0.72f, cy + r * 0.48f)));
    sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(cx - r * 0.85f, cy + r * 0.05f), D2D1::Point2F(cx - r * 0.35f, cy - r * 0.45f), D2D1::Point2F(cx, cy - r)));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    sink->Close();
    brush->SetColor(color);
    rt->FillGeometry(path.Get(), brush);
}

void Renderer::DrawShieldIcon(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, float cx, float cy, float size, D2D1_COLOR_F color, bool filled) {
    float r = size * 0.5f;
    Microsoft::WRL::ComPtr<ID2D1Factory> factory;
    rt->GetFactory(&factory);
    if (!factory) return;
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> path;
    if (FAILED(factory->CreatePathGeometry(&path))) return;
    Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(path->Open(&sink))) return;
    sink->BeginFigure(D2D1::Point2F(cx, cy - r), filled ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW);
    sink->AddLine(D2D1::Point2F(cx + r * 0.82f, cy - r * 0.55f));
    sink->AddLine(D2D1::Point2F(cx + r * 0.72f, cy + r * 0.30f));
    sink->AddLine(D2D1::Point2F(cx, cy + r));
    sink->AddLine(D2D1::Point2F(cx - r * 0.72f, cy + r * 0.30f));
    sink->AddLine(D2D1::Point2F(cx - r * 0.82f, cy - r * 0.55f));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    sink->Close();
    brush->SetColor(color);
    if (filled) rt->FillGeometry(path.Get(), brush);
    else rt->DrawGeometry(path.Get(), brush, 1.5f);
}

void Renderer::DrawFolderIcon(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, float cx, float cy, float size, D2D1_COLOR_F color) {
    float r = size * 0.5f;
    Microsoft::WRL::ComPtr<ID2D1Factory> factory;
    rt->GetFactory(&factory);
    if (!factory) return;
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> path;
    if (FAILED(factory->CreatePathGeometry(&path))) return;
    Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(path->Open(&sink))) return;
    sink->BeginFigure(D2D1::Point2F(cx - r, cy - r * 0.65f), D2D1_FIGURE_BEGIN_HOLLOW);
    sink->AddLine(D2D1::Point2F(cx - r * 0.2f, cy - r * 0.65f));
    sink->AddLine(D2D1::Point2F(cx, cy - r * 0.35f));
    sink->AddLine(D2D1::Point2F(cx + r, cy - r * 0.35f));
    sink->AddLine(D2D1::Point2F(cx + r, cy + r * 0.72f));
    sink->AddLine(D2D1::Point2F(cx - r, cy + r * 0.72f));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    sink->Close();
    brush->SetColor(color);
    rt->DrawGeometry(path.Get(), brush, 1.3f);
}

void Renderer::DrawCheckIcon(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, float cx, float cy, float size, D2D1_COLOR_F color) {
    float r = size * 0.5f;
    brush->SetColor(color);
    rt->DrawLine(D2D1::Point2F(cx - r * 0.65f, cy + r * 0.05f), D2D1::Point2F(cx - r * 0.12f, cy + r * 0.58f), brush, 2.2f);
    rt->DrawLine(D2D1::Point2F(cx - r * 0.12f, cy + r * 0.58f), D2D1::Point2F(cx + r * 0.72f, cy - r * 0.50f), brush, 2.2f);
}

void Renderer::DrawWarningIcon(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, float cx, float cy, float size, D2D1_COLOR_F color) {
    float r = size * 0.5f;
    brush->SetColor(color);
    rt->DrawLine(D2D1::Point2F(cx, cy - r * 0.65f), D2D1::Point2F(cx, cy + r * 0.15f), brush, 2.2f);
    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy + r * 0.55f), 1.4f, 1.4f), brush);
}

void Renderer::DrawGearIcon(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, float cx, float cy, float size, D2D1_COLOR_F color) {
    float r = size * 0.34f;
    float outerR = size * 0.50f;
    brush->SetColor(color);
    rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), brush, 1.5f);
    for (int i = 0; i < 6; ++i) {
        float ang = static_cast<float>(i) * (kPi / 3.0f);
        float c = std::cos(ang);
        float s = std::sin(ang);
        rt->DrawLine(D2D1::Point2F(cx + c * (r * 0.85f), cy + s * (r * 0.85f)),
                     D2D1::Point2F(cx + c * outerR, cy + s * outerR), brush, 1.6f);
    }
}

} // namespace drop
