#include "core/theme.hpp"
#include <windows.h>

namespace drop {

bool ThemeManager::IsSystemDarkMode() {
    DWORD value = 0;
    DWORD size = sizeof(value);
    LSTATUS status = RegGetValueW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme",
        RRF_RT_REG_DWORD,
        nullptr,
        &value,
        &size
    );
    if (status != ERROR_SUCCESS) {
        return true; // Default to minimalist dark theme
    }
    return (value == 0);
}

ThemePalette ThemeManager::GetPalette(bool isDark) {
    ThemePalette p{};
    p.isDark = isDark;

    if (isDark) {
        // Pure monochrome dark (zero purple/blue)
        p.bg               = { 0.055f, 0.055f, 0.059f, 1.00f }; // #0E0E0F
        p.surface          = { 0.102f, 0.102f, 0.106f, 1.00f }; // #1A1A1B
        p.surfaceHover     = { 0.145f, 0.145f, 0.153f, 1.00f }; // #252527
        p.inputBg          = { 0.086f, 0.086f, 0.090f, 1.00f }; // #161617
        p.inputFocusBorder = { 1.000f, 1.000f, 1.000f, 0.22f };
        p.textPrimary      = { 0.961f, 0.961f, 0.969f, 1.00f }; // #F5F5F7
        p.textSecondary    = { 0.631f, 0.631f, 0.651f, 1.00f }; // #A1A1A6
        p.textMuted        = { 0.431f, 0.431f, 0.451f, 1.00f }; // #6E6E73
        p.primaryBtnBg     = { 0.961f, 0.961f, 0.969f, 1.00f }; // White button
        p.primaryBtnText   = { 0.055f, 0.055f, 0.059f, 1.00f }; // Black text
        p.pillActiveBg     = { 0.961f, 0.961f, 0.969f, 1.00f };
        p.pillActiveText   = { 0.055f, 0.055f, 0.059f, 1.00f };
        p.waveBack         = { 1.000f, 1.000f, 1.000f, 0.045f };
        p.waveMid          = { 1.000f, 1.000f, 1.000f, 0.075f };
        p.waveFront        = { 1.000f, 1.000f, 1.000f, 0.115f };
        p.chunkTrack       = { 1.000f, 1.000f, 1.000f, 0.09f };
        p.chunkFill        = { 1.000f, 1.000f, 1.000f, 0.72f };
        p.accentClean      = { 0.420f, 0.780f, 0.540f, 1.00f }; // Muted green
        p.accentThreat     = { 0.860f, 0.360f, 0.360f, 1.00f }; // Muted red
    } else {
        // Pure monochrome light
        p.bg               = { 0.969f, 0.969f, 0.973f, 1.00f }; // #F7F7F8
        p.surface          = { 0.922f, 0.922f, 0.929f, 1.00f }; // #EBEBED
        p.surfaceHover     = { 0.878f, 0.878f, 0.890f, 1.00f }; // #E0E0E3
        p.inputBg          = { 0.937f, 0.937f, 0.945f, 1.00f }; // #EFEFF1
        p.inputFocusBorder = { 0.000f, 0.000f, 0.000f, 0.20f };
        p.textPrimary      = { 0.071f, 0.071f, 0.078f, 1.00f }; // #121214
        p.textSecondary    = { 0.365f, 0.365f, 0.384f, 1.00f }; // #5D5D62
        p.textMuted        = { 0.541f, 0.541f, 0.565f, 1.00f }; // #8A8A90
        p.primaryBtnBg     = { 0.071f, 0.071f, 0.078f, 1.00f }; // Black button
        p.primaryBtnText   = { 0.980f, 0.980f, 0.984f, 1.00f }; // White text
        p.pillActiveBg     = { 0.071f, 0.071f, 0.078f, 1.00f };
        p.pillActiveText   = { 0.980f, 0.980f, 0.984f, 1.00f };
        p.waveBack         = { 0.000f, 0.000f, 0.000f, 0.035f };
        p.waveMid          = { 0.000f, 0.000f, 0.000f, 0.060f };
        p.waveFront        = { 0.000f, 0.000f, 0.000f, 0.095f };
        p.chunkTrack       = { 0.000f, 0.000f, 0.000f, 0.09f };
        p.chunkFill        = { 0.000f, 0.000f, 0.000f, 0.72f };
        p.accentClean      = { 0.190f, 0.580f, 0.340f, 1.00f };
        p.accentThreat     = { 0.760f, 0.240f, 0.240f, 1.00f };
    }
    return p;
}

} // namespace drop
