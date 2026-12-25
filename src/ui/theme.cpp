#include "theme.h"

namespace ldd {

static constexpr Theme kLight = {
    false, false,
    RGB(0xF1, 0xF3, 0xF5), RGB(0xE2, 0xE6, 0xEA), RGB(0xFF, 0xFF, 0xFF),
    RGB(0xE6, 0xE9, 0xEC), RGB(0xC3, 0xCA, 0xD1),
    RGB(0x17, 0x1C, 0x21), RGB(0x5A, 0x65, 0x70), RGB(0x1F, 0x5F, 0xBF),
    RGB(0x7A, 0x52, 0x00), RGB(0xFF, 0xEC, 0x9E),
    RGB(0x00, 0x66, 0x52), RGB(0xDD, 0xF3, 0xEC),
    RGB(0xA8, 0x32, 0x16), RGB(0xFB, 0xE6, 0xE0),
    RGB(0xE1, 0xEB, 0xFA),
};

static constexpr Theme kDark = {
    true, false,
    RGB(0x15, 0x18, 0x1B), RGB(0x2B, 0x30, 0x36), RGB(0x1C, 0x20, 0x24),
    RGB(0x2A, 0x2F, 0x35), RGB(0x47, 0x4F, 0x58),
    RGB(0xEC, 0xEF, 0xF2), RGB(0x9C, 0xA7, 0xB2), RGB(0x7F, 0xB2, 0xF5),
    RGB(0xFF, 0xD9, 0x66), RGB(0x4D, 0x40, 0x10),
    RGB(0x6F, 0xDB, 0xBB), RGB(0x14, 0x38, 0x2F),
    RGB(0xFF, 0xA0, 0x85), RGB(0x46, 0x21, 0x18),
    RGB(0x24, 0x35, 0x4B),
};

static Theme high_contrast()
{
    const COLORREF back = GetSysColor(COLOR_WINDOW), ink = GetSysColor(COLOR_WINDOWTEXT);
    return { false, true, back, back, back, ink, ink, ink, ink, GetSysColor(COLOR_HIGHLIGHT),
             ink, back, ink, back, ink, back, back };
}

Theme load_theme(ThemeChoice choice)
{
    HIGHCONTRASTW contrast = { sizeof(contrast), 0, nullptr };
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
        (contrast.dwFlags & HCF_HIGHCONTRASTON))
        return high_contrast();
    DWORD light = 1, size = sizeof(light);
    if (choice == ThemeChoice::System)
        RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
    else
        light = choice == ThemeChoice::Light;
    return light ? kLight : kDark;
}

static DWORD windows_build()
{
    using Get = LONG(WINAPI*)(OSVERSIONINFOW*);
    const Get get = from_system<Get>(L"ntdll.dll", "RtlGetVersion");
    OSVERSIONINFOW version = { sizeof(version) };
    return get && get(&version) == 0 ? version.dwBuildNumber : 0;
}

void style_window(HWND window, const Theme& theme)
{
    using Set = HRESULT(WINAPI*)(HWND, DWORD, const void*, DWORD);
    static const Set set = from_system<Set>(L"dwmapi.dll", "DwmSetWindowAttribute");
    if (!set)
        return;
    const BOOL dark = theme.dark;
    set(window, 20, &dark, sizeof(dark)); // DWMWA_USE_IMMERSIVE_DARK_MODE
    const COLORREF color = theme.high_contrast ? 0xFFFFFFFF : theme.chrome;
    set(window, 35, &color, sizeof(color)); // DWMWA_CAPTION_COLOR, only Windows 11

    // The menus. These two functions have no name, but they have been there since Windows 10 1903.
    using Prefer = int(WINAPI*)(int);
    using Flush = void(WINAPI*)();
    static const HMODULE styles = windows_build() >= 18362 ? LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32) : nullptr;
    const auto prefer = styles ? reinterpret_cast<Prefer>(reinterpret_cast<void*>(GetProcAddress(styles, MAKEINTRESOURCEA(135)))) : nullptr;
    const auto flush = styles ? reinterpret_cast<Flush>(reinterpret_cast<void*>(GetProcAddress(styles, MAKEINTRESOURCEA(136)))) : nullptr;
    if (prefer && flush) {
        prefer(theme.dark ? 2 : 3); // always dark, or never
        flush();
    }
}

void style_scroll_bars(HWND window, const Theme& theme)
{
    using Set = HRESULT(WINAPI*)(HWND, const wchar_t*, const wchar_t*);
    static const Set set = from_system<Set>(L"uxtheme.dll", "SetWindowTheme");
    if (set)
        set(window, theme.dark ? L"DarkMode_Explorer" : L"Explorer", nullptr);
}

} // namespace ldd
