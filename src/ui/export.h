#pragma once

#include "../core/xlsx_write.h"
#include "summary.h"

namespace ldd {

// Writes the differences of a document as a workbook, in its own thread. The document cannot change until
// it ends.
struct Export {
    const Document* document = nullptr;
    const Notes* notes = nullptr;
    Array<wchar_t> path;
    volatile LONG stopped = 0;

    Status status = Status::Ok;
    DWORD error = 0; // of Windows, with Status::WriteFailed
    ExportResult result;

    void run();
};

// The most rows that one of its sheets would need, with the titles.
u64 rows_needed(const Document& document);

} // namespace ldd
