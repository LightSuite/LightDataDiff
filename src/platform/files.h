#pragma once

#include <windows.h>

#include "../core/csv.h"
#include "../core/json.h"

namespace ldd {

// Full path, ready for names longer than MAX_PATH.
bool full_path(const wchar_t* path, Array<wchar_t>* out);

bool to_utf8(const wchar_t* text, Array<char>* out); // appends, without the final zero

// Whether both names are the same file, also through links or another spelling.
bool same_file(const wchar_t* a, const wchar_t* b);

// A file to compare. It never blocks other programs: Excel can have it open.
class InputFile {
public:
    InputFile() = default;
    InputFile(const InputFile&) = delete;
    InputFile& operator=(const InputFile&) = delete;
    ~InputFile() { close(); }

    bool open(const wchar_t* path); // GetLastError() says why it failed
    void close();
    Source source();
    // Bytes at some place, and goes back to the start. Returns how many there were.
    size_t peek(u64 from, char* out, size_t size);
    bool changed() const; // since it was opened

    volatile LONG64* counter = nullptr; // of bytes read, for whoever is waiting

private:
    static long long read(void* context, void* to, size_t size);

    HANDLE file_ = INVALID_HANDLE_VALUE;
    u64 size_ = 0;
    u64 left_ = 0;
    FILETIME time_ = {};
};

// Writes next to the final file, and replaces it only when everything went well.
class OutputFile {
public:
    OutputFile() = default;
    OutputFile(const OutputFile&) = delete;
    OutputFile& operator=(const OutputFile&) = delete;
    ~OutputFile() { discard(); }

    bool create(const wchar_t* path);
    Sink sink();
    bool commit();
    void discard();

private:
    static bool write(void* context, const char* data, size_t size);

    HANDLE file_ = INVALID_HANDLE_VALUE;
    Array<wchar_t> path_, temporary_;
};

} // namespace ldd
