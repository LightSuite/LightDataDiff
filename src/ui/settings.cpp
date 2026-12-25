#include "settings.h"

namespace ldd {

static constexpr wchar_t kProgram[] = L"program", kWindow[] = L"window";

// Empty if there is no such folder. `make`: creates it.
static bool find_file(bool make, wchar_t (&out)[600])
{
    const DWORD n = GetEnvironmentVariableW(L"APPDATA", out, 500);
    if (!n || n >= 500)
        return false;
    wcscpy_s(out + n, 600 - n, L"\\LightDataDiff");
    if (make && !CreateDirectoryW(out, nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
        return false;
    wcscat_s(out, 600, L"\\config.ini");
    return true;
}

void Settings::load()
{
    wchar_t file[600], word[20];
    if (!find_file(false, file))
        return;
    GetPrivateProfileStringW(kProgram, L"language", L"", word, 20, file);
    language = !wcscmp(word, L"es") ? 0 : !wcscmp(word, L"en") ? 1 : -1;
    GetPrivateProfileStringW(kProgram, L"theme", L"", word, 20, file);
    theme = !wcscmp(word, L"light") ? ThemeChoice::Light : !wcscmp(word, L"dark") ? ThemeChoice::Dark : ThemeChoice::System;
    const auto number = [&](const wchar_t* name) {
        const int v = static_cast<int>(GetPrivateProfileIntW(kWindow, name, 0, file));
        return v > -100000 && v < 100000 ? v : 0;
    };
    window = { number(L"left"), number(L"top"), number(L"right"), number(L"bottom") };
    maximized = number(L"maximized") == 1;
}

void Settings::save() const
{
    wchar_t file[600];
    if (!find_file(true, file))
        return;
    WritePrivateProfileStringW(kProgram, L"language", language == 0 ? L"es" : language == 1 ? L"en" : L"system", file);
    WritePrivateProfileStringW(kProgram, L"theme", theme == ThemeChoice::Light ? L"light" : theme == ThemeChoice::Dark ? L"dark" : L"system", file);
    const auto number = [&](const wchar_t* name, int v) {
        wchar_t text[16];
        _itow_s(v, text, 10);
        WritePrivateProfileStringW(kWindow, name, text, file);
    };
    number(L"left", window.left);
    number(L"top", window.top);
    number(L"right", window.right);
    number(L"bottom", window.bottom);
    number(L"maximized", maximized);
}

void Settings::apply_language() const
{
    if (language < 0)
        use_system_language();
    else
        g_language = static_cast<Language>(language);
}

} // namespace ldd
