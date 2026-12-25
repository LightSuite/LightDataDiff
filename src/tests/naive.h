#pragma once

// Slow and simple comparison, written from SPEC.md without any code of src\core.
// It works on UTF-8 text, and exists only to check the real one.

#include <map>
#include <set>
#include <string>
#include <vector>

namespace naive {

// In a workbook, `kind` is t (text), n (number, as it is stored), d (date, 2026-12-24 10:30:00) or
// b (TRUE or FALSE). In a CSV, always t.
struct Cell {
    std::string text;
    char kind = 't';
};

struct Input {
    std::string text; // UTF-8 without mark
    char delimiter = ';';
    int header = 1;
    bool is_sheet = false;
    std::vector<std::vector<Cell>> sheet; // instead of the text
    bool incomplete = false;              // it has something that cannot be compared
};

struct Options {
    std::vector<int> key; // positions of the key among the columns in common, in the new order
    bool ignore_zeros = false;
    bool ignore_spaces = false;
    char decimal = 0; // answer for every ambiguous column
    char date = 0;    // the same, for the dates: d, m or y goes first
};

struct Output {
    bool no_common = false;
    std::vector<std::string> common;  // names, in the new order
    std::set<std::string> facts;      // one line per thing that happened
    std::string outcome;              // equal, different or incomplete
    std::set<std::string> ask;        // columns that need the decimal sign
    std::set<std::string> ask_date;   // or the order of their dates
};

std::vector<std::vector<std::string>> parse(const std::string& text, char delimiter);

// A number of a workbook without exponent. With 15 digits at most, or all of them if it has more than
// 15 before the point.
std::string plain_number(const std::string& stored);

Output compare(const Input& old_file, const Input& new_file, const Options& options);

} // namespace naive
