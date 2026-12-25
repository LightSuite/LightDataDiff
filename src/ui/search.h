#pragma once

#include "document.h"

namespace ldd {

// A text to look for, without minding capitals or accents.
class Needle {
public:
    bool set(std::string_view text); // false if there is nothing to look for
    bool in(std::string_view text, bool skip_quotes = false) const;
    bool has_quote() const { return quote_; }

private:
    u32 chars_[200];
    u32 size_ = 0;
    bool quote_ = false;
};

inline bool cell_has(const Needle& needle, RowState state, const ShownColumn& column, const Value& a, const Value& b)
{
    return needle.in(b.text) || ((state != RowState::Equal || column.new_column == kNone) && needle.in(a.text));
}

// Looks for a text in the rows and columns that a table shows. In its own thread: the document and the rows
// cannot change until it ends.
struct Search {
    const Document* document = nullptr;
    const Array<u32>* rows = nullptr; // positions, or null for all of them
    const Array<u32>* columns = nullptr;
    Needle needle;
    volatile LONG stopped = 0;

    Array<u32> found; // which ones of the rows
    bool ok = false;

    void run();
};

} // namespace ldd
