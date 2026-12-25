#pragma once

#include "table.h"

namespace ldd {

// Where the bytes come from. `read` returns how many it gave, 0 at the end, -1 if it failed.
struct Source {
    long long (*read)(void* context, void* to, size_t size) = nullptr;
    void* context = nullptr;
    u64 size = 0;
};

struct CsvOptions {
    Encoding encoding = Encoding::Auto;
    char delimiter = 0; // 0: detect ; , or tab
    int header = -1;    // row from 1, 0 for no header, -1 to detect
};

constexpr u64 kMaxCsvSize = 0xFFFFFFFFull - 2 * kPad; // a row start has four bytes

Status load_csv(const Source& source, const CsvOptions& options, const Job& job, Table* out);

} // namespace ldd
