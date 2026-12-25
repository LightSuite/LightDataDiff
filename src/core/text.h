#pragma once

#include <string_view>

#include "buffer.h"

namespace ldd {

// Zero bytes after every text, so it can be read in blocks without checking its end.
constexpr size_t kPad = 64;

enum class Encoding : u8 { Auto, Utf8, Utf16Le, Utf16Be, Windows1252 };

// `skip` receives the size of the byte order mark. Utf8 is a guess until Utf8Check confirms it.
Encoding detect_encoding(const char* data, size_t size, size_t* skip);

char* put_utf8(char* out, u32 c); // returns where it ends

// The character at `p`, which moves after it. A damaged byte gives U+FFFD.
u32 next_char(const char*& p, const char* end);

// Bytes of the character of two or more that starts there, zero if it is damaged.
size_t char_size(std::string_view s, size_t at);

// Checks a text that arrives in pieces.
struct Utf8Check {
    u64 good = 0; // characters of two bytes or more
    u64 bad = 0;

    void feed(const char* data, size_t size);
    void finish();

private:
    u8 missing_ = 0; // bytes that the current character still needs
    u8 low_ = 0x80, high_ = 0xBF;
};

// Converts UTF-16 that arrives in pieces. `out` needs room for utf16_room(size) bytes.
struct Utf16Decoder {
    bool big_endian = false;
    u64 bad = 0;

    static size_t utf16_room(size_t bytes) { return bytes / 2 * 3 + 16; }
    size_t feed(const char* data, size_t size, char* out);
    size_t finish(char* out);

private:
    char* put(char* out, u32 unit);

    bool has_half_ = false;
    u8 half_ = 0;
    u32 high_ = 0;
};

// Replaces `*size` bytes of Windows-1252 at text[from] with UTF-8, in the same buffer.
// `bad` receives how many bytes mean nothing in Windows-1252.
Status windows1252_to_utf8(Array<char>* text, size_t from, size_t max_end, size_t* size, u64* bad);

// Without spaces, tabs, line breaks and no-break spaces at the ends.
std::string_view trim(std::string_view s);

// ---- Numbers as text ----

// Decimal sign of a column. Mixed: the column uses both, so doubtful values are not compared.
enum class Point : u8 { Unknown, Dot, Comma, Mixed };

struct Decimal {
    char whole[15]; // digits without separators or leading zeros
    u8 whole_size;
    bool negative;
    const char* fraction; // digits without trailing zeros
    size_t fraction_size;
};

// False if it is not a number, or if it may be a code: 007, more than 15 whole digits, 1E5.
bool parse_decimal(std::string_view s, char point, Decimal* out);
bool same_value(const Decimal& a, const Decimal& b);
double to_double(const Decimal& d);

bool is_number(std::string_view s); // with either decimal sign

enum class Evidence : u8 { None, Dot, Comma, Ambiguous };

// What one value says about the decimal sign of its column.
Evidence point_evidence(std::string_view s);

enum class CellDiff : u8 {
    Same,
    SameValue, // another text for the same number
    Different,
    Depends,   // on the decimal sign or on the order of the dates, still unknown
};

CellDiff compare_cells(std::string_view a, std::string_view b, Point point_a, Point point_b);

} // namespace ldd
