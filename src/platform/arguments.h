#pragma once

#include "messages.h"

namespace ldd {

// What the command line says. The window and the automatic mode have the same options.
struct Arguments {
    const wchar_t* files[2] = {};
    int file_count = 0;
    const wchar_t* json = nullptr;
    int header[2] = { -1, -1 };
    const wchar_t* sheet[2] = {};
    Array<const wchar_t*> keys;
    Array<const wchar_t*> decimals; // column=. or column=,
    Array<const wchar_t*> dates;    // column=dmy, mdy or ymd
    KeyOptions key;
};

// Everything but --json. If it is wrong, `problem` says why; without memory it is empty.
bool parse_arguments(int count, wchar_t** values, Arguments* out, Message* problem);
std::string_view usage_text();

// What --decimal and --date say of each pair of columns.
bool read_formats(const Arguments& arguments, const Table& new_table, const Columns& columns, Array<Format>* out,
                  Message* problem);

// First common column with that name, starting at `from`, or kNone.
u32 find_pair(const Table& new_table, const Columns& columns, std::string_view name, u32 from);

// The columns of each file, and where their names come from: a wrong header row or separator is seen there.
void list_names(Message* message, std::string_view which, const Table& table);

} // namespace ldd
