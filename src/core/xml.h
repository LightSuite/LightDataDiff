#pragma once

#include "zip.h"

namespace ldd {

constexpr u32 kMaxXmlLevels = 64;

// Reads the XML of a part, one piece at a time. No DTD, no entities of its own, only UTF-8.
class XmlReader {
public:
    enum class Token : u8 {
        Open,  // name(), attribute()
        Close, // also after <a/>
        Text,  // a long one comes in several pieces: see content()
        End,
    };

    Status open(const Zip& zip, const Zip::Entry& entry, u64 max_size, const Job& job);

    // What the previous call gave is lost.
    Status next();

    Token token() const { return token_; }
    std::string_view name() const { return name_; } // without prefix
    u32 depth() const { return depth_; }            // of the element, from 1; of its parent for Text

    // Attributes of the element, in order. False after the last one.
    bool attribute(std::string_view* name, std::string_view* value);

    // Goes to the next element inside of the one at depth `parent`, skipping whatever is left of
    // the previous one. `found` is false when the parent closes.
    Status child(u32 parent, bool* found);

    // Adds the text of the element at `depth`, that has just been opened, up to its end.
    Status content(u32 depth, Array<char>* out);

    // Reads the rest without looking at it, only to check that it is not damaged.
    Status finish();

    u64 bad_text() const { return part_.bad_text() + bad_; } // characters that could not be read

private:
    Status need(size_t bytes);
    Status find(std::string_view what, bool* found);
    Status tag();

    PartReader part_;
    Token token_ = Token::End;
    std::string_view name_;
    std::string_view text_;
    const char* attributes_ = nullptr;
    const char* attributes_end_ = nullptr;
    u32 depth_ = 0;
    u32 open_[kMaxXmlLevels]; // a hash of the name of each element that has not been closed
    bool close_next_ = false; // the tag was <a/>
    bool closed_ = false;     // the last token was Close
    bool in_data_ = false;    // inside of <![CDATA[
    bool raw_ = false;        // text_ has no entities to resolve
    bool started_ = false;    // the main element has been seen
    u64 bad_ = 0;
};

// Adds a text with its entities resolved.
bool append_xml(std::string_view s, bool raw, Array<char>* out, u64* bad);

// Text of `s` with the _x000D_ that Excel uses for characters that XML does not allow. In place.
size_t resolve_escapes(char* s, size_t size, u64* bad);

} // namespace ldd
