#pragma once

#include "table.h"

namespace ldd {

// A column that is in both files.
struct Pair {
    u32 old_column, new_column;
    bool is_key;
    Format old_format, new_format; // in each file, found only if it matters
};

struct Columns {
    Array<Pair> pairs;    // in the order of the new file
    Array<u32> removed;   // columns only in the old file
    Array<u32> added;     // columns only in the new file
    u32 ignored = 0;      // without a name or any data
    u32 repeated = 0;     // names that appear more than once in a file
    bool reordered = false;
};

Status match_columns(const Table& old_table, const Table& new_table, const Job& job, Columns* out);

struct KeyOptions {
    bool ignore_zeros = false;  // 00123 is 123
    bool ignore_spaces = false; // at the ends
};

struct CompareOptions {
    KeyOptions key;
    // For each pair, what to use if its values do not say it. May be null.
    const Format* given = nullptr;
};

// A column that can be read in two ways, with different results.
struct Question {
    u32 pair;
    bool about_dates; // the order of day and month; if not, the decimal sign
};

// What happened to a row of the new file.
enum class NewRow : u8 { Equal, Changed, Added, Duplicate, NoKey, Blank };

// What happened to a row of the old file, as bits.
constexpr u8 kOldMatched = 1;
constexpr u8 kOldDuplicate = 2;    // its key is repeated in the old file
constexpr u8 kOldNewDuplicate = 4; // its key is repeated in the new file
constexpr u8 kOldNoKey = 8;
constexpr u8 kOldBlank = 16;

enum class OldRow : u8 { Matched, Removed, Duplicate, NoKey, Blank };

struct Comparison {
    Array<u32> links;    // for each row of the new file: its state and its old row
    Array<u8> old_flags; // for each row of the old file

    u32 equal = 0, changed = 0, added = 0, removed = 0;
    u32 old_duplicates = 0, new_duplicates = 0;
    u32 old_without_key = 0, new_without_key = 0;
    u32 old_rows = 0, new_rows = 0; // with data
    u32 old_blank = 0, new_blank = 0;
    u64 format_only = 0; // cells with another text for the same number
    bool above = false;  // there are rows with data above a header
    bool above_differs = false;

    // Set when almost no key matches.
    bool few_matches = false;
    u32 match_without_zeros = 0;
    u32 match_without_spaces = 0;

    Array<Question> ask; // with Status::NeedsAnswer

    NewRow state(u32 new_row) const { return static_cast<NewRow>(links[new_row] >> 29); }
    u32 old_row(u32 new_row) const { return links[new_row] & (1u << 29) - 1; }
    OldRow old_state(u32 old_row) const;
};

// The key is the pairs with is_key, at least one.
Status compare(const Table& old_table, const Table& new_table, Columns* columns,
               const CompareOptions& options, const Job& job, Comparison* out);

enum class Outcome : u8 {
    Equal, // everything was compared
    Different,
    Incomplete, // no differences, but something could not be compared
};

Outcome outcome(const Table& old_table, const Table& new_table, const Columns& columns,
                const Comparison& comparison);
bool is_complete(const Table& old_table, const Table& new_table, const Comparison& comparison);

// Rows with the same key, first by the group that appears first.
struct DuplicateGroup {
    u32 first; // in DuplicateList::rows
    u32 old_count, new_count; // the old ones go first
};

struct DuplicateList {
    Array<u32> rows;
    Array<DuplicateGroup> groups;
};

Status list_duplicates(const Table& old_table, const Table& new_table, const Columns& columns,
                       const KeyOptions& options, const Comparison& comparison, const Job& job,
                       DuplicateList* out);

// Pair that would make the best key, or kNone without pairs. `bad` is how many of the first rows have it
// empty or repeated: only with zero it is a good one.
Status propose_key(const Table& old_table, const Table& new_table, const Columns& columns,
                   u32* pair, u32* bad);

} // namespace ldd
