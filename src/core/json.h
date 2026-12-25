#pragma once

#include "compare.h"

namespace ldd {

// Where the text goes, in pieces. False stops the writing.
struct Sink {
    bool (*write)(void* context, const char* data, size_t size) = nullptr;
    void* context = nullptr;
};

struct Report {
    std::string_view old_path, new_path;
    const Table* old_table;
    const Table* new_table;
    const Columns* columns;
    const KeyOptions* key;
    const Comparison* comparison;
    bool same_file = false; // both paths are the same file
};

Status write_json(const Report& report, const Job& job, const Sink& sink);
Status write_json_error(std::string_view code, std::string_view message, const Sink& sink);

} // namespace ldd
