#include "search.h"

namespace ldd {

// The letters of most alphabets without capitals or accents. Zero: a mark over another letter.
static constexpr u32 kFolded = 0x2000;
static u16 g_folded[kFolded];

static void fold_letters()
{
    if (g_folded['a'])
        return;
    for (u32 c = 1; c < kFolded; c++) {
        wchar_t from = static_cast<wchar_t>(c), parts[8] = {}, small = 0;
        if (FoldStringW(MAP_COMPOSITE, &from, 1, parts, 8) < 1)
            parts[0] = from;
        if (LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, parts, 1, &small, 1, nullptr, nullptr, 0) != 1)
            small = parts[0];
        g_folded[c] = c >= 0x300 && c < 0x370 ? 0u : c == 0xA0 ? ' ' : small;
    }
}

static u32 next_letter(const char*& p, const char* end)
{
    const u8 c = static_cast<u8>(*p++);
    if (c < 0x80)
        return g_folded[c];
    if (c >= 0xF8) // between the cells of a sheet: not a letter
        return 0x110000;
    const u32 value = next_char(--p, end);
    return value < kFolded ? g_folded[value] : value;
}

bool Needle::set(std::string_view text)
{
    fold_letters();
    size_ = 0;
    quote_ = text.find('"') != std::string_view::npos;
    const char* p = text.data();
    const char* const end = p + text.size();
    while (p < end && size_ < sizeof(chars_) / sizeof(chars_[0])) {
        const u32 c = next_letter(p, end);
        if (c)
            chars_[size_++] = c;
    }
    return size_ != 0;
}

bool Needle::in(std::string_view text, bool skip_quotes) const
{
    const auto skipped = [&](u32 c) { return !c || (skip_quotes && c == '"'); };
    const char* p = text.data();
    const char* const end = p + text.size();
    while (p < end) {
        if (next_letter(p, end) != chars_[0])
            continue;
        u32 i = 1;
        for (const char* q = p; i < size_ && q < end;) {
            const u32 c = next_letter(q, end);
            if (skipped(c))
                continue;
            if (c != chars_[i])
                break;
            i++;
        }
        if (i == size_)
            return true;
    }
    return false;
}

void Search::run()
{
    const Document& d = *document;
    const u32 count = static_cast<u32>(rows ? rows->size() : d.rows.size());
    RowReader reader;
    ok = found.init(count) && reader.init(d);
    for (u32 i = 0; i < count && ok; i++) {
        if (!(i & 255) && stopped)
            break;
        const u32 row = d.rows[rows ? (*rows)[i] : i];
        const RowState state = d.state(row);
        // Most rows do not have it anywhere. The quotes of the file can be in the middle of a value.
        const bool is_old = (row & kOldRow) != 0;
        const bool both = state == RowState::Equal || state == RowState::Changed;
        if (!needle.has_quote() && !needle.in((is_old ? d.old_side : d.new_side).table.row(row & ~kOldRow), true) &&
            !(both && needle.in(d.old_side.table.row(d.comparison.old_row(row)), true)))
            continue;
        reader.read(row);
        for (const u32 c : *columns) {
            Value a, b;
            ok = ok && reader.values(d.shown[c], &a, &b);
            if (ok && cell_has(needle, state, d.shown[c], a, b)) {
                ok = found.push(i);
                break;
            }
        }
    }
}

} // namespace ldd
