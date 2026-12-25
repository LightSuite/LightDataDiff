#include "value.h"

namespace ldd {

static bool is_digit(char c) { return c >= '0' && c <= '9'; }

// ---- Numbers ----

static constexpr int kDigits = 15; // that Excel keeps
static constexpr int kMostDigits = 40;
static constexpr size_t kLongestNumber = 1000; // anything longer is a text

// Collects the digits of a number, from left to right, and writes it without exponent. With more than
// 15 before the point it may be a code, so none of them is lost.
struct Digits {
    char digits[kMostDigits];
    int count = 0;
    int point = 0; // the number is 0.digits x 10^point
    bool cut = false;

    void add(std::string_view s, bool whole)
    {
        for (const char c : s) {
            const bool leading = !count && c == '0';
            if (whole ? !leading : leading)
                point += whole ? 1 : -1;
            if (!leading && count < kMostDigits)
                digits[count++] = c;
            else if (!leading && c != '0')
                cut = true;
        }
    }

    size_t write(bool negative, char* out)
    {
        if (point > kDigits) {
            if (cut)
                return 0;
        } else if (count > kDigits) {
            count = kDigits;
            if (digits[kDigits] >= '5') {
                while (count && digits[count - 1] == '9')
                    count--;
                if (count) {
                    digits[count - 1]++;
                } else {
                    digits[count++] = '1';
                    point++;
                }
            }
        }
        while (count && digits[count - 1] == '0')
            count--;
        char* to = out;
        if (!count) {
            *to = '0';
            return 1;
        }
        if (point > 330 || point < -330)
            return 0;
        if (negative)
            *to++ = '-';
        if (point <= 0) {
            *to++ = '0';
            *to++ = '.';
            for (int i = point; i < 0; i++)
                *to++ = '0';
        }
        for (int i = 0; i < count; i++) {
            if (i && i == point)
                *to++ = '.';
            *to++ = digits[i];
        }
        for (int i = count; i < point; i++)
            *to++ = '0';
        return static_cast<size_t>(to - out);
    }
};

size_t number_text(std::string_view s, char* out)
{
    const char* p = s.data();
    const char* const end = p + s.size();
    const bool negative = p < end && *p == '-';
    p += p < end && (*p == '-' || *p == '+');
    const auto run = [&] {
        const char* const from = p;
        while (p < end && is_digit(*p))
            p++;
        return std::string_view(from, static_cast<size_t>(p - from));
    };
    if (s.size() > kLongestNumber)
        return 0;
    const std::string_view whole = run();
    if (p == end && !whole.empty() && whole.size() <= kDigits && (whole[0] != '0' || s.size() == 1)) {
        memcpy(out, s.data(), s.size()); // almost every whole number
        if (s[0] != '+')
            return s.size();
    }
    std::string_view fraction;
    if (p < end && *p == '.') {
        p++;
        fraction = run();
    }
    if (whole.empty() && fraction.empty())
        return 0;
    Digits d;
    d.add(whole, true);
    d.add(fraction, false);
    if (p < end && (*p == 'e' || *p == 'E')) {
        p++;
        const bool minus = p < end && *p == '-';
        p += p < end && (*p == '-' || *p == '+');
        const std::string_view exponent = run();
        int e = 0;
        for (const char c : exponent)
            e = e < 100000 ? e * 10 + (c - '0') : e;
        if (exponent.empty())
            return 0;
        d.point += minus ? -e : e;
    }
    return p == end ? d.write(negative, out) : 0;
}

// ---- Dates ----

static bool is_leap(u32 year)
{
    return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0 || year == 1900; // as in Excel
}

static u32 days_in(u32 year, u32 month)
{
    static constexpr u8 kDays[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    return kDays[month - 1] + (month == 2 && is_leap(year));
}

static char* put_digits(char* to, u32 v, u32 width)
{
    char d[10];
    u32 n = 0;
    do {
        d[n++] = static_cast<char>('0' + v % 10);
        v /= 10;
    } while (v || n < width);
    while (n)
        *to++ = d[--n];
    return to;
}

static char* put_date(char* to, u32 year, u32 month, u32 day)
{
    to = put_digits(to, year, 4);
    *to++ = '-';
    to = put_digits(to, month, 2);
    *to++ = '-';
    return put_digits(to, day, 2);
}

static char* put_time(char* to, u32 hours, u32 ms) // of the hour
{
    to = put_digits(to, hours, 2);
    *to++ = ':';
    to = put_digits(to, ms / 60000, 2);
    *to++ = ':';
    to = put_digits(to, ms / 1000 % 60, 2);
    if (ms % 1000) {
        *to++ = '.';
        to = put_digits(to, ms % 1000, 3);
    }
    return to;
}

DateStyle date_style(std::string_view format)
{
    bool date = false, month = false, time = false;
    for (size_t i = 0; i < format.size(); i++) {
        const char c = format[i], low = static_cast<char>(c | 32);
        if (c == '"') {
            i = format.find('"', i + 1);
            if (i == std::string_view::npos)
                break;
        } else if (c == '\\' || c == '_' || c == '*') {
            i++; // the next one is shown as it is
        } else if (c == '[') {
            const size_t close = format.find(']', i);
            const char first = i + 1 < format.size() ? static_cast<char>(format[i + 1] | 32) : ' ';
            if (close == std::string_view::npos)
                break;
            bool same = first == 'h' || first == 'm' || first == 's';
            for (size_t k = i + 1; k < close; k++)
                same &= (format[k] | 32) == first;
            if (same)
                return DateStyle::Elapsed; // [h]:mm
            i = close;                     // a color, a language or a condition
        } else if (c == ';') {
            break; // the rest is for negative numbers
        } else if (low == 'd' || low == 'y') {
            date = true;
        } else if (low == 'm') {
            month = true;
        } else if (low == 'h' || low == 's') {
            time = true;
        } else if (low == 'g' && (format.substr(i, 7) == "General" || format.substr(i, 7) == "GENERAL")) {
            i += 6;
        }
    }
    return date || (month && !time) ? DateStyle::Date : time ? DateStyle::Time : DateStyle::None;
}

DateStyle date_style(u32 id)
{
    if (id == 46)
        return DateStyle::Elapsed;
    if ((id >= 18 && id <= 21) || id == 45 || id == 47)
        return DateStyle::Time;
    // From 27 and from 50 are the ones of the Asian versions.
    return (id >= 14 && id <= 22) || (id >= 27 && id <= 36) || (id >= 50 && id <= 58) ? DateStyle::Date
                                                                                       : DateStyle::None;
}

size_t date_text(std::string_view stored, DateStyle style, bool from_1904, char* out)
{
    char number[kMaxValue];
    const size_t n = number_text(stored, number);
    if (!n || number[0] == '-')
        return 0;
    size_t i = 0;
    u32 days = 0;
    for (; i < n && is_digit(number[i]); i++) {
        days = days * 10 + static_cast<u32>(number[i] - '0');
        if (days > 2958465) // 9999-12-31
            return 0;
    }
    u64 part = 0; // of the day, in 11 digits: less than a millisecond
    i++;
    for (int k = 0; k < 11; k++, i++)
        part = part * 10 + (i < n ? static_cast<u64>(number[i] - '0') : 0);
    u32 ms = static_cast<u32>((part * 86400000 + 50000000000) / 100000000000);
    if (ms == 86400000) {
        ms = 0;
        days++;
    }
    const u32 hours = ms / 3600000;
    if (style == DateStyle::Elapsed)
        return static_cast<size_t>(put_time(out, days * 24 + hours, ms % 3600000) - out);
    if (style == DateStyle::Time && !days)
        return static_cast<size_t>(put_time(out, hours, ms % 3600000) - out);
    if (from_1904)
        days += 1462;
    if (days > 2958465)
        return 0;

    u32 year = 1900, month = 1, day = days;
    if (days <= 60) { // Excel counts a 29th of February that never was, and shows day 0 as it is
        if (days > 31) {
            month = 2;
            day = days - 31;
        }
    } else { // the year starts in March, so that the extra day is the last one
        const u32 since = days + 693899; // the 1st of March of year 0
        const u32 era = since / 146097, of_era = since % 146097;
        const u32 y = (of_era - of_era / 1460 + of_era / 36524 - of_era / 146096) / 365;
        const u32 of_year = of_era - (365 * y + y / 4 - y / 100);
        const u32 m = (5 * of_year + 2) / 153;
        day = of_year - (153 * m + 2) / 5 + 1;
        month = m < 10 ? m + 3 : m - 9;
        year = y + era * 400 + (month <= 2);
    }
    char* to = put_date(out, year, month, day);
    if (ms) {
        *to++ = ' ';
        to = put_time(to, hours, ms % 3600000);
    }
    return static_cast<size_t>(to - out);
}

// Reads digits, at most `most`. Returns how many.
static u32 take_digits(std::string_view* s, u32 most, u32* out)
{
    u32 n = 0;
    *out = 0;
    while (n < most && !s->empty() && is_digit(s->front())) {
        *out = *out * 10 + static_cast<u32>(s->front() - '0');
        s->remove_prefix(1);
        n++;
    }
    return n;
}

static bool take(std::string_view* s, char c)
{
    if (s->empty() || s->front() != c)
        return false;
    s->remove_prefix(1);
    return true;
}

// 10:30, 10:30:15.250, 10:30 p. m.
static bool read_time(std::string_view s, bool of_day, u32* hours, u32* ms)
{
    u32 minutes, seconds = 0, thousandths = 0;
    if (!take_digits(&s, of_day ? 2 : 6, hours) || !take(&s, ':') || take_digits(&s, 2, &minutes) != 2 ||
        minutes > 59)
        return false;
    if (take(&s, ':')) {
        if (take_digits(&s, 2, &seconds) != 2 || seconds > 59)
            return false;
        if (take(&s, '.') || take(&s, ',')) {
            u32 unit = 100, n = 0;
            for (; !s.empty() && is_digit(s.front()); n++, unit /= 10) {
                thousandths += static_cast<u32>(s.front() - '0') * unit;
                s.remove_prefix(1);
            }
            if (!n)
                return false;
        }
    }
    char half[3] = {}; // am or pm
    u32 n = 0;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == ' ' || s[i] == '.')
            continue;
        if (s.substr(i, 2) == "\xC2\xA0") { // both spaces that do not break a line
            i += 1;
        } else if (s.substr(i, 3) == "\xE2\x80\xAF") {
            i += 2;
        } else if (n == 2) {
            return false;
        } else {
            half[n++] = s[i] >= 'A' && s[i] <= 'Z' ? static_cast<char>(s[i] | 32) : s[i];
        }
    }
    if (n == 1 && s == "Z") {
        // the time of a workbook in ISO format
    } else if (n) {
        if (n != 2 || half[1] != 'm' || (half[0] != 'a' && half[0] != 'p') || !*hours || *hours > 12)
            return false;
        *hours = *hours % 12 + (half[0] == 'p' ? 12 : 0);
    } else if (!s.empty()) {
        return false;
    }
    if (of_day && *hours > 23)
        return false;
    *ms = (minutes * 60 + seconds) * 1000 + thousandths;
    return true;
}

size_t read_date(std::string_view s, u8 order, char* out)
{
    s = trim(s);
    if (s.size() < 4 || !is_digit(s[0]))
        return 0;
    u32 hours, ms;
    const size_t sign = s.find_first_not_of("0123456789");
    if (sign == std::string_view::npos)
        return 0;
    const char c = s[sign];
    if (c == ':')
        return read_time(s, false, &hours, &ms) ? static_cast<size_t>(put_time(out, hours, ms) - out) : 0;
    if (c != '/' && c != '-' && c != '.')
        return 0;
    u32 v[3], n[3];
    for (int i = 0; i < 3; i++) {
        n[i] = take_digits(&s, 4, &v[i]);
        if (!n[i] || (i < 2 && !take(&s, c)))
            return 0;
    }
    u32 year, month, day, digits;
    if (n[0] == 4 || order == kYearFirst) { // with four digits there is no doubt
        year = v[0], month = v[1], day = v[2], digits = n[0];
        if (n[1] > 2 || n[2] > 2)
            return 0;
    } else {
        year = v[2], digits = n[2];
        day = order == kDayFirst ? v[0] : v[1];
        month = order == kDayFirst ? v[1] : v[0];
        if (n[0] > 2 || n[1] > 2)
            return 0;
    }
    if (digits == 2)
        year += year < 30 ? 2000 : 1900; // as Excel does
    else if (digits != 4)
        return 0;
    if (year < 1900 || !month || month > 12 || !day || day > days_in(year, month))
        return 0;
    char* to = put_date(out, year, month, day);
    if (s.empty())
        return static_cast<size_t>(to - out);
    if (!take(&s, 'T')) {
        take(&s, ',');
        if (!take(&s, ' '))
            return 0;
    }
    if (!read_time(trim(s), true, &hours, &ms))
        return 0;
    if (hours || ms) {
        *to++ = ' ';
        to = put_time(to, hours, ms);
    }
    return static_cast<size_t>(to - out);
}

u8 date_orders(std::string_view s)
{
    s = trim(s);
    if (s.size() < 4 || !is_digit(s[0]) || s.size() > 40) // almost everything else
        return 0;
    char out[3][kMaxValue];
    size_t n[3];
    u8 orders = 0;
    for (int i = 0; i < 3; i++) {
        n[i] = read_date(s, static_cast<u8>(1 << i), out[i]);
        orders |= n[i] ? 1 << i : 0;
    }
    const auto same = [&](int i) { return n[i] == n[0] && !memcmp(out[i], out[0], n[0]); };
    return orders == kAnyOrder && same(1) && same(2) ? 0 : orders;
}

// ---- Comparison ----

static CellDiff compare_date(std::string_view date, std::string_view text, u8 orders)
{
    bool equal = false, different = false;
    for (const u8 order : { kDayFirst, kMonthFirst, kYearFirst }) {
        char out[kMaxValue];
        const size_t n = orders & order ? read_date(text, order, out) : 0;
        if (n)
            (std::string_view(out, n) == date ? equal : different) = true;
    }
    return !equal ? CellDiff::Different : different ? CellDiff::Depends : CellDiff::SameValue;
}

static bool is_word(std::string_view s, std::string_view word)
{
    if (s.size() != word.size())
        return false;
    for (size_t i = 0; i < s.size(); i++) {
        if ((s[i] & ~32) != word[i])
            return false;
    }
    return true;
}

static CellDiff compare_bool(std::string_view value, std::string_view text)
{
    const bool is_true = value == "TRUE";
    return is_word(text, is_true ? "TRUE" : "FALSE") || is_word(text, is_true ? "VERDADERO" : "FALSO")
               ? CellDiff::SameValue
               : CellDiff::Different;
}

// The number of a workbook against a text, that can be written with either decimal sign.
static CellDiff compare_number(std::string_view number, std::string_view text, Point point)
{
    bool equal = false, different = false;
    if (text.size() > kLongestNumber)
        return CellDiff::Different;
    for (const char sign : { '.', ',' }) {
        Decimal d;
        if (point == (sign == '.' ? Point::Comma : Point::Dot) || !parse_decimal(text, sign, &d))
            continue;
        Digits digits;
        digits.add({ d.whole, d.whole_size }, true);
        digits.add({ d.fraction, d.fraction_size }, false);
        char out[kMaxValue];
        (std::string_view(out, digits.write(d.negative, out)) == number ? equal : different) = true;
    }
    return !equal ? CellDiff::Different : different ? CellDiff::Depends : CellDiff::SameValue;
}

CellDiff compare_values(const Value& a, const Value& b, const Format& format_a, const Format& format_b)
{
    if (a.kind == Kind::Text && b.kind == Kind::Text)
        return compare_cells(a.text, b.text, format_a.point, format_b.point);
    const bool same = a.text == b.text;
    if (a.kind == b.kind)
        return same ? CellDiff::Same : CellDiff::Different;
    if (a.kind != Kind::Text && b.kind != Kind::Text)
        return CellDiff::Different;
    if (same && a.kind != Kind::Number && b.kind != Kind::Number) // a number can be read in two ways
        return CellDiff::Same;

    const Value& typed = a.kind == Kind::Text ? b : a;
    const std::string_view text = a.kind == Kind::Text ? a.text : b.text;
    const Format& format = a.kind == Kind::Text ? format_a : format_b;
    CellDiff found = CellDiff::Different;
    switch (typed.kind) {
    case Kind::Text:
        break;
    case Kind::Bool:
        found = compare_bool(typed.text, text);
        break;
    case Kind::Date:
        found = compare_date(typed.text, text, kAnyOrder);
        if (found == CellDiff::Depends) // the column decides, and if it mixes several there are none
            found = compare_date(typed.text, text, format.orders);
        break;
    case Kind::Number:
        found = compare_number(typed.text, text, Point::Unknown);
        if (found == CellDiff::Depends && format.point != Point::Unknown) // the same
            found = format.point == Point::Mixed ? CellDiff::Different
                                                 : compare_number(typed.text, text, format.point);
        if (same && found == CellDiff::Different && !is_number(text))
            found = CellDiff::Same; // more than 15 digits
        break;
    }
    return found == CellDiff::SameValue && same ? CellDiff::Same : found;
}

// The ways to read a value as a number, with each decimal sign. The one of the column only decides
// between two ways.
static void read_numbers(const Value& v, Point point, Decimal out[2], bool is[2])
{
    is[0] = parse_decimal(v.text, '.', &out[0]);
    is[1] = parse_decimal(v.text, v.kind == Kind::Number ? '.' : ',', &out[1]);
    if (!is[0] || !is[1] || v.kind == Kind::Number) // its sign says nothing about the other file
        return;
    is[0] = point != Point::Comma;
    is[1] = point != Point::Dot;
}

Percent percent_change(const Value& a, const Value& b, const Format& format_a, const Format& format_b,
                       double* out)
{
    const auto may_be_number = [](Kind kind) { return kind == Kind::Text || kind == Kind::Number; };
    if (!may_be_number(a.kind) || !may_be_number(b.kind))
        return Percent::None;
    Decimal x[2], y[2];
    bool is_x[2], is_y[2];
    read_numbers(a, format_a.point, x, is_x);
    read_numbers(b, format_b.point, y, is_y);
    // While the decimal signs are unknown, both files most likely use the same one.
    const bool same_sign = format_a.point != Point::Mixed && format_b.point != Point::Mixed &&
                           ((is_x[0] && is_y[0]) || (is_x[1] && is_y[1]));
    int found = 0;
    for (int i = 0; i < 2; i++) {
        for (int j = 0; j < 2; j++) {
            if (!is_x[i] || !is_y[j] || (same_sign && i != j))
                continue;
            const double before = to_double(x[i]), after = to_double(y[j]);
            if (before == 0)
                return Percent::None;
            const double change = (after - before) / (before < 0 ? -before : before) * 100;
            const double gap = found ? change - *out : 0;
            if (gap > 0.001 || gap < -0.001)
                return Percent::Depends;
            *out = change;
            found++;
        }
    }
    return found ? Percent::Known : Percent::None;
}

} // namespace ldd
