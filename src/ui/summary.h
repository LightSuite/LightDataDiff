#pragma once

#include "document.h"
#include "text.h"

namespace ldd {

// What has to be told about a comparison. The warnings go first: with one of them the program never says
// that the files are equal.
class Notes {
public:
    bool make(const Document& document);
    u32 size() const { return count_; }
    u32 warnings() const { return warnings_; }
    std::string_view operator[](u32 i) const
    {
        const u32 from = i ? ends_[i - 1] : 0;
        return { text_.data() + from, ends_[i] - from };
    }

private:
    void add(const Text& text);

    Array<char> text_;
    u32 ends_[40];
    u32 count_ = 0, warnings_ = 0;
    bool ok_ = false;
};

} // namespace ldd
