#include "language.h"

#include <windows.h>

namespace ldd {

Language g_language = Language::Spanish;

void use_system_language()
{
    g_language = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_SPANISH ? Language::Spanish : Language::English;
}

std::string_view count_text(u64 n, char (&out)[32])
{
    char* at = out + sizeof(out);
    int digits = 0;
    do {
        if (digits && digits % 3 == 0)
            *--at = g_language == Language::Spanish ? '.' : ',';
        *--at = static_cast<char>('0' + n % 10);
        n /= 10;
        digits++;
    } while (n);
    return { at, static_cast<size_t>(out + sizeof(out) - at) };
}

} // namespace ldd
