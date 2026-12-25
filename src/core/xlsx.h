#pragma once

#include "csv.h"
#include "xml.h"

namespace ldd {

struct XlsxOptions {
    std::string_view sheet; // empty: the first visible one
    int header = -1;        // row from 1, 0 for no header, -1 to detect
};

// The sheets of a workbook that have cells.
struct SheetList {
    struct Sheet {
        u32 name, name_size;
        bool hidden;
    };

    Array<Sheet> sheets;
    Array<char> names;

    std::string_view name(size_t i) const { return { names.data() + sheets[i].name, sheets[i].name_size }; }
};

constexpr u64 kMaxXlsxSize = u64(512) << 20;  // the file, compressed
constexpr u64 kMaxPartSize = u64(1) << 30;    // shared strings or any other part
constexpr u64 kMaxSheetSize = u64(4) << 30;   // one sheet
constexpr u64 kFreeText = u64(1) << 30;       // of the cells of a sheet, once separated
constexpr u32 kMostGrowth = 16;               // or this many times its XML, up to 4 GB
constexpr u32 kMaxSheetRows = 1048576;

// `list` is also valid when the sheet is not found.
Status load_xlsx(const Source& source, const XlsxOptions& options, const Job& job, Table* out,
                 SheetList* list);

} // namespace ldd
