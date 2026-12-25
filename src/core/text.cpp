#include "text.h"

#include <emmintrin.h>

namespace ldd {

// ---- Encoding ----

Encoding detect_encoding(const char* data, size_t size, size_t* skip)
{
    const u8* p = reinterpret_cast<const u8*>(data);
    *skip = 0;
    if (size >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) {
        *skip = 3;
        return Encoding::Utf8;
    }
    if (size >= 2 && p[0] == 0xFF && p[1] == 0xFE) {
        *skip = 2;
        return Encoding::Utf16Le;
    }
    if (size >= 2 && p[0] == 0xFE && p[1] == 0xFF) {
        *skip = 2;
        return Encoding::Utf16Be;
    }
    // Text for Latin languages in UTF-16 has a zero in almost every other byte.
    const size_t pairs = (size < 65536 ? size : 65536) / 2;
    size_t even = 0, odd = 0;
    for (size_t i = 0; i < pairs; i++) {
        even += p[2 * i] == 0;
        odd += p[2 * i + 1] == 0;
    }
    if (pairs && odd * 10 >= pairs * 7 && even * 20 <= pairs)
        return Encoding::Utf16Le;
    if (pairs && even * 10 >= pairs * 7 && odd * 20 <= pairs)
        return Encoding::Utf16Be;
    return Encoding::Utf8;
}

void Utf8Check::feed(const char* data, size_t size)
{
    const u8* p = reinterpret_cast<const u8*>(data);
    size_t i = 0;
    while (i < size) {
        if (!missing_) {
            while (i + 16 <= size &&
                   !_mm_movemask_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p + i))))
                i += 16;
            if (i == size)
                return;
        }
        const u8 c = p[i];
        if (missing_) {
            if (c < low_ || c > high_) {
                bad++;
                missing_ = 0;
                low_ = 0x80;
                high_ = 0xBF;
                continue; // this byte may start another character
            }
            low_ = 0x80;
            high_ = 0xBF;
            if (--missing_ == 0)
                good++;
        } else if (c >= 0x80) {
            if (c >= 0xC2 && c <= 0xDF) {
                missing_ = 1;
            } else if (c >= 0xE0 && c <= 0xEF) {
                missing_ = 2;
                low_ = c == 0xE0 ? 0xA0 : 0x80;
                high_ = c == 0xED ? 0x9F : 0xBF;
            } else if (c >= 0xF0 && c <= 0xF4) {
                missing_ = 3;
                low_ = c == 0xF0 ? 0x90 : 0x80;
                high_ = c == 0xF4 ? 0x8F : 0xBF;
            } else {
                bad++;
            }
        }
        i++;
    }
}

void Utf8Check::finish()
{
    if (missing_)
        bad++;
    missing_ = 0;
}

char* put_utf8(char* out, u32 c)
{
    if (c < 0x80) {
        *out++ = static_cast<char>(c);
    } else if (c < 0x800) {
        *out++ = static_cast<char>(0xC0 | (c >> 6));
        *out++ = static_cast<char>(0x80 | (c & 63));
    } else if (c < 0x10000) {
        *out++ = static_cast<char>(0xE0 | (c >> 12));
        *out++ = static_cast<char>(0x80 | ((c >> 6) & 63));
        *out++ = static_cast<char>(0x80 | (c & 63));
    } else {
        *out++ = static_cast<char>(0xF0 | (c >> 18));
        *out++ = static_cast<char>(0x80 | ((c >> 12) & 63));
        *out++ = static_cast<char>(0x80 | ((c >> 6) & 63));
        *out++ = static_cast<char>(0x80 | (c & 63));
    }
    return out;
}

u32 next_char(const char*& p, const char* end)
{
    const u8 c = static_cast<u8>(*p++);
    if (c < 0x80)
        return c;
    const int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
    u32 value = c & (0x3Fu >> more);
    const char* q = p;
    for (int i = 0; i < more; i++, q++) {
        if (q == end || (*q & 0xC0) != 0x80)
            return 0xFFFD;
        value = value << 6 | (static_cast<u8>(*q) & 0x3F);
    }
    if (c < 0xC2 || c > 0xF4 || (more == 2 && value < 0x800) || (more == 3 && value < 0x10000) || value > 0x10FFFF ||
        (value >= 0xD800 && value < 0xE000))
        return 0xFFFD;
    p = q;
    return value;
}

size_t char_size(std::string_view s, size_t at)
{
    const char* const from = s.data() + at;
    const char* p = from;
    next_char(p, s.data() + s.size());
    return p - from > 1 ? static_cast<size_t>(p - from) : 0;
}

char* Utf16Decoder::put(char* out, u32 unit)
{
    if (high_) {
        if (unit >= 0xDC00 && unit <= 0xDFFF) {
            out = put_utf8(out, 0x10000 + ((high_ - 0xD800) << 10) + (unit - 0xDC00));
            high_ = 0;
            return out;
        }
        out = put_utf8(out, 0xFFFD);
        bad++;
        high_ = 0;
    }
    if (unit >= 0xD800 && unit <= 0xDBFF) {
        high_ = unit;
        return out;
    }
    if (unit >= 0xDC00 && unit <= 0xDFFF) {
        bad++;
        unit = 0xFFFD;
    }
    return put_utf8(out, unit);
}

size_t Utf16Decoder::feed(const char* data, size_t size, char* out)
{
    const u8* p = reinterpret_cast<const u8*>(data);
    char* const start = out;
    size_t i = 0;
    if (has_half_ && size) {
        out = put(out, big_endian ? (half_ << 8 | p[0]) : (p[0] << 8 | half_));
        has_half_ = false;
        i = 1;
    }
    const __m128i not_ascii = _mm_set1_epi16(static_cast<short>(0xFF80));
    const __m128i zero = _mm_setzero_si128();
    while (i + 1 < size) {
        if (!high_ && i + 16 <= size) {
            __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + i));
            if (big_endian)
                v = _mm_or_si128(_mm_slli_epi16(v, 8), _mm_srli_epi16(v, 8));
            if (_mm_movemask_epi8(_mm_cmpeq_epi16(_mm_and_si128(v, not_ascii), zero)) == 0xFFFF) {
                _mm_storel_epi64(reinterpret_cast<__m128i*>(out), _mm_packus_epi16(v, v));
                out += 8;
                i += 16;
                continue;
            }
        }
        out = put(out, big_endian ? (p[i] << 8 | p[i + 1]) : (p[i + 1] << 8 | p[i]));
        i += 2;
    }
    if (i < size) {
        half_ = p[i];
        has_half_ = true;
    }
    return static_cast<size_t>(out - start);
}

size_t Utf16Decoder::finish(char* out)
{
    char* const start = out;
    if (high_) {
        out = put_utf8(out, 0xFFFD);
        bad++;
    }
    if (has_half_) {
        out = put_utf8(out, 0xFFFD);
        bad++;
    }
    high_ = 0;
    has_half_ = false;
    return static_cast<size_t>(out - start);
}

// 0x80 to 0x9F. The five that mean nothing keep their number, as Windows does.
static const u32 kWindows1252[32] = {
    0x20AC, 0x81,   0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
    0x2039, 0x0152, 0x8D,   0x017D, 0x8F,   0x90,   0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
    0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D,   0x017E, 0x0178,
};

static u32 from_windows1252(u8 c)
{
    return c >= 0x80 && c < 0xA0 ? kWindows1252[c - 0x80] : c;
}

Status windows1252_to_utf8(Array<char>* text, size_t from, size_t max_end, size_t* size, u64* bad)
{
    const size_t old_end = from + *size;
    size_t extra = 0;
    for (size_t i = from; i < old_end; i++) {
        const u8 c = static_cast<u8>((*text)[i]);
        if (c < 0x80)
            continue;
        const u32 to = from_windows1252(c);
        extra += to >= 0x800 ? 2 : 1;
        *bad += to == c && c < 0xA0;
    }
    if (!extra)
        return Status::Ok;
    if (old_end + extra > max_end)
        return Status::FileTooBig;
    if (!text->resize(old_end + extra + kPad))
        return Status::NoMemory;

    // From the end, so nothing is overwritten before it is read.
    char* const p = text->data();
    size_t in = old_end, out = old_end + extra;
    while (in > from) {
        const u8 c = static_cast<u8>(p[--in]);
        if (c < 0x80) {
            p[--out] = static_cast<char>(c);
            continue;
        }
        char bytes[4];
        size_t n = static_cast<size_t>(put_utf8(bytes, from_windows1252(c)) - bytes);
        while (n)
            p[--out] = bytes[--n];
    }
    *size += extra;
    memset(p + from + *size, 0, kPad);
    return Status::Ok;
}

std::string_view trim(std::string_view s)
{
    const auto is_blank = [](char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    };
    for (;;) {
        if (!s.empty() && is_blank(s.front()))
            s.remove_prefix(1);
        else if (s.size() >= 2 && s[0] == '\xC2' && s[1] == '\xA0')
            s.remove_prefix(2);
        else
            break;
    }
    for (;;) {
        if (!s.empty() && is_blank(s.back()))
            s.remove_suffix(1);
        else if (s.size() >= 2 && s[s.size() - 2] == '\xC2' && s[s.size() - 1] == '\xA0')
            s.remove_suffix(2);
        else
            break;
    }
    return s;
}

// ---- Numbers as text ----

static bool is_digit(char c) { return c >= '0' && c <= '9'; }

bool parse_decimal(std::string_view s, char point, Decimal* out)
{
    const char group = point == '.' ? ',' : '.';
    const size_t n = s.size();
    size_t i = 0;
    *out = {};
    if (n && (s[0] == '-' || s[0] == '+')) {
        out->negative = s[0] == '-';
        i = 1;
    }
    size_t run = 0; // digits since the last group separator
    bool grouped = false;
    for (; i < n; i++) {
        if (is_digit(s[i])) {
            if (out->whole_size == sizeof(out->whole))
                return false;
            out->whole[out->whole_size++] = s[i];
            run++;
        } else if (s[i] == group) {
            if (grouped ? run != 3 : (run < 1 || run > 3))
                return false;
            grouped = true;
            run = 0;
        } else {
            break;
        }
    }
    if (grouped && run != 3)
        return false;
    if (out->whole_size > 1 && out->whole[0] == '0')
        return false;
    if (i < n) {
        if (s[i] != point || ++i == n)
            return false;
        out->fraction = s.data() + i;
        out->fraction_size = n - i;
        for (; i < n; i++) {
            if (!is_digit(s[i]))
                return false;
        }
        while (out->fraction_size && out->fraction[out->fraction_size - 1] == '0')
            out->fraction_size--;
    } else if (!out->whole_size) {
        return false;
    }
    if (out->whole_size == 1 && out->whole[0] == '0')
        out->whole_size = 0;
    if (!out->whole_size && !out->fraction_size)
        out->negative = false;
    return true;
}

bool same_value(const Decimal& a, const Decimal& b)
{
    return a.negative == b.negative && a.whole_size == b.whole_size &&
           a.fraction_size == b.fraction_size && !memcmp(a.whole, b.whole, a.whole_size) &&
           (!a.fraction_size || !memcmp(a.fraction, b.fraction, a.fraction_size));
}

double to_double(const Decimal& d)
{
    double value = 0;
    for (size_t i = 0; i < d.whole_size; i++)
        value = value * 10 + (d.whole[i] - '0');
    double unit = 1;
    for (size_t i = 0; i < d.fraction_size && i < 300; i++) {
        unit /= 10;
        value += (d.fraction[i] - '0') * unit;
    }
    return d.negative ? -value : value;
}

bool is_number(std::string_view s)
{
    Decimal d;
    return parse_decimal(s, '.', &d) || parse_decimal(s, ',', &d);
}

Evidence point_evidence(std::string_view s)
{
    size_t signs = 0, at = 0; // how many . and , and where the last one is
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '.' || s[i] == ',') {
            signs++;
            at = i;
        } else if (!is_digit(s[i]) && (i || (s[i] != '-' && s[i] != '+'))) {
            return Evidence::None; // text: almost always seen in its first letter
        }
    }
    if (!signs)
        return Evidence::None;
    const size_t start = is_digit(s[0]) ? 0 : 1;
    if (signs == 1 && at > start && at <= start + 3 && at + 4 == s.size() && s[start] != '0')
        return Evidence::Ambiguous; // 1.234
    Decimal dot, comma;
    const bool is_dot = parse_decimal(s, '.', &dot);
    const bool is_comma = parse_decimal(s, ',', &comma);
    if (is_dot && is_comma)
        return same_value(dot, comma) ? Evidence::None : Evidence::Ambiguous;
    return is_dot ? Evidence::Dot : is_comma ? Evidence::Comma : Evidence::None;
}

// The ways to read a value, one or two.
static int readings(std::string_view s, Point point, Decimal out[2])
{
    int n = 0;
    if (point != Point::Comma && parse_decimal(s, '.', &out[n]))
        n++;
    if (point != Point::Dot && parse_decimal(s, ',', &out[n]))
        n++;
    return n;
}

static CellDiff compare_numbers(std::string_view a, std::string_view b, Point point_a, Point point_b)
{
    Decimal x[2], y[2];
    const int nx = readings(a, point_a, x);
    const int ny = nx ? readings(b, point_b, y) : 0;
    bool equal = false, different = false;
    for (int i = 0; i < nx; i++) {
        for (int j = 0; j < ny; j++)
            (same_value(x[i], y[j]) ? equal : different) = true;
    }
    return !equal ? CellDiff::Different : different ? CellDiff::Depends : CellDiff::SameValue;
}

CellDiff compare_cells(std::string_view a, std::string_view b, Point point_a, Point point_b)
{
    if (a == b) {
        // The same text is another number only if each file uses a different decimal sign.
        const bool opposite = (point_a == Point::Dot && point_b == Point::Comma) ||
                              (point_a == Point::Comma && point_b == Point::Dot);
        return opposite && is_number(a) &&
                       compare_numbers(a, b, Point::Unknown, Point::Unknown) == CellDiff::Depends &&
                       compare_numbers(a, b, point_a, point_b) == CellDiff::Different
                   ? CellDiff::Different
                   : CellDiff::Same;
    }
    const auto may_be_number = [](std::string_view s) {
        return !s.empty() && (is_digit(s[0]) || s[0] == '-' || s[0] == '+' || s[0] == '.' || s[0] == ',');
    };
    if (!may_be_number(a) || !may_be_number(b))
        return CellDiff::Different;
    // The decimal sign of the column only decides when both ways of reading are possible.
    const CellDiff found = compare_numbers(a, b, Point::Unknown, Point::Unknown);
    if (found != CellDiff::Depends || (point_a == Point::Unknown && point_b == Point::Unknown))
        return found;
    if (point_a == Point::Mixed || point_b == Point::Mixed)
        return CellDiff::Different;
    return compare_numbers(a, b, point_a, point_b);
}

} // namespace ldd
