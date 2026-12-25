#pragma once

// Writes workbooks for the tests, in as many ways as other programs do, without any code of src\core.

#include <random>
#include <string>
#include <vector>

#include "naive.h"

namespace books {

using Random = std::mt19937;

inline size_t pick(Random& r, size_t n) { return r() % n; }

// ---- ZIP ----

struct Part {
    std::string name, data;
};

std::string crc32_bytes(const std::string& data); // four bytes, little endian

// Any valid way of compressing it: all the kinds of blocks, codes of up to 15 bits...
std::string deflate(Random& r, const std::string& data);

// Slow and simple. False if it is damaged.
bool inflate(const std::string& in, std::string* out, size_t most);

struct ZipOptions {
    bool stored = false;     // without compressing
    bool zip64 = false;      // sizes and places in the extra field
    std::string comment;     // at the end
};
std::string zip(Random& r, const std::vector<Part>& parts, const ZipOptions& options = {});

// ---- Workbook ----

struct Sheet {
    std::string name = "Hoja1";
    std::string state;     // hidden, veryHidden
    std::vector<std::vector<naive::Cell>> cells;
    std::string xml;       // instead of the cells
    int no_value = -1;     // row with a formula without its value, after the last cell
};

struct Book {
    std::vector<Sheet> sheets;
    bool from_1904 = false;
    bool plain = false; // always the most common way
};

std::string escape(const std::string& s);
std::string column_name(size_t column);                       // from 0
std::string serial(const std::string& date, bool from_1904); // the days that a workbook stores
std::vector<Part> parts(Random& r, const Book& book);
std::string write(Random& r, const Book& book);

} // namespace books
