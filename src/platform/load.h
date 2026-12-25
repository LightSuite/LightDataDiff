#pragma once

#include "../core/xlsx.h"
#include "files.h"

namespace ldd {

enum class LoadError : u8 {
    None,
    CannotOpen,  // see Side::system_error
    OldWorkbook, // .xls
    Protected,   // a workbook with a password
    WebPage,     // or XML, with the extension of a workbook
    KeepsChanging,
    Reader,      // see Side::status
};

// One of the two files.
struct Side {
    const wchar_t* path = nullptr;
    CsvOptions options;
    std::string_view sheet; // empty: the first visible one
    Table table;
    SheetList sheets;       // only in workbooks
    bool is_workbook = false;
    LoadError error = LoadError::None;
    Status status = Status::Ok;
    DWORD system_error = 0;
    u64 size = 0; // bytes of the file
};

// How far the threads that read are, and a way to stop them from another one.
class Reading {
public:
    void stop(); // also in the middle of a slow read
    bool stopped() const { return stopped_ != 0; }
    u32 percent() const;

    // For the threads that read.
    void enter(int which);
    void leave(int which);
    volatile LONG64 done = 0, size = 0; // bytes

private:
    volatile LONG stopped_ = 0;
    SRWLOCK lock_ = SRWLOCK_INIT;
    HANDLE threads_[2] = {};
};

// Loads both at the same time. Each side says how it went.
void load_both(Side* old_side, Side* new_side, const Job& job, Reading* reading = nullptr);

} // namespace ldd
