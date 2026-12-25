#pragma once

#include "../platform/language.h"
#include "theme.h"

namespace ldd {

// What the program remembers, in %APPDATA%\LightDataDiff\config.ini. Never paths or data.
struct Settings {
    int language = -1; // the one of Windows, or a Language
    ThemeChoice theme = ThemeChoice::System;
    RECT window = {}; // empty the first time
    bool maximized = false;

    void load();
    void save() const;
    void apply_language() const;
};

} // namespace ldd
