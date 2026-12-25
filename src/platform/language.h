#pragma once

#include <string_view>

#include "../core/buffer.h"

namespace ldd {

enum class Language : u8 { Spanish, English };

extern Language g_language;

void use_system_language();

// Each text goes in both languages where it is used.
inline std::string_view tr(std::string_view spanish, std::string_view english)
{
    return g_language == Language::Spanish ? spanish : english;
}

inline char decimal_sign() { return g_language == Language::Spanish ? ',' : '.'; }

// 1200 is "1.200", or "1,200" in English.
std::string_view count_text(u64 n, char (&out)[32]);

} // namespace ldd
