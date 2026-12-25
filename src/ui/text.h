#pragma once

#include "../platform/language.h"

namespace ldd {

// Text for the screen, in pieces. What does not fit is lost.
struct Text {
    char data[600];
    size_t size = 0;

    Text& operator<<(std::string_view s)
    {
        size_t n = s.size() < sizeof(data) - size ? s.size() : sizeof(data) - size;
        while (n && n < s.size() && (s[n] & 0xC0) == 0x80) // a whole character
            n--;
        memcpy(data + size, s.data(), n);
        size += n;
        return *this;
    }
    Text& operator<<(u64 n)
    {
        char number[32];
        return *this << count_text(n, number);
    }
    // "1 fila", "2 filas"
    Text& count(u64 n, std::string_view one, std::string_view many) { return *this << n << " " << (n == 1 ? one : many); }
    operator std::string_view() const { return { data, size }; }
};

} // namespace ldd
