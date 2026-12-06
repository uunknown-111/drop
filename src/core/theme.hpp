#pragma once

#include "core/types.hpp"

namespace drop {

class ThemeManager {
public:
    static bool IsSystemDarkMode();
    static ThemePalette GetPalette(bool isDark);
};

} // namespace drop
