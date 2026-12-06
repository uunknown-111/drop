#include "core/theme.hpp"
#include "core/types.hpp"
#include "subtitles/sub_engine.hpp"
#include "ui/renderer.hpp"

#include <windows.h>
#include <objbase.h>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#define CHECK_TRUE(cond) do { if (!(cond)) { std::fprintf(stderr, "CHECK FAILED: %s (line %d)\n", #cond, __LINE__); return 1; } } while (0)

namespace {

bool SaveDibAsBmp(const wchar_t* path, int w, int h, const std::vector<uint8_t>& bgra) {
    BITMAPFILEHEADER bfh{};
    BITMAPINFOHEADER bih{};
    bih.biSize = sizeof(bih);
    bih.biWidth = w;
    bih.biHeight = -h; // top-down
    bih.biPlanes = 1;
    bih.biBitCount = 32;
    bih.biCompression = BI_RGB;
    bih.biSizeImage = static_cast<DWORD>(bgra.size());

    bfh.bfType = 0x4D42;
    bfh.bfOffBits = sizeof(bfh) + sizeof(bih);
    bfh.bfSize = bfh.bfOffBits + bih.biSizeImage;

    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    ofs.write(reinterpret_cast<const char*>(&bfh), sizeof(bfh));
    ofs.write(reinterpret_cast<const char*>(&bih), sizeof(bih));
    ofs.write(reinterpret_cast<const char*>(bgra.data()), static_cast<std::streamsize>(bgra.size()));
    return ofs.good();
}

bool RenderAndCheckScene(drop::Renderer& r, const drop::RenderState& st, bool dark, const wchar_t* dumpPath) {
    const int W = drop::kDownloadWidthDip;
    const int H = drop::kDownloadHeightDip;
    r.SetPalette(drop::ThemeManager::GetPalette(dark));

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = W;
    bmi.bmiHeader.biHeight = -H;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HDC screenDc = GetDC(nullptr);
    HDC memDc = CreateCompatibleDC(screenDc);
    HBITMAP bmp = CreateDIBSection(screenDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, screenDc);
    if (!bmp || !bits) {
        if (memDc) DeleteDC(memDc);
        return false;
    }

    HGDIOBJ old = SelectObject(memDc, bmp);
    RECT rc{ 0, 0, W, H };
    r.RenderToDC(memDc, rc, st);

    std::vector<uint8_t> pixels(static_cast<size_t>(W) * H * 4);
    memcpy(pixels.data(), bits, pixels.size());

    // Ensure framebuffer contains varied rendered pixels (not blank monochrome wash)
    uint32_t firstPx = 0;
    memcpy(&firstPx, pixels.data(), 4);
    size_t diffCount = 0;
    for (size_t i = 0; i < pixels.size(); i += 4) {
        uint32_t px = 0;
        memcpy(&px, pixels.data() + i, 4);
        if ((px & 0x00FFFFFFu) != (firstPx & 0x00FFFFFFu)) ++diffCount;
    }

    if (dumpPath && *dumpPath) {
        SaveDibAsBmp(dumpPath, W, H, pixels);
    }

    SelectObject(memDc, old);
    DeleteObject(bmp);
    DeleteDC(memDc);
    return diffCount > 500;
}

} // namespace

int main(int argc, char** argv) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    std::wstring dumpDir;
    if (argc >= 3 && std::strcmp(argv[1], "--dump-previews") == 0) {
        int len = MultiByteToWideChar(CP_UTF8, 0, argv[2], -1, nullptr, 0);
        if (len > 1) {
            dumpDir.resize(static_cast<size_t>(len - 1));
            MultiByteToWideChar(CP_UTF8, 0, argv[2], -1, dumpDir.data(), len);
            std::filesystem::create_directories(dumpDir);
        }
    }

    // 1. Utility & Subtitle title cleaner checks
    CHECK_TRUE(drop::FormatBytes(1024) == L"1.0 KB");
    CHECK_TRUE(drop::IsVideoFileExtension(L"movie.mkv"));
    CHECK_TRUE(!drop::IsVideoFileExtension(L"archive.zip"));
    CHECK_TRUE(drop::IsZipFileExtension(L"bundle.ZIP?token=1"));
    CHECK_TRUE(drop::IsSubtitleFileExtension(L"sub.bn.srt"));
    std::wstring cleaned = drop::SubtitleEngine::CleanTitleForQuery(L"Inception.2010.1080p.BluRay.x264.mkv");
    CHECK_TRUE(!cleaned.empty());

    // 2. Hidden message window for Direct2D factory + WriteFactory checks
    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"DropTestMsgWnd";
    RegisterClassExW(&wc);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"DropTest", WS_POPUP, 0, 0,
                                drop::kDownloadWidthDip, drop::kDownloadHeightDip,
                                nullptr, nullptr, wc.hInstance, nullptr);
    CHECK_TRUE(hwnd != nullptr);

    drop::Renderer renderer;
    CHECK_TRUE(renderer.Initialize(hwnd, 96.0f));
    renderer.Resize(drop::kDownloadWidthDip, drop::kDownloadHeightDip, 96.0f);

    // 3. Verify all core visual states render cleanly + check HitTest
    drop::RenderState idle{};
    idle.appMode = drop::AppMode::Download;
    idle.stage = drop::AppStage::Idle;
    auto outPath = [&](const wchar_t* name) -> std::wstring {
        return dumpDir.empty() ? L"" : (std::filesystem::path(dumpDir) / name).wstring();
    };
    CHECK_TRUE(RenderAndCheckScene(renderer, idle, true, outPath(L"drop_idle_dark.bmp").c_str()));
    CHECK_TRUE(RenderAndCheckScene(renderer, idle, false, outPath(L"drop_idle_light.bmp").c_str()));
    CHECK_TRUE(renderer.HitTest(482.0f - 10.0f, 26.0f, idle) == drop::HitTarget::CloseBtn);
    CHECK_TRUE(renderer.HitTest(250.0f, 80.0f, idle) == drop::HitTarget::UrlInput);

    drop::RenderState dl{};
    dl.appMode = drop::AppMode::Download;
    dl.stage = drop::AppStage::Downloading;
    dl.mode = drop::DownloadMode::Chunk;
    dl.linkInfo.fileName = L"Ubuntu-24.04-desktop-amd64.iso";
    dl.progress.totalBytes = 100ULL * 1024 * 1024;
    dl.progress.downloadedBytes = 56ULL * 1024 * 1024;
    dl.progress.speedBytesPerSec = 18.4 * 1024 * 1024;
    dl.progress.activeChunks = 8;
    for (int i = 0; i < 8; ++i) dl.progress.chunkProgress[i] = 0.45f + i * 0.05f;
    dl.visualProgress = 0.56f;
    dl.waveOpacity = 1.0f;
    dl.timeSec = 1.4f;
    CHECK_TRUE(RenderAndCheckScene(renderer, dl, true, outPath(L"drop_wave_dark.bmp").c_str()));

    drop::RenderState subs{};
    subs.appMode = drop::AppMode::Subtitles;
    subs.subQueryText = L"Inception 2010";
    subs.vlcInstalled = true;
    subs.liveVlcSyncConfigured = true;
    subs.onlineSubs = {
        { L"Inception (2010) 1080p BluRay", L"en", L"https://example.invalid/1.srt" },
        { L"Inception (2010) Directors Cut", L"en", L"https://example.invalid/2.srt" }
    };
    CHECK_TRUE(RenderAndCheckScene(renderer, subs, true, outPath(L"drop_subtitles_dark.bmp").c_str()));
    CHECK_TRUE(renderer.HitTest(renderer.GetLayout().subApplyBtns[0].left + 10.0f,
                                renderer.GetLayout().subApplyBtns[0].top + 10.0f, subs) == drop::HitTarget::SubApplyRow0);

    drop::RenderState settings{};
    settings.settingsOverlayOpen = true;
    settings.vlcInstalled = true;
    settings.liveVlcSyncConfigured = true;
    CHECK_TRUE(RenderAndCheckScene(renderer, settings, true, outPath(L"drop_settings_dark.bmp").c_str()));
    CHECK_TRUE(renderer.HitTest(renderer.GetLayout().setCloseBtn.left + 10.0f,
                                renderer.GetLayout().setCloseBtn.top + 10.0f, settings) == drop::HitTarget::SetCloseBtn);

    DestroyWindow(hwnd);
    CoUninitialize();
    std::printf("ALL_DROP_NATIVE_TESTS_PASSED\n");
    return 0;
}
