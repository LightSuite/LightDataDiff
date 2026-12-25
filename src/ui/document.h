#pragma once

#include "../platform/arguments.h"

namespace ldd {

// After the name of a column that is kept, and before its place in Columns::pairs: names can be repeated.
constexpr char kNameEnd = '\xFF'; // UTF-8 never has it
bool end_name(Array<char>* names, u32 pair = kNone);

// What to compare, and how.
struct Choice {
    Array<wchar_t> files[2]; // with their final zero
    int headers[2] = { -1, -1 }; // row from 1, 0 for no header, -1 to detect
    Array<char> sheets[2];   // empty: the first visible one
    Array<char> keys;        // names of columns, each one with end_name(). Empty: the one that is proposed
    Array<char> answers;     // the same, and after each one its Point and its orders: what was answered
    KeyOptions key;

    bool copy(const Choice& other);
};

enum class RowState : u8 { Equal, Changed, Added, Removed, Skipped }; // Skipped: could not be compared

enum class Filter : u8 { Changes, Changed, Added, Removed, All, Skipped };

constexpr u32 kOldRow = 1u << 31; // in Document::rows: the row is of the old file

// A column of the table: the ones of the new file, and then the ones that were removed.
struct ShownColumn {
    u32 old_column, new_column; // kNone if that file does not have it
    u32 pair;                   // in Columns::pairs, or kNone
    bool is_key;
    u32 changed;                // cells
    bool is_main;               // the key, the next one, and those with changes
};

// Two files, their comparison and what the table needs to show it.
class Document {
public:
    Choice choice;
    Side old_side, new_side;
    Array<wchar_t> old_path, new_path;
    Columns columns;
    Comparison comparison;
    Array<Format> given;     // what was answered for each pair
    Array<u32> examples;     // for each question, a row of the new file that needs it
    bool same_file = false;
    bool key_not_found = false; // one of the keys asked for: another one was proposed
    bool no_good_key = false;   // the one that was proposed is only the least bad

    // In the order of the new file, with the removed rows where they were. Without blank lines.
    Array<u32> rows;
    Array<u32> changes; // positions in `rows` that are not equal, without the skipped ones
    Array<ShownColumn> shown;
    u32 key_columns = 0; // at the start of `shown`
    u32 main_columns = 0;
    u64 changed_cells = 0;

    // Reads the files of `choice` and compares them. Without a key it proposes one.
    Status load(const Arguments* arguments, const Job& job, Reading* reading, Message* problem);
    // With the pairs that are the key now, choice.key and the formats given.
    Status compare_again(const Job& job);

    RowState state(u32 row) const
    {
        if (row & kOldRow)
            return comparison.old_state(row & ~kOldRow) == OldRow::Removed ? RowState::Removed : RowState::Skipped;
        switch (comparison.state(row)) {
        case NewRow::Equal: return RowState::Equal;
        case NewRow::Changed: return RowState::Changed;
        case NewRow::Added: return RowState::Added;
        default: return RowState::Skipped;
        }
    }

    u32 skipped() const
    {
        return comparison.old_duplicates + comparison.new_duplicates + comparison.old_without_key +
               comparison.new_without_key;
    }

    std::string_view name(const ShownColumn& column) const
    {
        return column.new_column == kNone ? old_side.table.name(column.old_column) : new_side.table.name(column.new_column);
    }

    bool keep_keys(); // in choice.keys, the names of the ones used now
    bool keep_answers(Array<char>* out) const;

private:
    Status choose_key();
    void use_answers();
    u32 take_name(const Array<char>& names, size_t* from, u32 next) const;
    Status find_examples(const Job& job);
    Status list_rows();
    Status list_columns();
    Status count_changes(const Job& job);
};

// Where in Document::rows are the ones of a filter. Not used with Filter::All.
bool filter_rows(const Document& document, Filter filter, Array<u32>* out);

// Reads the cells of an item of Document::rows, from the files where it is.
class RowReader {
public:
    bool init(const Document& document);
    void read(u32 row);
    // The two values of a column. Their text lives until the next call.
    bool values(const ShownColumn& column, Value* old_value, Value* new_value);
    // Whether the value changed, in a row that is in both files.
    bool differs(const ShownColumn& column, const Value& old_value, const Value& new_value) const;

private:
    const Document* document_ = nullptr;
    Array<Cell> old_cells_, new_cells_;
    Array<char> old_scratch_, new_scratch_;
};

} // namespace ldd
