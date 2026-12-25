#pragma once

#include "json.h"

namespace ldd {

constexpr u32 kMostCellText = 32767; // characters of a cell in Excel, as UTF-16

// The titles of the workbook, in the language of the program.
struct ExportText {
    std::string_view summary, changes, added, removed; // the sheets
    std::string_view old_row, new_row, column, old_value, new_value, percent, row;
};

// A line of the first sheet. Without a value it is a title.
struct ExportLine {
    std::string_view label, text;
    u64 number = 0;
    bool is_number = false;
};

struct ExportResult {
    u32 cut_cells = 0; // longer than what Excel admits
    u64 left_out = 0;  // rows that do not fit in their sheet
};

// Writes a workbook with four sheets: a summary, the changes with a row for each cell, the added rows and
// the removed ones. Status::FileTooBig: it would have more than 4 GB.
Status write_xlsx(const Report& report, const ExportText& text, const ExportLine* lines, u32 line_count,
                  const Job& job, const Sink& sink, ExportResult* result);

} // namespace ldd
