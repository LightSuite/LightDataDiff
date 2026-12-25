#pragma once

#include "text.h"

namespace ldd {

// In a workbook each cell says what it is. In a CSV everything is Text, also numbers and dates.
enum class Kind : u8 {
    Text,
    Number, // 1234.5, always with that sign and at most 15 digits, as Excel shows it
    Date,   // 2026-12-24, 2026-12-24 10:30:00 or 10:30:00
    Bool,   // TRUE or FALSE
};

struct Value {
    std::string_view text;
    Kind kind = Kind::Text;
};

// The orders in which a column can write its dates, as bits.
constexpr u8 kDayFirst = 1, kMonthFirst = 2, kYearFirst = 4, kAnyOrder = 7;

// What is known about how a column of a CSV writes its values.
struct Format {
    Point point = Point::Unknown;
    u8 orders = kAnyOrder;
};

constexpr size_t kMaxValue = 400; // bytes that these functions write at most

// From the number that a workbook stores, like 1.5E-3. Zero if it is not one.
size_t number_text(std::string_view stored, char* out);

enum class DateStyle : u8 { None, Date, Time, Elapsed };

// How a format of Excel, like dd/mm/yyyy, shows a number.
DateStyle date_style(std::string_view format);
DateStyle date_style(u32 built_in);

// From the days that a workbook stores. Zero if it is not a date that Excel can show.
size_t date_text(std::string_view stored, DateStyle style, bool from_1904, char* out);

// A date written as text, in one of the orders. Gives the same text as date_text, zero if it is not one.
size_t read_date(std::string_view s, u8 order, char* out);

// The orders in which a text is a date. Zero if it is not one, or if it is the same in all of them.
u8 date_orders(std::string_view s);

enum class Percent : u8 {
    None,    // not numbers, or a is zero
    Known,
    Depends, // on the decimal sign, still unknown
};

CellDiff compare_values(const Value& a, const Value& b, const Format& format_a, const Format& format_b);

// Change from a to b.
Percent percent_change(const Value& a, const Value& b, const Format& format_a, const Format& format_b,
                       double* out);

} // namespace ldd
