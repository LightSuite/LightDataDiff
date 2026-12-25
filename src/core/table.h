#pragma once

#include "value.h"

namespace ldd {

constexpr u32 kNone = 0xFFFFFFFF;
constexpr u32 kMaxRows = (1u << 29) - 2; // Comparison keeps a state in the other three bits
constexpr u32 kMaxColumns = 16384;

// A cell points to the text of its file. Nothing is copied until it is shown.
struct Cell {
    const char* text = nullptr;
    u32 size = 0;
    bool quoted = false; // still has quotes to resolve, see cell_text
    Kind kind = Kind::Text;
};

struct Column {
    u32 name; // in Table::names
    u32 name_size;
    bool unnamed; // the name is its position: "Columna 3"
};

// The cells of a workbook never have quotes. They are divided by a byte that UTF-8 does not use, and
// another one before the text says its Kind.
constexpr char kSheetDelimiter = '\xFF';
constexpr char kSheetKind = '\xF8'; // plus the Kind

// Where there is something to tell about a sheet.
struct SheetCells {
    u32 count = 0;
    u32 row = 0, column = 0; // of the first one
};

// A whole file or sheet in memory, in UTF-8.
struct Table {
    Array<char> text; // with kPad zeros after the end
    Array<u32> starts; // where each row starts, and the end of the text
    Array<Column> columns;
    Array<char> names;

    u32 rows = 0;       // with the header and whatever is above it
    u32 header = kNone; // row
    u32 header_cells = 0;
    u32 first = 0;      // first row with data
    char delimiter = ',';
    Encoding encoding = Encoding::Utf8;

    // What the reader found.
    u64 bad_text = 0;       // characters that could not be read
    u32 open_quote = kNone; // row where a quote opens and never closes
    u32 short_rows = 0;     // with fewer cells than the header
    u32 long_rows = 0;

    // Only in workbooks.
    bool is_sheet = false;
    Array<char> sheet;            // its name
    SheetCells without_value;     // formulas
    SheetCells maybe_old;         // formulas, in a workbook that was not calculated before saving it
    SheetCells kept_apart;        // cells with an image, or with an error that is not the one they say
    u32 hidden_rows = 0;
    u32 hidden_columns = 0;
    u32 other_sheets = 0;         // with cells, not compared

    std::string_view row(u32 i) const
    {
        const char* const from = text.data() + starts[i];
        const char* to = text.data() + starts[i + 1];
        if (i != open_quote && !is_sheet) {
            if (to > from && to[-1] == '\n')
                to--;
            if (to > from && to[-1] == '\r')
                to--;
        }
        return { from, static_cast<size_t>(to - from) };
    }

    std::string_view name(u32 column) const
    {
        return { names.data() + columns[column].name, columns[column].name_size };
    }
};

// Cells of a row, at most `max`. Returns how many.
u32 split_row(const Table& table, u32 row, Cell* out, u32 max);

// All the cells of a row: the ones that are missing are empty. `cells` has the size of table.columns.
void read_row(const Table& table, u32 row, Array<Cell>* cells);

// Text of a cell with its quotes resolved. It may live in `scratch` until the next call.
bool cell_text(const Cell& cell, Array<char>* scratch, std::string_view* out);

inline bool cell_value(const Cell& cell, Array<char>* scratch, Value* out)
{
    out->kind = cell.kind;
    return cell_text(cell, scratch, &out->text);
}

// `cells` needs room for table.columns.size().
bool blank_row(const Table& table, u32 row, Cell* cells);

// Finds the header and names the columns. `header`: row from 1, 0 for no header, -1 to detect.
// `widest`: most cells in any row.
Status name_columns(Table* table, int header, u32 widest);

} // namespace ldd
