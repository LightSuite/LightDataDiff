#pragma once

#include <string_view>

#include "text.h"

namespace ldd {

// Decompresses "deflate" data that is whole in memory, in pieces.
class Inflater {
public:
    // `in` needs kPad readable bytes after its end.
    void start(const char* in, size_t size);

    // Writes at `out`, that must follow what was written before: the last 32 KB have to be there.
    // `room` must be larger than kSlack, and that much may be left unused. False if it is damaged.
    // It can write nothing without being done: after many blocks it returns, so that it can be stopped.
    bool run(char* out, size_t room, size_t* written);
    bool done() const { return state_ == State::Done; }

    static constexpr size_t kWindow = 32768;
    static constexpr size_t kSlack = 258 + 32;
    static constexpr u32 kBlocksAtOnce = 4096;

private:
    enum class State : u8 { Header, Stored, Codes, Done };

    static constexpr u32 kLiteralBits = 11, kDistanceBits = 8;

    void refill();
    u32 take(u32 bits);
    bool stored_block();
    bool dynamic_codes();
    void fixed_codes();
    bool decode(u8** out, u8* limit);

    const u8* in_ = nullptr;
    const u8* end_ = nullptr;
    u64 bits_ = 0;
    u32 count_ = 0; // valid bits
    State state_ = State::Done;
    bool last_ = false;
    bool fixed_ = false; // the tables are the ones of the fixed codes
    size_t stored_ = 0; // bytes left
    u64 total_ = 0;     // written so far
    u32 literals_[(1 << kLiteralBits) + 288 * 8];
    u32 distances_[(1 << kDistanceBits) + 32 * 64];
};

// The check sum of the files in a ZIP. Its table is made on the go: it would be 8 KB of the program.
class Crc32 {
public:
    void init();
    u32 add(u32 crc, const void* data, size_t size) const;

private:
    u32 t_[8][256];
};

constexpr u32 kMaxZipEntries = 10000;

// The files inside a ZIP that is whole in memory.
class Zip {
public:
    struct Entry {
        std::string_view name;
        size_t from; // of its data
        size_t packed;
        u64 size;
        u32 crc;
        u16 method;
    };

    // `file` ends with kPad zeros, and has less than 4 GB. Damaged also means repeated or overlapped
    // entries.
    Status open(const Array<char>& file);

    const Entry* find(std::string_view name) const; // does not mind upper and lower case

    const char* data(const Entry& entry) const { return file_ + entry.from; }
    const Crc32& crc() const { return crc_; }

private:
    const char* file_ = nullptr;
    Array<Entry> entries_;
    Crc32 crc_;
};

// Bytes decompressed at once, and size from which a text is given in several pieces.
#ifdef LDD_CHECK_BOUNDS // the tests make them tiny, so that everything gets cut everywhere
inline size_t kPiece = size_t(256) << 10, kLongText = size_t(64) << 10;
#else
constexpr size_t kPiece = size_t(256) << 10, kLongText = size_t(64) << 10;
#endif

// Reads one of those files, in UTF-8. What has not been read is always [p, end), with zeros after it.
class PartReader {
public:
    Status open(const Zip& zip, const Zip::Entry& entry, u64 max_size, const Job& job);

    // Adds more text at the end, or sets `finished`. Everything else moves: p and end change.
    Status more();

    u64 bad_text() const { return check_.bad; } // characters that are not UTF-8

    const char* p = nullptr;
    const char* end = nullptr;
    bool finished = false;

    static constexpr size_t kLongest = 128 << 10; // that can be waiting to be read

private:
    Inflater inflater_;
    Array<char> buffer_;
    const Job* job_ = nullptr;
    const char* stored_ = nullptr; // when it is not compressed
    u64 left_ = 0;                 // bytes that it still has to give
    const Crc32* crc_table_ = nullptr;
    u32 crc_ = 0, wanted_crc_ = 0;
    Utf8Check check_;
};

} // namespace ldd
