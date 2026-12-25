#include "table.h"

#include <emmintrin.h>
#include <intrin.h>

namespace ldd {

// First `c` in [p, end), or end. May read up to 15 bytes after the end: see kPad.
static const char* find(const char* p, const char* end, char c)
{
    const __m128i wanted = _mm_set1_epi8(c);
    for (; p < end; p += 16) {
        const int hits = _mm_movemask_epi8(
            _mm_cmpeq_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p)), wanted));
        if (hits) {
            unsigned long at;
            _BitScanForward(&at, static_cast<unsigned long>(hits));
            return p + at < end ? p + at : end;
        }
    }
    return end;
}

static u32 split_sheet_row(std::string_view line, Cell* out, u32 max)
{
    const char* p = line.data();
    const char* const end = p + line.size();
    for (u32 n = 0; n < max;) {
        Cell& cell = out[n++];
        const char* const stop = find(p, end, kSheetDelimiter);
        const u8 kind = p < stop ? static_cast<u8>(*p) : 0;
        const bool marked = kind > static_cast<u8>(kSheetKind);
        cell.text = p + marked;
        cell.size = static_cast<u32>(stop - p - marked);
        cell.quoted = false;
        cell.kind = marked ? static_cast<Kind>(kind - static_cast<u8>(kSheetKind)) : Kind::Text;
        if (stop == end)
            return n;
        p = stop + 1;
    }
    return max;
}

u32 split_row(const Table& table, u32 row, Cell* out, u32 max)
{
    const std::string_view line = table.row(row);
    if (table.is_sheet)
        return split_sheet_row(line, out, max);
    const char* p = line.data();
    const char* const end = p + line.size();
    const char delimiter = table.delimiter;
    for (u32 n = 0; n < max;) {
        Cell& cell = out[n++];
        const char* stop;
        if (p < end && *p == '"') {
            // Up to the quote that closes: a pair of quotes is one quote of the text.
            bool pairs = false;
            const char* close = find(p + 1, end, '"');
            while (close + 1 < end && close[1] == '"') {
                pairs = true;
                close = find(close + 2, end, '"');
            }
            stop = close < end ? find(close + 1, end, delimiter) : end;
            if (!pairs && (close == end || close + 1 == stop)) {
                cell.text = p + 1;
                cell.size = static_cast<u32>(close - p - 1);
                cell.quoted = false;
            } else {
                cell.text = p;
                cell.size = static_cast<u32>(stop - p);
                cell.quoted = true;
            }
        } else {
            stop = find(p, end, delimiter);
            cell.text = p;
            cell.size = static_cast<u32>(stop - p);
            cell.quoted = false;
        }
        if (stop == end)
            return n;
        p = stop + 1;
    }
    return max;
}

void read_row(const Table& table, u32 row, Array<Cell>* cells)
{
    const u32 size = static_cast<u32>(cells->size());
    for (u32 i = split_row(table, row, cells->data(), size); i < size; i++)
        (*cells)[i] = {};
}

bool cell_text(const Cell& cell, Array<char>* scratch, std::string_view* out)
{
    if (!cell.quoted) {
        *out = { cell.text, cell.size };
        return true;
    }
    if (!scratch->resize(cell.size))
        return false;
    char* to = scratch->data();
    const char* p = cell.text + 1;
    const char* const end = cell.text + cell.size;
    for (;;) {
        const char* const quote = find(p, end, '"');
        memcpy(to, p, static_cast<size_t>(quote - p));
        to += quote - p;
        if (quote == end)
            break;
        p = quote + 1;
        if (p == end || *p != '"') { // closed: whatever follows is plain text
            memcpy(to, p, static_cast<size_t>(end - p));
            to += end - p;
            break;
        }
        *to++ = *p++;
    }
    *out = { scratch->data(), static_cast<size_t>(to - scratch->data()) };
    return true;
}

static u32 filled_cells(const Table& table, u32 row, Cell* cells, u32 max)
{
    const u32 n = split_row(table, row, cells, max);
    u32 filled = 0;
    for (u32 i = 0; i < n; i++)
        filled += cells[i].size != 0;
    return filled;
}

bool blank_row(const Table& table, u32 row, Cell* cells)
{
    const u32 max = static_cast<u32>(table.columns.size());
    return table.row(row).empty() || filled_cells(table, row, cells, max) == 0;
}

// Reports often have titles above the header: it is the first row with most of its cells filled.
static u32 find_header(const Table& table, Cell* cells)
{
    const u32 sample = table.rows < 50 ? table.rows : 50;
    u32 most = 0;
    for (u32 i = 0; i < sample; i++) {
        const u32 filled = filled_cells(table, i, cells, kMaxColumns);
        if (filled > most)
            most = filled;
    }
    const u32 enough = most <= 2 ? most : (most * 3 + 4) / 5;
    for (u32 i = 0; i < sample; i++) {
        if (most && filled_cells(table, i, cells, kMaxColumns) >= enough)
            return i;
    }
    return 0;
}

static bool add_name(Table* table, u32 position, std::string_view name)
{
    char made[24] = "Columna ";
    const bool unnamed = name.empty();
    if (unnamed) {
        char digits[10];
        size_t n = 0, at = 8;
        for (u32 v = position + 1; v; v /= 10)
            digits[n++] = static_cast<char>('0' + v % 10);
        while (n)
            made[at++] = digits[--n];
        name = { made, at };
    }
    const Column column = { static_cast<u32>(table->names.size()), static_cast<u32>(name.size()),
                            unnamed };
    return table->names.append(name.data(), name.size()) && table->columns.push(column);
}

Status name_columns(Table* table, int header, u32 widest)
{
    Array<Cell> cells;
    Array<char> scratch;
    if (!cells.init(kMaxColumns) || !cells.resize(kMaxColumns) ||
        !scratch.init(table->text.size() + 1))
        return Status::NoMemory;

    if (header < 0)
        table->header = find_header(*table, cells.data());
    else if (header > 0)
        table->header = static_cast<u32>(header) - 1;
    else
        table->header = kNone;
    if (table->header != kNone && table->header >= table->rows)
        return Status::NoHeaderRow;
    table->first = table->header == kNone ? 0 : table->header + 1;

    const size_t names_room =
        (table->header == kNone ? 0 : table->row(table->header).size()) + size_t(widest) * 24;
    if (names_room > 0xFFFFFFFF)
        return Status::FileTooBig;
    if (!table->columns.init(widest) || !table->names.init(names_room))
        return Status::NoMemory;
    const u32 named =
        table->header == kNone ? 0 : split_row(*table, table->header, cells.data(), kMaxColumns);
    table->header_cells = named;
    for (u32 i = 0; i < widest; i++) {
        std::string_view name;
        if (i < named) {
            if (!cell_text(cells[i], &scratch, &name))
                return Status::NoMemory;
            name = trim(name);
        }
        if (!add_name(table, i, name))
            return Status::NoMemory;
    }
    return Status::Ok;
}

} // namespace ldd
