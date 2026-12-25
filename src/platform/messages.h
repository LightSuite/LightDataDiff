#pragma once

#include "language.h"
#include "load.h"

namespace ldd {

// Builds a text; without memory it stays cut, which is fine for an error.
class Message {
public:
    Message() { ready_ = text_.init(1 << 20); }

    Message& operator<<(std::string_view s);
    Message& operator<<(const wchar_t* s);
    Message& operator<<(u64 v); // without separators
    void clear() { text_.clear(); }
    operator std::string_view() const { return { text_.data(), text_.size() }; }

private:
    void remove_controls(size_t from);

    Array<char> text_;
    bool ready_;
};

std::string_view no_memory_text();

// Why a file could not be loaded, to go after its name. Returns the code for the automatic mode.
std::string_view explain(const Side& side, Message* out);

} // namespace ldd
