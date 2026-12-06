# Drop — Minimalist Monochrome Native Downloader & Subtitle Finder (C++20 / Win32 / Direct2D)

Portable, ultra-lightweight (`~775 KB`) Windows desktop popup downloader and VLC subtitle companion built with pure Win32, Direct2D 1.1, DirectWrite, and WinHTTP (zero WebView2, zero external dependencies).

## Key Features
- **Fixed Monochrome UI (`500×288px` DIP):** Seamless black/white/neutral-gray card with automatic Windows Dark & Light theme synchronization (`AppsUseLightTheme` + `WM_SETTINGCHANGE`) and manual theme toggle.
- **Inline Live Status Header:** Displays live status directly beside `Drop` without cluttered boxes or dividers, plus `[Download | Subtitles]` tab switcher and clean 4-row Settings overlay.
- **Zero-Frame-Drop Liquid Wave Engine:** Direct2D 3-layer monochrome sine wave animation (`DrawLiquidWaves`) with clamped delta-time physics and automatic timer shutdown when idle (`0%` idle CPU + working-set trim).
- **Smart Link Pre-Check & 8x Chunk Downloader:** Uses `HEAD` with browser `User-Agent`, falling back to `GET` `Range: bytes=0-0`; splits range-capable downloads into up to 8 parallel WinHTTP streams with Pause/Resume persistence, or runs a single-stream Normal download.
- **ZIP Range Inspector & Direct VLC Stream:** Reads remote ZIP central directories via HTTP Range requests and streams uncompressed (`Store`) videos directly to installed VLC Media Player over a local Range proxy.
- **Subtitle Finder + Free বাংলা Auto-Translation:** Searches online `.srt` subtitles or loads local `.srt`/`.vtt`/`.ass` files, auto-translates to UTF-8 BOM বাংলা `.bn.srt` (zero API keys needed), and applies live to running VLC or launches VLC directly.
- **Quarantine Staging Pipeline (Safe Mode):** Downloads to `%LOCALAPPDATA%\Drop\staging\*.part`, runs magic-byte spoof verification and Windows Defender CLI scan (`MpCmdRun.exe -Scan -ScanType 3`), and atomically moves clean files to your chosen folder.

## Build & Test Instructions (Windows / MSVC)
1. Install **Visual Studio 2022/2026** (or Build Tools) with **Desktop development with C++** and **CMake**.
2. Build & run tests:
   ```bat
   build.bat
   ctest --test-dir build -C Release --output-on-failure
   ```
3. Output binary: `build\Release\Drop.exe` (statically linked with `/MT` — single portable `.exe`), installer via `drop_setup.iss` -> `installer\Drop-Setup.exe`.

## Project Layout
- `src/main.cpp` — Entry point, Per-Monitor DPI v2, COM & message loop
- `src/core/` — `types.hpp`, `theme.*` (dark/light palettes), `history.*`, `utf.hpp`, `inflate.hpp`
- `src/net/` — `downloader.*` (link probe + 8-chunk/normal downloader) & `zip_inspector.*` (remote ZIP inspector + VLC HTTP range proxy)
- `src/security/scanner.hpp|cpp` — Magic-byte spoof check, Defender CLI scanner, atomic move/cleanup
- `src/subtitles/sub_engine.hpp|cpp` — Online `.srt` finder, parser, free বাংলা translator & exporter
- `src/vlc/vlc_launcher.hpp|cpp` — Installed VLC detection, launch & crash-free live HTTP subtitle apply
- `src/ui/renderer.hpp|cpp` — Direct2D 1.1 / DirectWrite UI + 3-layer liquid wave renderer
- `src/ui/window.hpp|cpp` — Borderless rounded Win32 host, hit-testing, animations, input, clipboard & drag-drop
- `tests/drop_tests.cpp` — Native Direct2D offscreen render, HitTest & engine checks (`DropTests`)
