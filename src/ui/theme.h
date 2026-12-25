#pragma once

#include <windows.h>

#include "../core/buffer.h"

namespace ldd {

struct Theme {
    bool dark, high_contrast;
    COLORREF chrome;  // around the table
    COLORREF field;   // what can be clicked in it, under the mouse
    COLORREF surface; // the table
    COLORREF line, strong_line;
    COLORREF ink, muted, accent;
    // The tints go behind a cell or a row.
    COLORREF changed, changed_tint, added, added_tint, removed, removed_tint;
    COLORREF selected; // behind the rows that are chosen
};

enum class ThemeChoice : u8 { System, Light, Dark };

Theme load_theme(ThemeChoice choice);

// A function of a library that is only loaded when it is needed. Null if this Windows does not have it.
template <class F>
F from_system(const wchar_t* library, const char* name)
{
    const HMODULE module = LoadLibraryExW(library, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return module ? reinterpret_cast<F>(reinterpret_cast<void*>(GetProcAddress(module, name))) : nullptr;
}

void style_window(HWND window, const Theme& theme); // title bar
void style_scroll_bars(HWND window, const Theme& theme);

} // namespace ldd
