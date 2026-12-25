// "tests.exe fuzz <seconds> [seed]" keeps looking for differences with the naive comparison and for
// crashes. "tests.exe seed <n>" repeats one round.

#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include "../core/compare.h"
#include "../core/csv.h"
#include "../core/json.h"
#include "../core/xlsx.h"
#include "../core/xlsx_write.h"
#include "naive.h"
#include "workbook.h"

using books::pick;
using books::Random;

using namespace ldd;

// ---- Memory that can fail ----

static long long g_fail_after = -1; // calls until one fails; -1 never
static bool g_failed = false;
static int g_live = 0;

static bool should_fail()
{
    if (g_fail_after < 0 || g_fail_after-- > 0)
        return false;
    g_failed = true;
    return true;
}

namespace ldd {

void* mem_reserve(size_t bytes)
{
    if (should_fail())
        return nullptr;
    void* const p = VirtualAlloc(nullptr, bytes, MEM_RESERVE, PAGE_READWRITE);
    g_live += p != nullptr;
    return p;
}

bool mem_commit(void* at, size_t bytes)
{
    return !should_fail() && VirtualAlloc(at, bytes, MEM_COMMIT, PAGE_READWRITE) != nullptr;
}

void mem_release(void* at)
{
    g_live--;
    VirtualFree(at, 0, MEM_RELEASE);
}

} // namespace ldd

// ---- Helpers ----

static int g_errors = 0, g_checks = 0;

static void check(bool ok, const char* what, int line)
{
    g_checks++;
    if (!ok) {
        g_errors++;
        printf("FAIL line %d: %s\n", line, what);
    }
}
#define CHECK(x) check((x), #x, __LINE__)

static void check_equal(const std::string& got, const std::string& wanted, int line)
{
    g_checks++;
    if (got != wanted) {
        g_errors++;
        printf("FAIL line %d\n  got:    %s\n  wanted: %s\n", line, got.c_str(), wanted.c_str());
    }
}
#define CHECK_TEXT(got, wanted) check_equal((got), (wanted), __LINE__)

struct Bytes {
    const std::string* data;
    size_t at = 0;
    size_t most = SIZE_MAX; // per read
    bool fail_at_end = false;

    static long long read(void* context, void* to, size_t size)
    {
        Bytes& b = *static_cast<Bytes*>(context);
        size_t n = b.data->size() - b.at;
        if (!n && b.fail_at_end)
            return -1;
        n = n < size ? n : size;
        n = n < b.most ? n : b.most;
        memcpy(to, b.data->data() + b.at, n);
        b.at += n;
        return static_cast<long long>(n);
    }
};

static Status load(const std::string& bytes, const CsvOptions& options, Table* table,
                   const Job& job = {}, size_t most = SIZE_MAX, const std::string& sheet = "")
{
    Bytes b = { &bytes, 0, most };
    Source source;
    source.read = Bytes::read;
    source.context = &b;
    source.size = bytes.size();
    SheetList sheets;
    return bytes.substr(0, 2) == "PK" ? load_xlsx(source, { sheet, options.header }, job, table, &sheets)
                                      : load_csv(source, options, job, table);
}

struct Test {
    std::string old_text, new_text;
    CsvOptions old_options, new_options;
    std::vector<int> key = { 0 }; // among the pairs
    KeyOptions key_options;
    char decimal = 0;
    char date = 0;
    std::vector<Format> given;
    Job job;
    size_t most = SIZE_MAX;

    Table a, b;
    Columns columns;
    Comparison result;
    Status status = Status::Ok;

    Status run()
    {
        status = load(old_text, old_options, &a, job, most);
        if (status == Status::Ok)
            status = load(new_text, new_options, &b, job, most);
        if (status == Status::Ok)
            status = match_columns(a, b, job, &columns);
        if (status != Status::Ok)
            return status;
        for (const int k : key)
            columns.pairs[static_cast<size_t>(k) % columns.pairs.size()].is_key = true;
        CompareOptions options;
        options.key = key_options;
        Format format;
        format.point = decimal == '.' ? Point::Dot : decimal == ',' ? Point::Comma : Point::Unknown;
        format.orders = date == 'd' ? kDayFirst : date == 'm' ? kMonthFirst : date == 'y' ? kYearFirst : kAnyOrder;
        given.assign(columns.pairs.size(), format);
        options.given = given.data();
        return status = compare(a, b, &columns, options, job, &result);
    }

    std::string text(const Table& t, u32 row, u32 column) const
    {
        std::vector<Cell> cells(t.columns.size());
        Array<char> scratch;
        std::string_view s;
        const u32 n = split_row(t, row, cells.data(), static_cast<u32>(cells.size()));
        if (column >= n || !scratch.init(t.text.size() + 1) || !cell_text(cells[column], &scratch, &s))
            return "";
        return std::string(s);
    }

    CellDiff verdict(u32 old_row, u32 new_row, const Pair& pair) const
    {
        const auto read = [](const Table& t, u32 row, u32 column, Array<char>* scratch) {
            std::vector<Cell> cells(t.columns.size());
            Value v;
            const u32 n = split_row(t, row, cells.data(), static_cast<u32>(cells.size()));
            if (column < n && scratch->init(t.text.size() + 1))
                cell_value(cells[column], scratch, &v);
            return v;
        };
        Array<char> x, y;
        return compare_values(read(a, old_row, pair.old_column, &x), read(b, new_row, pair.new_column, &y),
                              pair.old_format, pair.new_format);
    }

    // The same lines as the naive comparison.
    std::set<std::string> facts() const
    {
        std::set<std::string> out;
        const auto n = [](u32 v) { return std::to_string(v + 1); };
        for (const u32 c : columns.added)
            out.insert("column added " + n(c));
        for (const u32 c : columns.removed)
            out.insert("column removed " + n(c));
        for (u32 row = b.first; row < b.rows; row++) {
            switch (result.state(row)) {
            case NewRow::Equal:
                out.insert("equal " + n(result.old_row(row)) + " " + n(row));
                break;
            case NewRow::Changed: {
                const u32 old_row = result.old_row(row);
                std::string line = "changed " + n(old_row) + " " + n(row);
                for (u32 p = 0; p < columns.pairs.size(); p++) {
                    const Pair& pair = columns.pairs[p];
                    if (!pair.is_key && verdict(old_row, row, pair) == CellDiff::Different)
                        line += " " + std::to_string(p);
                }
                out.insert(line);
                break;
            }
            case NewRow::Added: out.insert("added " + n(row)); break;
            case NewRow::Duplicate: out.insert("duplicate new " + n(row)); break;
            case NewRow::NoKey: out.insert("no key new " + n(row)); break;
            case NewRow::Blank: out.insert("blank new " + n(row)); break;
            }
        }
        for (u32 row = a.first; row < a.rows; row++) {
            switch (result.old_state(row)) {
            case OldRow::Matched: break;
            case OldRow::Removed: out.insert("removed " + n(row)); break;
            case OldRow::Duplicate: out.insert("duplicate old " + n(row)); break;
            case OldRow::NoKey: out.insert("no key old " + n(row)); break;
            case OldRow::Blank: out.insert("blank old " + n(row)); break;
            }
        }
        DuplicateList list;
        if (list_duplicates(a, b, columns, key_options, result, job, &list) != Status::Ok)
            out.insert("list_duplicates failed");
        for (const DuplicateGroup& g : list.groups) {
            std::string line = "group";
            for (u32 i = 0; i < g.old_count + g.new_count; i++)
                line += (i < g.old_count ? " o" : " n") + n(list.rows[g.first + i]);
            out.insert(line);
        }
        if (result.above)
            out.insert(result.above_differs ? "above differs" : "above same");
        out.insert("format only " + std::to_string(result.format_only));
        return out;
    }

    std::string facts_line()
    {
        run();
        if (status != Status::Ok)
            return "status " + std::to_string(static_cast<int>(status));
        std::string s;
        for (const std::string& fact : facts()) {
            if (fact != "format only 0")
                s += (s.empty() ? "" : ", ") + fact;
        }
        return s;
    }

    static Sink sink_to(std::string* out)
    {
        Sink sink;
        sink.context = out;
        sink.write = [](void* context, const char* data, size_t size) {
            static_cast<std::string*>(context)->append(data, size);
            return true;
        };
        return sink;
    }

    Report report() const { return { "a.csv", "b.csv", &a, &b, &columns, &key_options, &result }; }

    std::string json()
    {
        std::string out;
        status = write_json(report(), job, sink_to(&out));
        return out;
    }

    // The workbook with the differences.
    std::string book(ExportResult* found = nullptr)
    {
        static const ExportText kText = { "Summary", "Changes", "Added", "Removed", "Old row", "New row",
                                          "Column",  "Old",     "New",   "%",       "Row" };
        const ExportLine lines[] = { { "Result", "" }, { "Old file", "a & b.csv" }, { "Changed", "", result.changed, true } };
        std::string out;
        ExportResult other;
        status = write_xlsx(report(), kText, lines, 3, job, sink_to(&out), found ? found : &other);
        return out;
    }
};

static std::string diff(const std::string& a, const std::string& b)
{
    Test t;
    t.old_text = a;
    t.new_text = b;
    return t.facts_line();
}

// Checks the whole grammar of a JSON text.
struct JsonChecker {
    const char* p;
    const char* end;

    bool value()
    {
        blanks();
        if (p == end)
            return false;
        if (*p == '{' || *p == '[') {
            const bool object = *p == '{';
            const char close = object ? '}' : ']';
            p++;
            blanks();
            if (p < end && *p == close)
                return p++, true;
            for (;;) {
                blanks();
                if (object && (!string() || !skip(':')))
                    return false;
                if (!value())
                    return false;
                blanks();
                if (p < end && *p == close)
                    return p++, true;
                if (!skip(','))
                    return false;
            }
        }
        if (*p == '"')
            return string();
        const char* const from = p;
        while (p < end && (isalnum(static_cast<unsigned char>(*p)) || *p == '-' || *p == '.'))
            p++;
        const std::string word(from, p);
        if (word == "true" || word == "false" || word == "null")
            return true;
        char* stop;
        strtod(word.c_str(), &stop);
        return !word.empty() && !*stop;
    }
    bool string()
    {
        blanks();
        if (p == end || *p++ != '"')
            return false;
        while (p < end && *p != '"') {
            if (static_cast<unsigned char>(*p) < 32)
                return false;
            if (*p++ == '\\') {
                if (p == end || !strchr("\"\\/bfnrtu", *p))
                    return false;
                if (*p == 'u') {
                    for (int i = 0; i < 4; i++) {
                        if (++p == end || !isxdigit(static_cast<unsigned char>(*p)))
                            return false;
                    }
                }
                p++;
            }
        }
        return p < end && *p++ == '"';
    }
    bool skip(char c)
    {
        blanks();
        return p < end && *p++ == c;
    }
    void blanks()
    {
        while (p < end && (*p == ' ' || *p == '\n'))
            p++;
    }
};

static bool valid_json(const std::string& s)
{
    JsonChecker c = { s.data(), s.data() + s.size() };
    Utf8Check utf8;
    utf8.feed(s.data(), s.size());
    utf8.finish();
    if (!c.value() || utf8.bad)
        return false;
    c.blanks();
    return c.p == c.end;
}

// ---- Cases ----

static std::string utf16(const std::string& utf8, bool big, bool mark)
{
    std::wstring w(utf8.size() + 1, 0);
    w.resize(static_cast<size_t>(MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                                                     w.data(), static_cast<int>(w.size()))));
    if (mark)
        w.insert(w.begin(), 0xFEFF);
    std::string out;
    for (const wchar_t c : w) {
        const char low = static_cast<char>(c), high = static_cast<char>(c >> 8);
        out += big ? high : low;
        out += big ? low : high;
    }
    return out;
}

static std::string windows1252(const std::string& utf8)
{
    std::wstring w(utf8.size() + 1, 0);
    w.resize(static_cast<size_t>(MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                                                     w.data(), static_cast<int>(w.size()))));
    std::string out(w.size() + 1, 0);
    out.resize(static_cast<size_t>(WideCharToMultiByte(1252, 0, w.data(), static_cast<int>(w.size()), out.data(),
                                                       static_cast<int>(out.size()), nullptr, nullptr)));
    return out;
}

static void test_basics()
{
    CHECK_TEXT(diff("id;v\n1;a\n2;b\n", "id;v\n1;a\n2;b\n"), "equal 2 2, equal 3 3");
    CHECK_TEXT(diff("id;v\n1;a\n2;b\n3;c\n", "id;v\n3;c\n1;x\n4;d\n"),
               "added 4, changed 2 3 1, equal 4 2, removed 3");
    // Another order of columns, another separator, another line end.
    Test t;
    t.key = { 1 };
    t.old_text = "id;v;w\n1;a;x\n2;b;y\n";
    t.new_text = "w,id,v\r\nx,1,a\r\nz,2,b\r\n";
    CHECK_TEXT(t.facts_line(), "changed 3 3 0, equal 2 2");
    CHECK(t.columns.reordered);
}

static void test_characters()
{
    const auto read = [](std::string_view s) {
        std::string out;
        const std::string text(s); // so that AddressSanitizer sees its end
        for (const char *p = text.data(), *end = p + text.size(); p < end;)
            out += std::to_string(next_char(p, end)) + " ";
        return out;
    };
    CHECK_TEXT(read("a\xC3\xB1\xE2\x82\xAC\xF0\x9F\x98\x80"), "97 241 8364 128512 ");
    CHECK_TEXT(read("\xC3" "a\xE2\x82"), "65533 97 65533 65533 "); // the letter after a damaged one is kept
    CHECK_TEXT(read("\x80\xC0\x80\xE0\x80\x80\xED\xA0\x80"), "65533 65533 65533 65533 65533 65533 65533 65533 65533 ");
    CHECK_TEXT(read("\xF4\x90\x80\x80\xF4\x8F\xBF\xBF\xFF"), "65533 65533 65533 65533 1114111 65533 ");
}

static void test_columns()
{
    CHECK_TEXT(diff("id;v;old\n1;a;x\n", "id;v;new\n1;a;y\n"), "column added 3, column removed 3, equal 2 2");
    // Repeated names match in order.
    CHECK_TEXT(diff("id;v;v\n1;a;b\n", "id;v;v\n1;a;c\n"), "changed 2 2 2");
    // Spaces around a name do not matter.
    CHECK_TEXT(diff("id; v \n1;a\n", "id;v\n1;a\n"), "equal 2 2");
    // The empty columns that Excel leaves at the end are not a difference, unless they have data.
    CHECK_TEXT(diff("id;v;;\n1;a;;\n", "id;v\n1;a\n"), "equal 2 2");
    CHECK_TEXT(diff("id;v;;\n1;a;;z\n", "id;v\n1;a\n"), "column removed 4, equal 2 2");
    // Cells beyond the header are compared by position.
    CHECK_TEXT(diff("id;v\n1;a;x\n", "id;v\n1;a;y\n"), "changed 2 2 2");
    // A missing cell is an empty one.
    CHECK_TEXT(diff("id;v;w\n1;a\n", "id;v;w\n1;a;\n"), "equal 2 2");
    CHECK(diff("a\n1\n", "b\n1\n") == "status " + std::to_string(static_cast<int>(Status::NoCommonColumn)));
}

static void test_keys()
{
    CHECK_TEXT(diff("id;v\n00123;a\n", "id;v\n123;a\n"), "added 2, removed 2");
    CHECK_TEXT(diff("id;v\nA;a\n", "id;v\na;a\n"), "added 2, removed 2");
    CHECK_TEXT(diff("id;v\n1;a\n", "id;v\n1 ;a\n"), "added 2, removed 2");
    // Repeated in the old file, in the new one, and only among the added rows.
    CHECK_TEXT(diff("id;v\n1;a\n1;b\n2;c\n", "id;v\n1;a\n2;c\n"),
               "duplicate new 2, duplicate old 2, duplicate old 3, equal 4 3, group o2 o3 n2");
    CHECK_TEXT(diff("id;v\n1;a\n2;c\n", "id;v\n1;a\n2;c\n1;b\n"),
               "duplicate new 2, duplicate new 4, duplicate old 2, equal 3 3, group o2 n2 n4");
    CHECK_TEXT(diff("id;v\n1;a\n", "id;v\n1;a\n9;b\n9;c\n"),
               "duplicate new 3, duplicate new 4, equal 2 2, group n3 n4");
    CHECK_TEXT(diff("id;v\n9;b\n9;c\n1;a\n", "id;v\n1;a\n"),
               "duplicate old 2, duplicate old 3, equal 4 2, group o2 o3");
    // Without key, and rows without anything.
    CHECK_TEXT(diff("id;v\n;a\n;\n\n1;b\n", "id;v\n1;b\n;z\n"),
               "blank old 3, blank old 4, equal 5 2, no key new 3, no key old 2");

    Test t; // several columns: they are never joined
    t.key = { 0, 1 };
    t.old_text = "k;l;v\na;bc;1\nab;c;2\n";
    t.new_text = "k;l;v\nab;c;2\na;bc;3\n";
    CHECK_TEXT(t.facts_line(), "changed 2 3 2, equal 3 2");

    Test z;
    z.key_options.ignore_zeros = true;
    z.old_text = "id;v\n00123;a\n000;b\n7;c\n";
    z.new_text = "id;v\n123;a\n0;b\n007;c\n";
    CHECK_TEXT(z.facts_line(), "equal 2 2, equal 3 3, equal 4 4");
    Test s;
    s.key_options.ignore_spaces = true;
    s.old_text = "id;v\n 1;a\n2\xC2\xA0;b\n";
    s.new_text = "id;v\n1 ;a\n2;b\n";
    CHECK_TEXT(s.facts_line(), "equal 2 2, equal 3 3");
}

static void test_few_matches()
{
    Test t;
    t.old_text = t.new_text = "id;v\n";
    for (int i = 100; i < 150; i++) {
        t.old_text += "00" + std::to_string(i) + ";x\n";
        t.new_text += std::to_string(i) + (i < 120 ? " ;x\n" : ";x\n");
    }
    CHECK(t.run() == Status::Ok);
    CHECK(t.result.few_matches && t.result.match_without_zeros == 30 &&
          t.result.match_without_spaces == 0);
    CHECK(t.result.added == 50 && t.result.removed == 50);

    Test s;
    s.old_text = s.new_text = "id;v\n";
    for (int i = 100; i < 150; i++) {
        s.old_text += std::to_string(i) + ";x\n";
        s.new_text += (i < 110 ? " " : "x") + std::to_string(i) + ";x\n";
    }
    CHECK(s.run() == Status::Ok);
    CHECK(s.result.few_matches && s.result.match_without_zeros == 0 &&
          s.result.match_without_spaces == 10);
}

static void test_numbers()
{
    const auto cells = [](const std::string& a, const std::string& b) {
        Test t;
        t.old_text = "id\tv\n1\t" + a + "\n";
        t.new_text = "id\tv\n1\t" + b + "\n";
        const std::string s = t.facts_line();
        return s == "equal 2 2"                    ? std::string("same")
               : s == "equal 2 2, format only 1"   ? "value"
               : s == "changed 2 2 1"              ? "different"
               : t.status == Status::NeedsAnswer  ? "ask"
                                                   : s;
    };
    CHECK_TEXT(cells("1", "1,0"), "value");
    CHECK_TEXT(cells("1.50", "1,5"), "value");
    CHECK_TEXT(cells("1.234.567", "1234567"), "value");
    CHECK_TEXT(cells("1.234,50", "1,234.5"), "value");
    CHECK_TEXT(cells("-0", "0"), "value");
    CHECK_TEXT(cells("-0,00", "0"), "value");
    CHECK_TEXT(cells("+5", "5"), "value");
    CHECK_TEXT(cells(".5", "0,5"), "value");
    CHECK_TEXT(cells("-1", "1"), "different");
    CHECK_TEXT(cells("1000", "1200"), "different");
    CHECK_TEXT(cells("007", "7"), "different");
    CHECK_TEXT(cells("1E5", "100000"), "different");
    CHECK_TEXT(cells("1234567890123456", "1234567890123456,0"), "different");
    CHECK_TEXT(cells("123456789012345", "123456789012345,0"), "value");
    CHECK_TEXT(cells("0.12345678901234567890", "0.12345678901234567891"), "different");
    CHECK_TEXT(cells("5.", "5"), "different");
    CHECK_TEXT(cells("1,23,456", "123456"), "different");
    CHECK_TEXT(cells("$1", "1"), "different");
    CHECK_TEXT(cells("15%", "15"), "different");
    CHECK_TEXT(cells("a ", "a"), "different");
    CHECK_TEXT(cells("a\xC2\xA0", "a "), "different");
    CHECK_TEXT(cells("\xC3\xA9", "e\xCC\x81"), "different");
    CHECK_TEXT(cells("", "0"), "different");
    CHECK_TEXT(cells("TRUE", "true"), "different");
    // Only asks when the answer changes the result.
    CHECK_TEXT(cells("1.234", "1234"), "ask");
    CHECK_TEXT(cells("1.234", "1,234"), "ask");
    CHECK_TEXT(cells("1.234", "1.234"), "same");
    CHECK_TEXT(cells("1.234", "1.235"), "different");

    // Another value of the column gives the answer.
    CHECK_TEXT(diff("id\tv\n1\t1.234\n2\t0.5\n", "id\tv\n1\t1234\n2\t0.5\n"), "changed 2 2 1, equal 3 3");
    CHECK_TEXT(diff("id\tv\n1\t1.234\n2\t0,5\n", "id\tv\n1\t1234\n2\t0,5\n"),
               "equal 2 2, equal 3 3, format only 1");
    // A column with both signs decides nothing: the doubtful value counts as a change.
    CHECK_TEXT(diff("id\tv\n1\t1.234\n2\t0,5\n3\t0.7\n", "id\tv\n1\t1234\n2\t0,5\n3\t0.7\n"),
               "changed 2 2 1, equal 3 3, equal 4 4");
    // The same text is another number if each file uses its own sign.
    CHECK_TEXT(diff("id\tv\n1\t1.234\n2\t0.5\n", "id\tv\n1\t1.234\n2\t0,5\n"),
               "changed 2 2 1, equal 3 3, format only 1");

    // Also if only a row without pair says it, but not if a file uses both signs.
    CHECK_TEXT(diff("id\tv\n1\t1.234\n2\t0.5\n", "id\tv\n1\t1.234\n3\t0,7\n"),
               "added 3, changed 2 2 1, removed 3");
    CHECK_TEXT(diff("id\tv\n1\t0.5\n2\t0,7\n3\t1.234\n", "id\tv\n1\t0,5\n2\t0,7\n3\t1.234\n"),
               "equal 2 2, equal 3 3, equal 4 4, format only 1");
    // A long cell with quotes, only in the new file, in a column whose sign must be found.
    std::string quoted;
    for (int i = 0; i < 3000; i++)
        quoted += "a\"\"";
    CHECK_TEXT(diff("id;v\n1;1.234\n4;0.5\n", "id;v\n2;\"" + quoted + "\"\n3;0.5\n1;1234\n"),
               "added 2, added 3, changed 2 4 1, removed 3");

    Test t;
    t.old_text = "id\tv\n1\t1.234\n";
    t.new_text = "id\tv\n1\t1234\n";
    t.decimal = ',';
    CHECK_TEXT(t.facts_line(), "equal 2 2, format only 1");
    t.decimal = '.';
    CHECK_TEXT(t.facts_line(), "changed 2 2 1");

    double p = 0;
    const auto percent = [](const char* a, const char* b, double* out) {
        return percent_change({ a }, { b }, {}, {}, out);
    };
    CHECK(percent("1000", "1200", &p) == Percent::Known && p == 20);
    CHECK(percent("-10", "-5", &p) == Percent::Known && p == 50);
    CHECK(percent("0", "5", &p) == Percent::None);
    CHECK(percent("a", "5", &p) == Percent::None);
    CHECK(percent("1000", "1.234", &p) == Percent::Depends);
    CHECK(percent("1.000", "1.500", &p) == Percent::Known && p == 50);

    // The sign of each column decides what can be read in two ways, and only that.
    const auto percent_in = [&p](const char* a, Point point_a, const char* b, Point point_b) {
        Format format_a, format_b;
        format_a.point = point_a;
        format_b.point = point_b;
        return percent_change({ a }, { b }, format_a, format_b, &p);
    };
    CHECK(percent_in("1.500", Point::Comma, "1.500", Point::Dot) == Percent::Known && p < -99.89 && p > -99.91);
    CHECK(percent_in("1.000", Point::Comma, "1.500", Point::Dot) == Percent::Known && p < -99.84 && p > -99.86);
    CHECK(percent_in("1.000", Point::Dot, "1.500", Point::Dot) == Percent::Known && p == 50);
    CHECK(percent_in("1000", Point::Comma, "1.5", Point::Comma) == Percent::Known && p < -99.84 && p > -99.86);
    CHECK(percent_in("1.000", Point::Dot, "1.500", Point::Unknown) == Percent::Known && p == 50);
    CHECK(percent_in("1.000", Point::Mixed, "1.500", Point::Dot) == Percent::Depends);
}

static void test_csv()
{
    // Quotes: separators, line breaks and quotes inside; plain text around them.
    CHECK_TEXT(diff("id;v\n1;\"a;b\"\n2;\"c\nd\"\n3;\"e\"\"f\"\n", "id;v\n1;\"a;b\"\n2;\"c\nd\"\n3;\"e\"\"f\"\n"),
               "equal 2 2, equal 3 3, equal 4 4");
    CHECK_TEXT(diff("id;v\n1;5\" pipe\n2;x\n", "id;v\n1;\"5\"\" pipe\"\n2;x\n"), "equal 2 2, equal 3 3");
    CHECK_TEXT(diff("id;v\n1;\"a\"b\n", "id;v\n1;ab\n"), "equal 2 2");
    CHECK_TEXT(diff("id;v\n\"1\";a\n", "id;v\n1;\"a\"\n"), "equal 2 2");
    CHECK_TEXT(diff("id;v\r1;a\r2;b", "id;v\n1;a\n2;b\n"), "equal 2 2, equal 3 3");
    CHECK_TEXT(diff("sep=|\nid|v\n1|a;b\n", "id;v\n1;\"a;b\"\n"), "equal 2 2");

    Test open;
    open.old_text = "id;v\n1;a\n2;\"b\n3;c\n";
    open.new_text = "id;v\n1;a\n";
    CHECK(open.run() == Status::Ok);
    CHECK(open.a.open_quote == 2 && open.a.rows == 3);
    CHECK(!is_complete(open.a, open.b, open.result));

    const auto delimiter = [](const std::string& s) {
        Table t;
        return load(s, {}, &t) == Status::Ok ? t.delimiter : '?';
    };
    CHECK(delimiter("a;b;c\n1,5;2,5;3,5\n4,5;5,5;6,5\n") == ';');
    CHECK(delimiter("a,b,c\n1,2,3\n") == ',');
    CHECK(delimiter("a\tb\n1,5\t2;3\n") == '\t');
    CHECK(delimiter("a,b\n\"x;y\",2\n\"z;w\",3\n") == ',');
    CHECK(delimiter("Report, of sales\nid;v\n1;2\n3;4\n") == ';');
    CHECK(delimiter("id;precio;nota\n1;1,5;ok\n2;2,5\n3;3,5\n4;4,5;ok\n") == ';');
    std::string places = "id,nombre,lugar\n";
    for (int i = 0; i < 30; i++)
        places += std::to_string(i) + ",a,-33.41;-70.61\n";
    CHECK(delimiter(places) == ',');
    CsvOptions impossible;
    impossible.delimiter = '"';
    Table quote;
    CHECK(load("a;b\n1;2\n", impossible, &quote) == Status::Ok && quote.delimiter == ';');

    const auto header = [](const std::string& s) {
        Table t;
        return load(s, {}, &t) == Status::Ok ? static_cast<int>(t.header) : -1;
    };
    CHECK(header("id;v;w\n1;2;3\n") == 0);
    CHECK(header("Sales report;;;\n;;;\nid;name;price;stock\n1;a;2;3\n") == 2);
    CHECK(header("\n\nid;v\n1;2\n") == 2);

    // What is above the header is not compared by key, but a change there cannot pass as equal.
    const std::string total = "Total;1000;;\n;;;\nid;a;b;c\n1;x;y;z\n";
    CHECK_TEXT(diff(total, total), "above same, equal 4 4");
    CHECK_TEXT(diff(total, "Total;9999;;\nid;a;b;c\n1;x;y;z\n"), "above differs, equal 4 3");
    CHECK_TEXT(diff("id;a;b;c\n1;x;y;z\n", total), "above differs, equal 2 4");
    CHECK_TEXT(diff(total, "\"Total\";1000\n" + total.substr(13)), "above same, equal 4 4");

    CsvOptions options;
    options.header = 3;
    Table t;
    CHECK(load("id;v\n1;2\n", options, &t) == Status::NoHeaderRow);
    options.header = 0;
    CHECK(load("7;8\n9;10\n", options, &t) == Status::Ok && t.first == 0 && t.name(1) == "Columna 2");
    CHECK(load("", {}, &t) == Status::Empty);
    CHECK(load("\xEF\xBB\xBF", {}, &t) == Status::Empty);
    // Only a header: everything is added or removed.
    CHECK_TEXT(diff("id;v\n", "id;v\n1;a\n"), "added 2");

    CHECK(load("id;v;w\n1;2\n\n3;4;5;6\n7;8;9\n", {}, &t) == Status::Ok && t.short_rows == 1 &&
          t.long_rows == 1);
    CHECK(load("Title\nid;v\n1;2\n", {}, &t) == Status::Ok && t.header == 1 && t.short_rows == 0);

    CHECK(load(std::string(kMaxColumns, ';'), {}, &t) == Status::TooManyColumns);
    CHECK(load(std::string(kMaxColumns - 1, ';'), {}, &t) == Status::Ok);

    // A file that ends before what its size says.
    const std::string half = "id;v\n1;2\n";
    Bytes b = { &half };
    Source source;
    source.read = Bytes::read;
    source.context = &b;
    source.size = 5000;
    CHECK(load_csv(source, {}, {}, &t) == Status::ReadFailed);
    source.size = kMaxCsvSize + 1;
    CHECK(load_csv(source, {}, {}, &t) == Status::FileTooBig);
}

static void test_encodings()
{
    std::string text = "id;nombre\n1;Ñandú €5\n2;café\n";
    for (int i = 3; i < 200; i++)
        text += std::to_string(i) + ";fila número " + std::to_string(i) + "\n";
    const std::string forms[] = { text, "\xEF\xBB\xBF" + text, utf16(text, false, true),
                                  utf16(text, true, true), utf16(text, false, false),
                                  utf16(text, true, false), windows1252(text) };
    const Encoding wanted[] = { Encoding::Utf8, Encoding::Utf8, Encoding::Utf16Le, Encoding::Utf16Be,
                                Encoding::Utf16Le, Encoding::Utf16Be, Encoding::Windows1252 };
    for (size_t i = 0; i < 7; i++) {
        for (const size_t most : { size_t(1), size_t(7), SIZE_MAX }) {
            Test t;
            t.old_text = text;
            t.new_text = forms[i];
            t.most = most;
            CHECK(t.run() == Status::Ok);
            CHECK(t.b.encoding == wanted[i] && !t.b.bad_text);
            CHECK(t.result.equal == 199 && !t.result.changed && !t.result.added);
        }
    }
    const std::string emoji = "id;v\n1;\xF0\x9F\x98\x80\n";
    CHECK_TEXT(diff(emoji, utf16(emoji, false, true)), "equal 2 2");

    // One damaged character does not change the encoding of all the others.
    Test t;
    t.old_text = "id;v\n1;café\n2;más\n3;a\xFF" "b\n";
    t.new_text = "id;v\n1;café\n2;más\n3;ab\n";
    CHECK_TEXT(t.facts_line(), "changed 4 4 1, equal 2 2, equal 3 3");
    CHECK(t.a.encoding == Encoding::Utf8 && t.a.bad_text == 1);
    CHECK(valid_json(t.json()));

    Table table; // half a surrogate pair, and half a character at the end
    CHECK(load(std::string("\xFF\xFE" "a\0;\0b\0\n\0" "1\0;\0\x3D\xD8\n\0" "2\0;\0c\0x", 25), {}, &table) ==
              Status::Ok &&
          table.bad_text == 2);
}

static void test_json()
{
    Test t;
    t.old_text = "sku;Precio;Nota\n00123;1000;a\n00077;1;b\n5;0,5;\"x\"\"\\\n\"\n8;1;z\n8;2;z\n;1;1\n";
    t.new_text = "sku;Precio;Nota;Otro\n00123;1200;a;\n5;0,75;\x01;\n00981;1;q;\n";
    CHECK(t.run() == Status::Ok);
    const std::string s = t.json();
    CHECK(valid_json(s));
    const auto has = [&](const char* part) { return s.find(part) != std::string::npos; };
    CHECK(has("\"result\": \"different\"") && has("\"complete\": false"));
    CHECK(has("{\"column\": \"Precio\", \"old\": \"1000\", \"new\": \"1200\", \"percent\": 20}"));
    CHECK(has("\"old\": \"0,5\", \"new\": \"0,75\", \"percent\": 50}"));
    CHECK(has("\"old\": \"x\\\"\\\\\\n\", \"new\": \"\\u0001\"}"));
    CHECK(has("{\"key\": [\"00981\"], \"newRow\": 4}") && has("{\"key\": [\"00077\"], \"oldRow\": 3}"));
    CHECK(has("{\"code\": \"duplicate_key\", \"key\": [\"8\"], \"oldRows\": [6, 7], \"newRows\": []}") ||
          has("{\"code\": \"duplicate_key\", \"key\": [\"8\"], \"oldRows\": [5, 6], \"newRows\": []}"));
    CHECK(has("{\"code\": \"empty_key\""));
    CHECK(has("\"added\": [\"Otro\"]"));

    const auto result = [](const std::string& a, const std::string& b) {
        Test x;
        x.old_text = a;
        x.new_text = b;
        return x.run() == Status::Ok ? static_cast<int>(outcome(x.a, x.b, x.columns, x.result)) : -1;
    };
    CHECK(result("id;v\n1;a\n", "id;v\n1;a\n") == static_cast<int>(Outcome::Equal));
    CHECK(result("id;v\n1;a\n", "v;id\na;1\n") == static_cast<int>(Outcome::Equal));
    CHECK(result("id;v\n1;a\n", "id;v\n1;b\n") == static_cast<int>(Outcome::Different));
    CHECK(result("id;v\n1;a\n", "id;v;w\n1;a;\n") == static_cast<int>(Outcome::Different));
    CHECK(result("id;v\n1;a\n1;a\n", "id;v\n1;a\n1;a\n") == static_cast<int>(Outcome::Incomplete));
    CHECK(result("id;v\n1;a\n;a\n", "id;v\n1;a\n") == static_cast<int>(Outcome::Incomplete));
    CHECK(result("Hoy;;\nid;v;w\n1;a;b\n", "Hoy;;\nid;v;w\n1;a;b\n") == static_cast<int>(Outcome::Equal));
    CHECK(result("Hoy;;\nid;v;w\n1;a;b\n", "Ayer;;\nid;v;w\n1;a;b\n") == static_cast<int>(Outcome::Incomplete));
    CHECK(result("id;v\n1;\"a\n", "id;v\n1;\"a\n") == static_cast<int>(Outcome::Incomplete));

    // Groups go in the order of their first row, whatever the hash is.
    std::string rows = "id;v\n";
    for (int i = 0; i < 50; i++)
        rows += std::to_string(i) + ";a\n" + std::to_string(i) + ";b\n";
    Test d;
    d.old_text = d.new_text = rows;
    CHECK(d.run() == Status::Ok);
    DuplicateList list;
    CHECK(list_duplicates(d.a, d.b, d.columns, {}, d.result, {}, &list) == Status::Ok &&
          list.groups.size() == 50);
    for (u32 i = 0; i < list.groups.size(); i++)
        CHECK(list.rows[list.groups[i].first] == 1 + 2 * i);
}

// The cells as "text|n:1.5|d:2026-01-01/next row", or the status.
static std::string cells_of(const std::string& bytes, const std::string& sheet = "", Table* table = nullptr,
                            const char* separators = "|/");

// The parts of a workbook, read without any code of the program. Empty if something does not match.
static std::map<std::string, std::string> unzip(const std::string& zip)
{
    std::map<std::string, std::string> out;
    const auto get = [&](size_t at, int size) {
        size_t v = 0;
        for (int i = size; i--;)
            v = v << 8 | (at + i < zip.size() ? static_cast<unsigned char>(zip[at + i]) : 0u);
        return v;
    };
    const size_t end = zip.size() - 22;
    if (zip.size() < 22 || get(end, 4) != 0x06054B50 || get(end + 12, 4) + get(end + 16, 4) != end)
        return {};
    size_t at = get(end + 16, 4);
    for (size_t i = 0; i < get(end + 10, 2); i++) {
        const std::string name = zip.substr(at + 46, get(at + 28, 2));
        const size_t local = get(at + 42, 4), packed = get(at + 20, 4), size = get(at + 24, 4);
        const size_t from = local + 30 + get(local + 26, 2) + get(local + 28, 2);
        if (get(at, 4) != 0x02014B50 || get(local, 4) != 0x04034B50 || zip.substr(local + 30, name.size()) != name)
            return {};
        // The sizes are again after the data.
        for (int k = 0; k < 3; k++) {
            if (get(from + packed, 4) != 0x08074B50 || get(from + packed + 4 + 4 * k, 4) != get(at + 16 + 4 * k, 4))
                return {};
        }
        std::string data;
        if (!books::inflate(zip.substr(from, packed), &data, size_t(1) << 30) || data.size() != size ||
            books::crc32_bytes(data) != zip.substr(at + 16, 4))
            return {};
        out[name] = data;
        at += 46 + name.size();
    }
    return out;
}

// What a sheet of the exported workbook has to say, from the facts of the comparison. Its separators are not in
// any text of the tests.
constexpr char kCell = '\x1D', kRow = '\x1E';

static std::string exported(const Test& t, const std::string& sheet)
{
    const auto cell = [&](const Table& table, u32 row, u32 column, const std::string& last = "") {
        std::vector<Cell> cells(table.columns.size());
        const u32 n = split_row(table, row, cells.data(), static_cast<u32>(cells.size()));
        const Kind kind = column < n ? cells[column].kind : Kind::Text;
        std::string s = t.text(table, row, column);
        size_t digits = 0;
        for (const char c : s)
            digits += c >= '0' && c <= '9' && (digits || c != '0');
        for (size_t i = 0; i < s.size(); i++) { // what the table of a workbook cannot have
            if (static_cast<unsigned char>(s[i]) >= 0xF8)
                s[i] = '?';
        }
        return (kind == Kind::Bool ? "b:" : kind == Kind::Number && digits <= 15 && s.size() < 255 ? "n:" : "") + s + last;
    };
    std::string out;
    if (sheet == "Changes") {
        for (const Pair& p : t.columns.pairs)
            out += p.is_key ? std::string(t.b.name(p.new_column)) + kCell : "";
        for (const char* const title : { "Old row", "New row", "Column", "Old", "New" })
            out += std::string(title) + kCell;
        out += "%";
        for (u32 row = t.b.first; row < t.b.rows; row++) {
            if (t.result.state(row) != NewRow::Changed)
                continue;
            for (const Pair& p : t.columns.pairs) {
                const u32 old_row = t.result.old_row(row);
                if (p.is_key || t.verdict(old_row, row, p) != CellDiff::Different)
                    continue;
                out += kRow;
                for (const Pair& key : t.columns.pairs)
                    out += key.is_key ? cell(t.b, row, key.new_column, { kCell }) : "";
                out += "n:" + std::to_string(old_row + 1) + kCell + "n:" + std::to_string(row + 1) + kCell +
                       std::string(t.b.name(p.new_column)) + kCell + cell(t.a, old_row, p.old_column, { kCell }) +
                       cell(t.b, row, p.new_column);
            }
        }
        return out;
    }
    const bool added = sheet == "Added";
    const Table& table = added ? t.b : t.a;
    out = "Row";
    for (u32 i = 0; i < table.columns.size(); i++)
        out += kCell + std::string(table.name(i));
    for (u32 row = table.first; row < table.rows; row++) {
        if (added ? t.result.state(row) != NewRow::Added : t.result.old_state(row) != OldRow::Removed)
            continue;
        out += kRow + std::string("n:") + std::to_string(row + 1);
        for (u32 i = 0; i < table.columns.size(); i++)
            out += kCell + cell(table, row, i);
    }
    return out;
}

// Without empty cells at the end of the rows, nor the percentages of the changes.
static std::string simple_cells(const std::string& cells, bool changes, size_t keys)
{
    std::string out;
    std::istringstream rows(cells);
    std::string row;
    for (bool first = true; std::getline(rows, row, kRow); first = false) {
        if (changes && !first) {
            size_t at = 0;
            for (size_t i = 0; i < keys + 5 && at != std::string::npos; i++)
                at = row.find(kCell, at + (i != 0));
            row = row.substr(0, at);
        }
        while (!row.empty() && row.back() == kCell)
            row.pop_back();
        out += (first ? "" : std::string(1, kRow)) + row;
    }
    return out;
}

static std::string export_problem(Test* t)
{
    const std::string bytes = t->book();
    if (t->status != Status::Ok)
        return "the workbook gave status " + std::to_string(static_cast<int>(t->status)) + "\n";
    const std::map<std::string, std::string> parts = unzip(bytes);
    if (parts.size() != 9)
        return "the workbook is not a valid ZIP\n";
    for (const auto& part : parts) {
        if (part.second.find("<f") != std::string::npos && part.first != "xl/styles.xml")
            return "the workbook has a formula\n";
    }
    size_t keys = 0;
    for (const Pair& p : t->columns.pairs)
        keys += p.is_key;
    for (const std::string sheet : { "Changes", "Added", "Removed" }) {
        const std::string wanted = exported(*t, sheet);
        const bool changes = sheet == "Changes";
        const std::string got = cells_of(bytes, sheet, nullptr, "\x1D\x1E");
        if (simple_cells(got, changes, keys) != simple_cells(wanted, changes, keys))
            return "the sheet " + sheet + " is\n" + got + "\nand not\n" + wanted + "\n";
    }
    return "";
}

static void test_export()
{
    Test t;
    t.old_text = "id;Precio;Nota\n1;1000;=1+1\n2;5;x\n3;1,5;_x0041_ y _x00zz_\n4;9;gone\n5;0;<a> & \"\"b\"\"\n";
    t.new_text = "id;Precio;Nota\n1;1200;@SUM(A1)\n2;5;\"dos\nl\xC3\xADneas\"\n3;1,5;\x01\x1F\n5;1;\xF0\x9F\x98\x80\n007;1;-2+3\n";
    t.run();
    ExportResult result;
    const std::string bytes = t.book(&result);
    CHECK(t.status == Status::Ok && !result.cut_cells && !result.left_out);
    CHECK_TEXT(cells_of(bytes, "Summary"), "Result/Old file|a & b.csv/Changed|n:4");
    CHECK_TEXT(cells_of(bytes, "Changes"),
               "id|Old row|New row|Column|Old|New|%/1|n:2|n:2|Precio|1000|1200|n:0.2/1|n:2|n:2|Nota|=1+1|@SUM(A1)/"
               "2|n:3|n:3|Nota|x|dos\nl\xC3\xADneas/3|n:4|n:4|Nota|_x0041_ y _x00zz_|\x01\x1F/5|n:6|n:5|Precio|0|1/"
               "5|n:6|n:5|Nota|<a> & \"\"b\"\"|\xF0\x9F\x98\x80");
    CHECK_TEXT(cells_of(bytes, "Added"), "Row|id|Precio|Nota/n:6|007|1|-2+3");
    CHECK_TEXT(cells_of(bytes, "Removed"), "Row|id|Precio|Nota/n:5|4|9|gone");
    CHECK_TEXT(export_problem(&t), "");

    // A text longer than what Excel admits is cut in a whole character, and it is said.
    Test big;
    const std::string pair = "\xF0\x9F\x98\x80"; // two characters for Excel
    std::string longest(32767, 'a'), longer = "b";
    for (int i = 0; i < 20000; i++)
        longer += pair;
    big.old_text = "id;v\n1;" + longest + "\n";
    big.new_text = "id;v\n1;" + longer + "\n";
    big.run();
    const std::string cut = cells_of(big.book(&result), "Changes");
    CHECK(result.cut_cells == 1);
    CHECK(cut.find("|" + longest + "|") != std::string::npos);
    CHECK(cut.size() == std::string("id|Old row|New row|Column|Old|New|%/1|n:2|n:2|v||").size() + 32767 + 1 + 16383 * 4);

    // Excel does not open a workbook with a number of 255 characters.
    Random plain(1);
    books::Book numbers;
    numbers.plain = true;
    numbers.sheets.push_back({ "Hoja1", "", { { { "id" }, { "v" } }, { { "a" }, { "1E-260", 'n' } }, { { "b" }, { "1E-240", 'n' } } }, "" });
    Test tiny;
    tiny.old_text = books::write(plain, numbers);
    tiny.new_text = "id;v\na;2\nb;3\n";
    tiny.run();
    const std::string got = cells_of(tiny.book(), "Changes");
    CHECK(got.find("|0." + std::string(259, '0') + "1|") != std::string::npos);
    CHECK(got.find("|n:0." + std::string(239, '0') + "1|") != std::string::npos);

    // Enough text to move the window of the compressor many times, with parts that repeat far away.
    Test many;
    Random r(9);
    std::string block;
    for (int i = 0; i < 40000; i++)
        block += static_cast<char>('a' + pick(r, 26));
    many.old_text = many.new_text = "id;v;w\n";
    for (int i = 0; i < 400; i++) {
        const std::string n = std::to_string(i);
        many.old_text += n + ";" + block.substr(pick(r, 9000), pick(r, 31000)) + ";" + std::string(pick(r, 600), 'z') + "\n";
        many.new_text += n + ";" + block.substr(pick(r, 9000), pick(r, 31000)) + ";" + n + "\n";
    }
    many.run();
    const std::string packed = many.book();
    CHECK_TEXT(export_problem(&many), "");
    CHECK(packed.size() < (many.old_text.size() + many.new_text.size()) * 7 / 10);

    // The most columns that a sheet has: the number of the row does not fit.
    Test wide;
    wide.old_text = "id";
    for (int i = 1; i < 16384; i++)
        wide.old_text += ";c" + std::to_string(i);
    wide.new_text = wide.old_text + "\n1;2\n";
    wide.old_text += "\n";
    wide.run();
    CHECK(cells_of(wide.book(), "Added").substr(0, 6) == "id|c1|");
}

// A sheet has a last row: what does not fit is counted.
static void test_full_sheet()
{
    Test t;
    t.old_text = "id;v\n";
    t.new_text = "id;v\n";
    for (u32 i = 0; i < kMaxSheetRows + 9; i++)
        t.new_text += std::to_string(i) + ";\n";
    t.run();
    ExportResult result;
    Table table;
    CHECK(load(t.book(&result), CsvOptions(), &table, {}, SIZE_MAX, "Added") == Status::Ok);
    CHECK(result.left_out == 10 && table.rows == kMaxSheetRows);
}

static void test_proposed_key()
{
    const auto proposed = [](const std::string& a, const std::string& b) {
        Test t;
        u32 pair = kNone;
        t.old_text = a;
        t.new_text = b;
        t.run();
        u32 bad;
        propose_key(t.a, t.b, t.columns, &pair, &bad);
        return std::string(t.b.name(t.columns.pairs[pair].new_column)) + (bad ? " bad " + std::to_string(bad) : "");
    };
    CHECK_TEXT(proposed("n;SKU;v\n1;a;x\n2;b;x\n", "n;SKU;v\n1;a;x\n2;b;x\n"), "SKU");
    CHECK_TEXT(proposed("n;C\xC3\xB3" "digo\n1;a\n2;b\n", "n;C\xC3\xB3" "digo\n1;a\n2;b\n"), "C\xC3\xB3" "digo");
    CHECK_TEXT(proposed("sku;n\na;1\na;2\n", "sku;n\na;1\nb;2\n"), "n");
    CHECK_TEXT(proposed("a;b\n1;1\n1;1\n", "a;b\n1;1\n1;1\n"), "a bad 4");
    // Without a good one, the one that fails the least.
    CHECK_TEXT(proposed("a;sku;b\n1;x;1\n1;y;2\n1;y;1\n", "a;sku;b\n1;x;1\n1;y;2\n1;z;1\n"), "sku bad 2");
    CHECK_TEXT(proposed("a;b\n1;1\n1;\n2;\n2;2\n", "a;b\n1;1\n2;2\n"), "b bad 2"); // every copy is left out
    CHECK_TEXT(proposed("a;b\n1;1\n1;\n1;2\n", "a;b\n1;1\n\n1;1\n1;2\n"), "b bad 3");
    CHECK_TEXT(proposed("a;b\n;1\n2;2\n", "a;b\n1;1\n2;2\n"), "b");
}

// Many columns whose decimal sign must be found: the time must not grow with their square.
static void test_wide()
{
    std::string a = "id", b, row_a, row_b;
    for (int i = 0; i < 4000; i++) {
        a += ";c" + std::to_string(i);
        row_a += ";1.234";
        row_b += ";1234";
    }
    b = a += "\n";
    for (int i = 0; i < 100; i++) {
        a += std::to_string(i) + row_a + "\n";
        b += std::to_string(i) + row_b + "\n";
    }
    Test t;
    t.old_text = a;
    t.new_text = b;
    const ULONGLONG start = GetTickCount64();
    CHECK(t.run() == Status::NeedsAnswer && t.result.ask.size() == 4000);
    CHECK(GetTickCount64() - start < 1500);
}

static Test* sample(bool sheets)
{
    Test* const t = new Test;
    t->key = { 1 };
    t->old_text = "Title\nid;v;n;;\n";
    t->new_text = "Title;2\nn;id;v;extra\n";
    for (int i = 0; i < 60; i++) {
        const std::string n = std::to_string(i);
        t->old_text += "00" + n + ";\"a\"\"é" + n + "\";1.234,5;;\n";
        t->new_text += (i % 3 ? "1234,50" : "1.234") + std::string(";") + (i % 7 ? "00" : "") + n +
                       ";a\"é" + n + ";\n";
    }
    t->old_text += "001;x;y\n;q;\n\"open";
    t->new_text = windows1252(t->new_text + "1;9;z\n1;9;z\n");
    if (!sheets)
        return t;
    // The same new file against a workbook with dates, numbers and texts.
    Random r(4);
    books::Book book;
    book.sheets.push_back({ "Hoja1", "", { { { "Title" } }, { { "id" }, { "v" }, { "n" }, { "extra" } } }, "" });
    t->new_text = "Title;2\nn;id;v;extra\n";
    for (int i = 0; i < 40; i++) {
        const std::string n = std::to_string(i);
        book.sheets[0].cells.push_back({ { "00" + n }, { "a\"é" + n }, { "1234.5", 'n' }, { "2026-02-01", 'd' } });
        t->new_text += (i % 3 ? "1234,50" : "1.234") + std::string(";") + (i % 7 ? "00" : "") + n + ";a\"é" + n +
                       (i ? ";01/02/2026\n" : ";24/12/2026\n");
    }
    book.sheets[0].cells.push_back({ { "001" }, { "x" } });
    t->old_text = books::write(r, book);
    return t;
}

// Every reservation fails once: there is always a clean error and nothing is left behind.
static void test_memory(bool sheets)
{
    int failures = 0;
    for (int n = 0;; n++) {
        const std::unique_ptr<Test> t(sample(sheets));
        const int before = g_live;
        g_failed = false;
        g_fail_after = n;
        t->run();
        std::string json;
        u32 pair = 0, bad;
        if (t->status == Status::Ok)
            json = t->json();
        if (t->status == Status::Ok)
            t->book();
        if (t->status == Status::Ok)
            t->status = propose_key(t->a, t->b, t->columns, &pair, &bad);
        g_fail_after = -1;
        if (!g_failed) {
            CHECK(t->status == Status::Ok && valid_json(json));
            CHECK(t->result.changed + t->result.equal > 0 && t->result.old_duplicates > 0);
            break;
        }
        failures++;
        if (t->status != Status::NoMemory) {
            printf("FAIL: reservation %d gave status %d\n", n, static_cast<int>(t->status));
            g_errors++;
        }
        Test empty;
        std::swap(t->a, empty.a);
        CHECK(g_live >= before);
    }
    CHECK(g_live == 0);
    CHECK(failures > 100);
    printf("memory: %d reservations made to fail\n", failures);
}

static void test_cancel(bool sheets)
{
    static int left;
    int stops = 0;
    for (int n = 0;; n++) {
        const std::unique_ptr<Test> t(sample(sheets));
        left = n;
        t->job.cancelled = [](void*) { return left-- <= 0; };
        t->run();
        if (t->status == Status::Ok)
            t->json();
        if (t->status == Status::Ok)
            t->book();
        if (t->status == Status::Ok && left >= 0)
            break;
        stops++;
        CHECK(t->status == Status::Cancelled);
        if (stops > 1000)
            break;
    }
    CHECK(stops > 10 && stops < 1000);
}

// ---- Against the naive comparison ----


static std::string random_value(Random& r)
{
    static const char* const kValues[] = {
        "", "", "a", "b", "A", " a", "a ", "1", "1", "2", "10", "007", "7", "-1", "+1", "-0", "0", "1,0",
        "1.0", "1,5", "1.5", "1.50", "0,5", "0.5", "1.234", "1,234", "1234", "1.234,5", "1,234.5",
        "1234.5", "1.234.567", "1234567", "1E5", "100000", "a;b", "a,b", "\"", "a\"b", "\"\"", "x\ny",
        "x\r\ny", "\xC3\xA9", "\xE2\x82\xAC", "\xC2\xA0", "1234567890123456", "1234567890123456,0", ".5", "5.",
        "Columna 2", "0", "00",
    };
    return kValues[pick(r, sizeof(kValues) / sizeof(kValues[0]))];
}

// Values that are the same, or almost, in a workbook and in a CSV.
static naive::Cell random_cell(Random& r)
{
    static const char* const kNumbers[] = { "1", "2", "10", "7", "-1", "0", "-0", "1.5", "1.50", "0.5", "1.234", "1234",
                                            "1234.5", "1234567", "1E5", "1.5E-3", "123456789012345678", "0.30000000000000004",
                                            "0.1", "1.2340000000000001", "99999999999999995", "1.7976931348623157E+308",
                                            "1234567890123456781", "1234567890123456782", "1.2345678901234568E+18",
                                            "9007199254740993", "1234567890123456.5", "1000000000000000" };
    static const char* const kDates[] = { "2026-12-24", "2026-01-02", "2026-02-01", "2026-02-01 10:30:00", "10:30:00",
                                          "1900-01-01", "1900-02-29", "1999-12-31 23:59:59", "2012-11-10", "2026-02-01 00:00:01",
                                          "10:30:00.250", "2026-02-01 10:30:00.250", "00:30:00", "12:30:00",
                                          "2026-02-01 00:30:00", "2026-02-01 12:30:00", "1900-01-01 10:30:00" };
    switch (pick(r, 4)) {
    case 0: return { kNumbers[pick(r, sizeof(kNumbers) / sizeof(kNumbers[0]))], 'n' };
    case 1: return { kDates[pick(r, sizeof(kDates) / sizeof(kDates[0]))], 'd' };
    case 2: return { pick(r, 2) ? "TRUE" : "FALSE", 'b' };
    default: return { pick(r, 12) ? random_value(r) : "x\n" };
    }
}

static std::string random_typed_text(Random& r)
{
    static const char* const kTexts[] = {
        "24/12/2026", "12/24/2026", "2/1/2026", "02/01/2026", "1-2-2026", "01.02.2026", "2026-02-01", "2026/2/1",
        "01/02/26", "26/02/01", "10/11/12", "01/02/2026 10:30", "01/02/2026 10:30:00 a. m.", "2026-02-01T10:30:00",
        "10:30", "10:30:00", "10:30 AM", "31/12/1999 11:59:59 PM", "29/02/1900", "31/02/2026", "01/02/2026 25:00",
        "2026-02-01 00:00:01", "TRUE", "true", "Falso", "VERDADERO", "0.3", "0,3", "0.1", "0.0015", "123456789012346000",
        "1.234", "1,234", "1234", "100000", "0,30", "1.234,50", "2026-12-24", "1/2/3", "10/11/2012",
        "10:30:00.250", "10:30:00,25", "10:30:00.251", "12:30 AM", "12:30 PM", "0:30", "12:30", "10:30\xE2\x80\xAF" "AM",
        "01/02/2026 12:30 a. m.", "2026-02-01 12:30 PM", "2026-02-01 10:30:00.250", "1234567890123456781",
        "1234567890123456800", "1234567890123456780", "1234567890123456,5", "01/01/29", "01/01/30", "x",
    };
    return kTexts[pick(r, sizeof(kTexts) / sizeof(kTexts[0]))];
}

static std::string write_cell(Random& r, const std::string& s, char delimiter)
{
    const bool needs = s.find_first_of(std::string("\"\r\n") + delimiter) != std::string::npos;
    if (!needs && pick(r, 5))
        return s;
    std::string out = "\"";
    for (const char c : s)
        out += c == '"' ? "\"\"" : std::string(1, c);
    return out + "\"";
}

using Grid = std::vector<std::vector<std::string>>;

static std::string write_grid(Random& r, const Grid& grid, char delimiter)
{
    static const char* const kEnds[] = { "\n", "\r\n", "\r" };
    const char* const end = kEnds[pick(r, 3)];
    std::string out;
    for (size_t i = 0; i < grid.size(); i++) {
        size_t n = grid[i].size();
        while (n > 1 && grid[i][n - 1].empty() && !pick(r, 4))
            n--;
        for (size_t j = 0; j < n; j++)
            out += (j ? std::string(1, delimiter) : "") + write_cell(r, grid[i][j], delimiter);
        if (i + 1 < grid.size() || pick(r, 2))
            out += end;
        if (!pick(r, 40))
            out += end;
    }
    return out;
}

static std::string random_garbage(Random& r)
{
    static const char* const kPieces[] = { "a", "1", ".", ",", ";", ";", ";", "\"", "\"", "\n", "\n", "\r", " ", "0",
                                           "\xC3\xA9", "\"\"", ";\"", "\";", "\"\n" };
    std::string s;
    for (size_t n = pick(r, 400); n; n--)
        s += kPieces[pick(r, sizeof(kPieces) / sizeof(kPieces[0]))];
    return s;
}

static void make_pair(Random& r, std::string* a, std::string* b, char da, char db)
{
    if (!pick(r, 3)) {
        *a = random_garbage(r);
        *b = *a;
        for (size_t n = pick(r, 6); n && !b->empty(); n--)
            b->replace(pick(r, b->size()), pick(r, 4), random_garbage(r).substr(0, pick(r, 9)));
        Utf8Check check; // a cut character would change the encoding
        check.feed(b->data(), b->size());
        check.finish();
        if (check.bad)
            *b = random_garbage(r);
        return;
    }
    const size_t columns = 1 + pick(r, 6), rows = pick(r, 40);
    static const char* const kNames[] = { "id", "v", "w", "x", "y", "z", "v", "", " w" };
    Grid grid(1);
    for (size_t j = 0; j < columns; j++)
        grid[0].push_back(j || !pick(r, 9) ? kNames[pick(r, 9)] : "id");
    // One column often keeps one kind of number, as in real files.
    const char sign = pick(r, 2) ? '.' : ',';
    for (size_t i = 0; i < rows; i++) {
        std::vector<std::string> row;
        for (size_t j = 0; j < columns; j++) {
            if (!j)
                row.push_back(pick(r, 12) ? std::to_string(pick(r, 4) ? i : pick(r, 30)) : random_value(r));
            else if (j == 1 && pick(r, 5))
                row.push_back(std::to_string(pick(r, 3)) + sign + std::to_string(pick(r, 2000)));
            else
                row.push_back(random_value(r));
        }
        grid.push_back(row);
    }
    *a = write_grid(r, grid, da);
    for (size_t n = pick(r, 8); n && grid.size() > 1; n--) {
        const size_t i = 1 + pick(r, grid.size() - 1);
        switch (pick(r, 6)) {
        case 0: grid.erase(grid.begin() + static_cast<ptrdiff_t>(i)); break;
        case 1: grid.insert(grid.begin() + static_cast<ptrdiff_t>(i), grid[pick(r, grid.size())]); break;
        case 2: std::swap(grid[i], grid[1 + pick(r, grid.size() - 1)]); break;
        default: grid[i][pick(r, columns)] = random_value(r); break;
        }
    }
    if (!pick(r, 3)) {
        const size_t i = pick(r, columns), j = pick(r, columns);
        for (auto& row : grid)
            std::swap(row[i], row[j]);
    }
    if (!pick(r, 5)) {
        for (auto& row : grid)
            row.push_back(random_value(r));
    }
    *b = write_grid(r, grid, db);
}

static std::string encode(Random& r, const std::string& text, CsvOptions* options)
{
    switch (pick(r, 6)) {
    case 0: return "\xEF\xBB\xBF" + text;
    case 1: return utf16(text, false, true);
    case 2: return utf16(text, true, true);
    case 3: options->encoding = Encoding::Utf16Le; return utf16(text, false, false);
    case 4: options->encoding = Encoding::Windows1252; return windows1252(text);
    default: options->encoding = Encoding::Utf8; return text;
    }
}

// A workbook against another one or a CSV, from cells with known values.
static void make_sheets(Random& r, naive::Input* a, naive::Input* b)
{
    static const char* const kNames[] = { "id", "v", "w", "x", "y", "z", "v", "", " w" };
    const size_t columns = 1 + pick(r, 5), rows = pick(r, 14);
    std::vector<std::vector<naive::Cell>> grid(1);
    for (size_t j = 0; j < columns; j++)
        grid[0].push_back({ j || !pick(r, 9) ? kNames[pick(r, 9)] : "id" });
    for (size_t i = 0; i < rows; i++) {
        grid.push_back({});
        for (size_t j = 0; j < columns; j++) {
            if (j || !pick(r, 12))
                grid.back().push_back(random_cell(r));
            else
                grid.back().push_back({ std::to_string(pick(r, 4) ? i : pick(r, 30)), pick(r, 2) ? 'n' : 't' });
        }
    }
    const auto change = [&] {
        for (size_t n = pick(r, 6); n && grid.size() > 1; n--) {
            const size_t i = 1 + pick(r, grid.size() - 1);
            switch (pick(r, 6)) {
            case 0: grid.erase(grid.begin() + static_cast<ptrdiff_t>(i)); break;
            case 1: grid.insert(grid.begin() + static_cast<ptrdiff_t>(i), grid[pick(r, grid.size())]); break;
            case 2: std::swap(grid[i], grid[1 + pick(r, grid.size() - 1)]); break;
            default: grid[i][pick(r, columns)] = random_cell(r); break;
            }
        }
    };
    // How a program could write each value in a CSV, most times in the same way.
    const size_t date_way = pick(r, 6), sign = pick(r, 2);
    const auto as_text = [&](const naive::Cell& c) -> std::string {
        if (!pick(r, 8))
            return random_typed_text(r);
        const std::string& s = c.text;
        if (c.kind == 'b')
            return pick(r, 2) ? s : s == "TRUE" ? "VERDADERO" : "falso";
        if (c.kind == 'n') {
            std::string n = naive::plain_number(s);
            const size_t point = n.find('.');
            if (sign && point != std::string::npos)
                n[point] = ',';
            return n;
        }
        if (c.kind == 't' || s[2] == ':')
            return s;
        const std::string y = s.substr(0, 4), m = s.substr(5, 2), d = s.substr(8, 2), rest = s.substr(10);
        switch (date_way) {
        case 0: return s;
        case 1: return m + "/" + d + "/" + y + rest;
        case 2: return d + "-" + m + "-" + y.substr(2) + rest;
        case 3: return y.substr(2) + "/" + m + "/" + d + rest;
        default: return d + "/" + m + "/" + y + rest;
        }
    };
    const auto write = [&](naive::Input* f, bool is_sheet) {
        // The last rows without data are not there for a workbook.
        f->is_sheet = is_sheet;
        if (is_sheet) {
            f->sheet = grid;
            const auto empty = [](const std::vector<naive::Cell>& row) {
                for (const naive::Cell& c : row) {
                    if (!c.text.empty())
                        return false;
                }
                return true;
            };
            while (!f->sheet.empty() && empty(f->sheet.back()))
                f->sheet.pop_back();
            size_t widest = 0; // nor the last columns
            for (const auto& row : f->sheet) {
                for (size_t j = 0; j < row.size(); j++)
                    widest = !row[j].text.empty() && j >= widest ? j + 1 : widest;
            }
            for (auto& row : f->sheet)
                row.resize(widest);
            return;
        }
        Grid texts;
        for (size_t i = 0; i < grid.size(); i++) {
            texts.push_back({});
            for (const naive::Cell& c : grid[i])
                texts.back().push_back(i ? as_text(c) : c.text);
        }
        f->text = write_grid(r, texts, f->delimiter);
    };
    const size_t kinds = pick(r, 3); // both, or only one of them
    write(a, kinds != 1);
    change();
    write(b, kinds != 2);
}

static std::string sheet_bytes(Random& r, naive::Input& input)
{
    books::Book book;
    book.from_1904 = !pick(r, 4);
    for (const auto& row : input.sheet) { // some dates are before 1904
        for (const naive::Cell& c : row)
            book.from_1904 &= c.kind != 'd' || c.text[2] == ':' || c.text >= "1904-01-02";
    }
    book.sheets.resize(1 + pick(r, 2));
    const size_t at = pick(r, book.sheets.size());
    for (books::Sheet& sheet : book.sheets) {
        sheet.name = "Otra";
        sheet.state = "hidden";
    }
    book.sheets[at].name = "Ñ & <1>";
    book.sheets[at].state = "";
    book.sheets[at].cells = input.sheet;
    if (!pick(r, 12) && !input.sheet.empty()) {
        book.sheets[at].no_value = static_cast<int>(pick(r, input.sheet.size()));
        input.incomplete = true;
    }
    return books::write(r, book);
}

static bool same_as_naive(unsigned seed, bool sheets)
{
    Random r(seed);
    static const char kDelimiters[] = { ';', ',', '\t' };
    naive::Input a, b;
    a.delimiter = kDelimiters[pick(r, 3)];
    b.delimiter = pick(r, 2) ? a.delimiter : kDelimiters[pick(r, 3)];
    if (sheets)
        make_sheets(r, &a, &b);
    else
        make_pair(r, &a.text, &b.text, a.delimiter, b.delimiter);
    a.header = pick(r, 8) ? 1 : static_cast<int>(pick(r, 4));
    b.header = pick(r, 8) ? a.header : static_cast<int>(pick(r, 4));
    naive::Options options;
    options.key = { pick(r, 4) ? 0 : static_cast<int>(pick(r, 5)) };
    if (!pick(r, 5))
        options.key.push_back(static_cast<int>(pick(r, 5)));
    options.ignore_zeros = !pick(r, 6);
    options.ignore_spaces = !pick(r, 6);
    options.decimal = "\0.,"[pick(r, 3)];
    options.date = sheets ? "\0\0dmy"[pick(r, 5)] : '\0';

    const std::unique_ptr<Test> t(new Test);
    t->old_options.delimiter = a.delimiter;
    t->new_options.delimiter = b.delimiter;
    t->old_options.header = a.header;
    t->new_options.header = b.header;
    t->old_text = a.is_sheet ? sheet_bytes(r, a) : encode(r, a.text, &t->old_options);
    t->new_text = b.is_sheet ? sheet_bytes(r, b) : encode(r, b.text, &t->new_options);
    t->key = options.key;
    t->key_options.ignore_zeros = options.ignore_zeros;
    t->key_options.ignore_spaces = options.ignore_spaces;
    t->decimal = options.decimal;
    t->date = options.date;
    t->most = pick(r, 3) ? SIZE_MAX : 1 + pick(r, 100);
    t->run();

    // The first file that cannot be read gives the error.
    Status reading = Status::Ok;
    for (const naive::Input* f : { &a, &b }) {
        const size_t rows = f->is_sheet ? f->sheet.size() : naive::parse(f->text, f->delimiter).size();
        if (reading == Status::Ok)
            reading = !rows                                  ? Status::Empty
                      : static_cast<size_t>(f->header) > rows ? Status::NoHeaderRow
                                                              : Status::Ok;
    }
    std::string problem;
    if (reading != Status::Ok) {
        problem = t->status == reading ? "" : "should not be readable";
    } else {
        const naive::Output wanted = naive::compare(a, b, options);
        if (wanted.no_common) {
            problem = t->status == Status::NoCommonColumn ? "" : "should have no common columns";
        } else if (!wanted.ask.empty() || !wanted.ask_date.empty()) {
            std::set<std::string> ask, ask_date;
            for (const Question& q : t->result.ask)
                (q.about_dates ? ask_date : ask)
                    .insert(std::string(t->b.name(t->columns.pairs[q.pair].new_column)));
            problem = t->status == Status::NeedsAnswer && ask == wanted.ask && ask_date == wanted.ask_date
                          ? ""
                          : "should ask";
            for (const std::string& name : wanted.ask)
                problem += problem.empty() ? "" : " the sign of " + name;
            for (const std::string& name : wanted.ask_date)
                problem += problem.empty() ? "" : " the dates of " + name;
            problem += problem.empty() ? "" : ", not status " + std::to_string(static_cast<int>(t->status));
        } else if (t->status != Status::Ok) {
            problem = "status " + std::to_string(static_cast<int>(t->status));
        } else {
            const std::set<std::string> got = t->facts();
            for (const std::string& s : wanted.facts) {
                if (!got.count(s))
                    problem += "  only naive: " + s + "\n";
            }
            for (const std::string& s : got) {
                if (!wanted.facts.count(s))
                    problem += "  only real:  " + s + "\n";
            }
            const Outcome found = outcome(t->a, t->b, t->columns, t->result);
            const std::string name = found == Outcome::Equal       ? "equal"
                                     : found == Outcome::Different ? "different"
                                                                   : "incomplete";
            const bool damaged = t->a.open_quote != kNone || t->b.open_quote != kNone;
            if (name != (damaged && wanted.outcome == "equal" ? "incomplete" : wanted.outcome))
                problem += "the outcome is " + name + ", not " + wanted.outcome + "\n";
            const std::string json = t->json();
            if (!valid_json(json) || json.find("\"result\": \"" + name + "\"") == std::string::npos)
                problem += "invalid JSON";
            if (seed % 4 == 0)
                problem += export_problem(t.get());
        }
    }
    if (problem.empty())
        return true;
    for (const Pair& p : t->columns.pairs)
        printf("pair %u %u key %d points %d %d orders %d %d\n", p.old_column, p.new_column, p.is_key,
               static_cast<int>(p.old_format.point), static_cast<int>(p.new_format.point), p.old_format.orders,
               p.new_format.orders);
    printf("FAIL: seed %u%s\n%s\n", seed, sheets ? " of sheets" : "", problem.c_str());
    for (const naive::Input* f : { &a, &b }) {
        printf("--- %s (%c)\n%s\n", f == &a ? "old" : "new", f->delimiter, f->text.c_str());
        for (const auto& row : f->sheet) {
            for (const naive::Cell& c : row)
                printf("%c:%s | ", c.kind, c.text.c_str());
            printf("\n");
        }
    }
    return false;
}

// Any bytes at all: there must be an answer, without crashing.
static void any_bytes(unsigned seed)
{
    Random r(seed);
    const std::unique_ptr<Test> t(new Test);
    for (std::string* s : { &t->old_text, &t->new_text }) {
        const size_t n = pick(r, 3) ? pick(r, 600) : 4096 - 64 - pick(r, 8);
        const int kind = static_cast<int>(pick(r, 3));
        for (size_t i = 0; i < n; i++)
            *s += static_cast<char>(kind == 0 ? r() : kind == 1 ? ";,\"\n\r\x00\xFF\xFE\xD8\xDC"[pick(r, 10)] : "a;\n"[pick(r, 3)]);
        if (!pick(r, 4))
            s->insert(0, pick(r, 2) ? "\xFF\xFE" : "\xFE\xFF");
        if (!pick(r, 6))
            s->insert(0, "sep=");
    }
    t->run();
    if (t->status == Status::Ok && !valid_json(t->json())) {
        printf("FAIL: invalid JSON, any_bytes seed %u\n", seed);
        g_errors++;
    }
}

// ---- Workbooks ----

static void test_values()
{
    const auto number = [](const char* s) {
        char out[kMaxValue];
        return std::string(out, number_text(s, out));
    };
    CHECK_TEXT(number("1000"), "1000");
    CHECK_TEXT(number("0.30000000000000004"), "0.3");
    CHECK_TEXT(number("74218.50999999999"), "74218.51");
    CHECK_TEXT(number("999999999999999.9"), "1000000000000000");
    CHECK_TEXT(number("1.5E-3"), "0.0015");
    CHECK_TEXT(number("1e5"), "100000");
    CHECK_TEXT(number("-12.50"), "-12.5");
    CHECK_TEXT(number("-0"), "0");
    CHECK_TEXT(number("0.000"), "0");
    CHECK_TEXT(number("+7"), "7");
    CHECK_TEXT(number("007"), "7");
    CHECK_TEXT(number("1E-400"), "");
    CHECK_TEXT(number("1E99999999999"), "");
    CHECK_TEXT(number(""), "");
    CHECK_TEXT(number("-"), "");
    CHECK_TEXT(number("1,5"), "");
    CHECK_TEXT(number("1234567890123456781"), "1234567890123456781");
    CHECK_TEXT(number("1.2345678901234568E+18"), "1234567890123456800");
    CHECK_TEXT(number("1234567890123456.5"), "1234567890123456.5");
    CHECK_TEXT(number("123456789012345.67"), "123456789012346");
    CHECK_TEXT(number(("1" + std::string(299, '0')).c_str()), "1" + std::string(299, '0'));
    CHECK_TEXT(number(std::string(41, '7').c_str()), ""); // stays as a text
    CHECK_TEXT(number(("0." + std::string(999, '0')).c_str()), "");
    CHECK_TEXT(number("NaN"), "");
    CHECK(number("1.7976931348623157E+308").size() == 309);
    CHECK(number("-4.9406564584124654E-324").size() == 2 + 1 + 323 + 15);

    const auto date = [](const char* s, DateStyle style = DateStyle::Date, bool from_1904 = false) {
        char out[kMaxValue];
        return std::string(out, date_text(s, style, from_1904, out));
    };
    CHECK_TEXT(date("1"), "1900-01-01");
    CHECK_TEXT(date("59"), "1900-02-28");
    CHECK_TEXT(date("60"), "1900-02-29");
    CHECK_TEXT(date("61"), "1900-03-01");
    CHECK_TEXT(date("46380"), "2026-12-24");
    CHECK_TEXT(date("36585"), "2000-02-29");
    CHECK_TEXT(date("2958465"), "9999-12-31");
    CHECK_TEXT(date("2958466"), "");
    CHECK_TEXT(date("-1"), "");
    CHECK_TEXT(date("46380.4375"), "2026-12-24 10:30:00");
    CHECK_TEXT(date("46380.604166666664"), "2026-12-24 14:30:00");
    CHECK_TEXT(date("46380.99999999999"), "2026-12-25");
    CHECK_TEXT(date("0.5"), "1900-01-00 12:00:00");
    CHECK_TEXT(date("0", DateStyle::Date, true), "1904-01-01");
    CHECK_TEXT(date("44918", DateStyle::Date, true), "2026-12-24");
    CHECK_TEXT(date("0.4375", DateStyle::Time), "10:30:00");
    CHECK_TEXT(date("1.5", DateStyle::Elapsed), "36:00:00");
    CHECK_TEXT(date("0.00001157407407407"), "1900-01-00 00:00:01");
    CHECK_TEXT(date("1.4375", DateStyle::Time), "1900-01-01 10:30:00");
    CHECK_TEXT(date("1.4375", DateStyle::Time, true), "1904-01-02 10:30:00");

    CHECK(date_style("General") == DateStyle::None);
    CHECK(date_style("0.00") == DateStyle::None);
    CHECK(date_style("#,##0.00\\ \"days\"") == DateStyle::None);
    CHECK(date_style("[Red]0") == DateStyle::None);
    CHECK(date_style("_-* #,##0_-;-* #,##0_-;_-* \"-\"_-;_-@_-") == DateStyle::None);
    CHECK(date_style("0;dd") == DateStyle::None);
    CHECK(date_style("dd/mm/yyyy") == DateStyle::Date);
    CHECK(date_style("[$-340A]dddd, d \"de\" mmmm \"de\" yyyy;@") == DateStyle::Date);
    CHECK(date_style("mmm") == DateStyle::Date);
    CHECK(date_style("mm:ss") == DateStyle::Time);
    CHECK(date_style("h:mm AM/PM") == DateStyle::Time);
    CHECK(date_style("[hh]:mm") == DateStyle::Elapsed);
    CHECK(date_style("yyyy-mm-dd hh:mm") == DateStyle::Date);
    CHECK(date_style("\"open") == DateStyle::None && date_style("[open") == DateStyle::None);
    CHECK(date_style(14) == DateStyle::Date && date_style(22) == DateStyle::Date &&
          date_style(20) == DateStyle::Time && date_style(46) == DateStyle::Elapsed &&
          date_style(9) == DateStyle::None && date_style(49) == DateStyle::None);
    CHECK(date_style(27) == DateStyle::Date && date_style(36) == DateStyle::Date &&
          date_style(58) == DateStyle::Date && date_style(45) == DateStyle::Time &&
          date_style(47) == DateStyle::Time && date_style(26) == DateStyle::None &&
          date_style(37) == DateStyle::None && date_style(59) == DateStyle::None);

    CHECK(date_orders("24/12/2026") == kDayFirst && date_orders("12/24/2026") == kMonthFirst);
    CHECK(date_orders("01/02/2026") == (kDayFirst | kMonthFirst));
    CHECK(date_orders("2026-12-24") == 0 && date_orders("10:30") == 0 && date_orders("hola") == 0);
    CHECK(date_orders("01/01/2026") == (kDayFirst | kMonthFirst)); // the same, but not year first
}

static const std::string kMain = "xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\"";

static std::string sheet_xml(const std::string& rows, const std::string& before = "")
{
    return "<worksheet " + kMain + ">" + before + "<sheetData>" + rows + "</sheetData></worksheet>";
}

// Its parts, to change some of them before writing it.
static std::vector<books::Part> book_parts(const std::string& xml)
{
    Random r(1);
    books::Book book;
    book.plain = true;
    book.sheets.push_back({ "Hoja1", "", { { { "text" }, { "1", 'n' } } }, xml });
    return books::parts(r, book);
}

static std::string* part(std::vector<books::Part>* parts, const std::string& name)
{
    for (books::Part& p : *parts) {
        if (p.name == name)
            return &p.data;
    }
    parts->push_back({ name, "" });
    return &parts->back().data;
}

static std::string zipped(const std::vector<books::Part>& parts)
{
    Random r(1);
    return books::zip(r, parts);
}

static std::string one_sheet(const std::string& xml) { return zipped(book_parts(xml)); }

static void replace(std::string* s, const std::string& from, const std::string& to)
{
    const size_t at = s->find(from);
    if (at == std::string::npos)
        check(false, ("missing " + from).c_str(), __LINE__);
    else
        s->replace(at, from.size(), to);
}

static std::string cells_of(const std::string& bytes, const std::string& sheet, Table* table, const char* separators)
{
    Table other;
    Table& t = table ? *table : other;
    CsvOptions options;
    options.header = 0;
    const Status status = load(bytes, options, &t, {}, SIZE_MAX, sheet);
    if (status != Status::Ok)
        return "status " + std::to_string(static_cast<int>(status));
    std::string out;
    std::vector<Cell> cells(t.columns.size());
    for (u32 row = 0; row < t.rows; row++) {
        const u32 n = split_row(t, row, cells.data(), static_cast<u32>(cells.size()));
        if (row)
            out += separators[1];
        for (u32 i = 0; i < n; i++) {
            static const char* const kKinds[] = { "", "n:", "d:", "b:" };
            if (i)
                out += separators[0];
            out += std::string(kKinds[static_cast<int>(cells[i].kind)]) +
                   std::string(cells[i].text, cells[i].size);
        }
    }
    return out;
}

static std::string status_text(Status status) { return "status " + std::to_string(static_cast<int>(status)); }

static void test_sheets()
{
    const auto rows = [](const std::string& xml) { return cells_of(one_sheet(sheet_xml(xml))); };
    // Kinds of cells.
    CHECK_TEXT(rows("<row r=\"1\"><c r=\"A1\"><v>1</v></c><c r=\"C1\" t=\"b\"><v>1</v></c><c r=\"D1\" t=\"e\"><v>#N/A</v></c>"
                    "<c r=\"E1\" t=\"str\"><f>1</f><v>x</v></c><c r=\"F1\" t=\"d\"><v>2026-12-24T10:30:00</v></c></row>"),
               "n:1||b:TRUE|#N/A|x|d:2026-12-24 10:30:00");
    CHECK_TEXT(rows("<row><c><v>1</v></c><c/><c t=\"inlineStr\"><is><t>a &amp; b&#10;c&#xE9;</t></is></c></row><row/><row><c><v>2</v></c></row>"),
               "n:1||a & b\nc\xC3\xA9//n:2");
    CHECK_TEXT(rows("<row r=\"2\"><c r=\"B2\" t=\"inlineStr\"><is><r><rPr><b/></rPr><t>one</t></r><r><t> two</t></r>"
                    "<rPh sb=\"0\" eb=\"1\"><t>no</t></rPh></is></c></row><row r=\"9\"><c r=\"A9\" s=\"1\"/></row>"),
               "/|one two");
    CHECK_TEXT(rows("<row><c t=\"inlineStr\"><is><t>_x0041__x005F_x0041_ _x00e9_ _xZZZZ_</t></is></c></row>"),
               "A_x0041_ \xC3\xA9 _xZZZZ_");
    CHECK_TEXT(rows("<row><c t=\"inlineStr\"><is><t><![CDATA[<a>&amp;]]>&lt;</t></is></c><!-- <c/> --><?x y?></row>"),
               "<a>&amp;<");
    CHECK_TEXT(rows("<row><c><v>abc</v></c><c><v> 5 </v></c><c t=\"b\"><v>0</v></c></row>"), "abc|n:5|b:FALSE");
    CHECK_TEXT(rows("<row><c t=\"b\"><v>true</v></c><c t=\"b\"><v>false</v></c><c t=\"b\"><v>TRUE</v></c><c t=\"b\"><v>2</v></c></row>"),
               "b:TRUE|b:FALSE|TRUE|2");
    CHECK_TEXT(rows("<row><c t=\"inlineStr\"><is><t>a\r\nb\rc\n</t></is></c></row>"), "a\nb\nc\n");
    // Styles: 1 is a built-in date, 2 one with time, 3 a time, 4 a number and 5 more than a day.
    CHECK_TEXT(rows("<row><c s=\"1\"><v>46380</v></c><c s=\"2\"><v>46380.4375</v></c><c s=\"3\"><v>0.4375</v></c>"
                    "<c s=\"4\"><v>46380</v></c><c s=\"5\"><v>1.5</v></c><c s=\"99\"><v>1</v></c><c s=\"1\"><v>-3</v></c></row>"),
               "d:2026-12-24|d:2026-12-24 10:30:00|d:10:30:00|n:46380|d:36:00:00|n:1|n:-3");
    // Order, limits and indexes.
    CHECK_TEXT(rows("<row r=\"2\"/><row r=\"2\"><c><v>1</v></c></row>"), status_text(Status::Damaged));
    CHECK_TEXT(rows("<row><c r=\"B1\"><v>1</v></c><c r=\"A1\"><v>1</v></c></row>"), status_text(Status::Damaged));
    CHECK_TEXT(rows("<row><c r=\"1\"><v>1</v></c></row>"), status_text(Status::Damaged));
    CHECK_TEXT(rows("<row r=\"0\"><c><v>1</v></c></row>"), status_text(Status::Damaged));
    CHECK_TEXT(rows("<row r=\"2\"><c r=\"A7\"><v>1</v></c></row>"), status_text(Status::Damaged));
    CHECK_TEXT(rows("<row><c r=\"A5\"><v>1</v></c></row>"), status_text(Status::Damaged));
    CHECK_TEXT(rows("<row r=\"1048577\"><c><v>1</v></c></row>"), status_text(Status::TooManyRows));
    CHECK_TEXT(rows("<row><c r=\"XFE1\"><v>1</v></c></row>"), status_text(Status::TooManyColumns));
    CHECK(rows("<row><c r=\"XFD1\"><v>1</v></c></row>").size() == 16383 + 3);
    CHECK_TEXT(rows("<row><c t=\"s\"><v>0</v></c></row>"), status_text(Status::Damaged));
    CHECK_TEXT(rows(""), status_text(Status::Empty));
    CHECK_TEXT(rows("<row r=\"5\"><c r=\"A5\" s=\"1\"/></row>"), status_text(Status::Empty));
    // XML that is not accepted.
    CHECK_TEXT(rows("<row><c><v>1</v></row>"), status_text(Status::Damaged));
    CHECK_TEXT(rows("<row><c><v>1</v></c>"), status_text(Status::Damaged));
    CHECK_TEXT(rows("<row a=\"1><c><v>1</v></c></row>"), status_text(Status::Damaged));
    CHECK_TEXT(rows("<row><c><v>1</v></c><row><c><v>2</v></c></row>"), status_text(Status::Damaged));
    CHECK_TEXT(cells_of(one_sheet("<!DOCTYPE a [<!ENTITY b \"c\">]>" + sheet_xml("<row><c><v>1</v></c></row>"))),
               status_text(Status::Damaged));
    CHECK_TEXT(cells_of(one_sheet("<other/>")), status_text(Status::Damaged));
    std::string deep, close;
    for (int i = 0; i < 70; i++) {
        deep += "<a>";
        close += "</a>";
    }
    CHECK_TEXT(rows(deep + close), status_text(Status::TooManyLevels));
    CHECK_TEXT(rows("<row><c><v>1</v></c>" + deep.substr(0, 180) + close.substr(0, 240) + "</row>"), "n:1");

    // What it must tell.
    Table t;
    cells_of(one_sheet(sheet_xml("<row r=\"1\"><c r=\"A1\"><v>1</v></c></row><row r=\"3\"><c r=\"AB3\"><f>A1</f></c><c r=\"AC3\"><f>A1</f><v></v></c>"
                            "<c r=\"AD3\" t=\"str\"><f>A1</f><v></v></c><c r=\"AE3\"><f>A1</f><v>2</v></c></row>")), "", &t);
    CHECK(t.without_value.count == 2 && t.without_value.row == 3 && t.without_value.column == 28 && !t.maybe_old.count);
    std::vector<books::Part> parts = book_parts(sheet_xml("<row><c><v>1</v></c><c><f>A1</f><v>0</v></c></row>"));
    replace(part(&parts, "xl/workbook.xml"), "calcId=\"1\"", "calcId=\"1\" fullCalcOnLoad=\"1\"");
    Table old;
    CHECK_TEXT(cells_of(zipped(parts), "", &old), "n:1|n:0");
    CHECK(old.maybe_old.count == 1 && old.maybe_old.row == 1 && old.maybe_old.column == 2);
    // The ways to say that a formula has an old value.
    const std::string formulas = "<row><c><f>A1</f><v>0</v></c><c><f>A1</f><v>0.0</v></c></row>";
    const auto old_values = [&](const std::string& calculation, const std::string& cells) {
        std::vector<books::Part> p = book_parts(sheet_xml(cells));
        replace(part(&p, "xl/workbook.xml"), "<calcPr calcId=\"1\"/>", calculation);
        Table found;
        cells_of(zipped(p), "", &found);
        return found.maybe_old.count;
    };
    CHECK(old_values("<calcPr calcId=\"1\"/>", formulas) == 0);
    CHECK(old_values("<calcPr calcId=\"1\" fullCalcOnLoad=\"true\"/>", formulas) == 2);
    CHECK(old_values("<calcPr calcId=\"1\" calcMode=\"manual\" calcCompleted=\"0\"/>", formulas) == 2);
    CHECK(old_values("<calcPr calcId=\"1\" calcCompleted=\"1\"/>", formulas) == 0);
    // What Apache POI leaves when it does not calculate, with or without a template made in Excel.
    const std::string zeros = "<row><c><f>A1</f><v>0.0</v></c><c><f>A1</f><v>0.0</v></c></row>";
    CHECK(old_values("", zeros) == 2 && old_values("<calcPr calcId=\"1\"/>", zeros) == 2);
    CHECK(old_values("", formulas) == 0); // the others write 0
    CHECK(old_values("", "<row><c><f>A1</f><v>0.0</v></c><c><f>A1</f><v>3.0</v></c></row>") == 0);
    CHECK(old_values("", "<row><c><v>0</v></c></row>") == 0);
    // Images and new errors have what matters in other part.
    Table apart;
    CHECK_TEXT(cells_of(one_sheet(sheet_xml("<row><c t=\"e\"><v>#VALUE!</v></c><c t=\"e\" vm=\"1\"><v>#VALUE!</v></c>"
                                            "<c vm=\"1\"><v>5</v></c></row>")), "", &apart), "#VALUE!|#VALUE!|n:5");
    CHECK(apart.kept_apart.count == 1 && apart.kept_apart.row == 1 && apart.kept_apart.column == 2);
    Table hidden;
    cells_of(one_sheet(sheet_xml("<row hidden=\"1\"><c><v>1</v></c><c/><c><v>2</v></c></row><row hidden=\"1\"/><row hidden=\"0\"><c><v>1</v></c></row>",
                            "<cols><col min=\"1\" max=\"1\"/><col min=\"2\" max=\"16384\" hidden=\"1\"/></cols>")), "", &hidden);
    CHECK(hidden.hidden_rows == 1 && hidden.hidden_columns == 2);
    Table bad;
    cells_of(one_sheet(sheet_xml("<row><c t=\"inlineStr\"><is><t>a&no;b\xFF</t></is></c></row>")), "", &bad);
    CHECK(bad.bad_text == 2);

    // Which sheet.
    Random r(5);
    books::Book several;
    several.plain = true;
    several.sheets = { { "Oculta", "hidden", { { { "a" } } }, "" }, { "Ventas", "", { { { "b" } } }, "" }, { "Más", "", { { { "c" } } }, "" } };
    const std::string three = books::write(r, several);
    Table chosen;
    CHECK_TEXT(cells_of(three, "", &chosen), "b");
    CHECK(chosen.other_sheets == 2 && std::string(chosen.sheet.data(), chosen.sheet.size()) == "Ventas");
    CHECK_TEXT(cells_of(three, "Más"), "c");
    CHECK_TEXT(cells_of(three, "oculta"), "a");
    CHECK_TEXT(cells_of(three, "Otra"), status_text(Status::SheetNotFound));
    several.sheets.resize(1);
    CHECK_TEXT(cells_of(books::write(r, several)), "a");

    // Characters that cannot be read, in the shared texts.
    std::vector<books::Part> shared = book_parts("");
    replace(part(&shared, "xl/sharedStrings.xml"), "text", "te&no;xt");
    Table with_bad;
    CHECK_TEXT(cells_of(zipped(shared), "", &with_bad), "te&no;xt|n:1");
    CHECK(with_bad.bad_text == 1);

    // Both ways of counting the days.
    books::Book dates;
    dates.sheets = { { "Hoja1", "", { { { "2026-12-24", 'd' }, { "10:30:00", 'd' } } }, "" } };
    CHECK_TEXT(cells_of(books::write(r, dates)), "d:2026-12-24|d:10:30:00");
    dates.from_1904 = true;
    CHECK_TEXT(cells_of(books::write(r, dates)), "d:2026-12-24|d:10:30:00");
    parts = books::parts(r, dates);
    for (books::Part& p : parts) {
        const size_t at = p.data.find("date1904=\"1\"");
        if (at != std::string::npos)
            p.data.replace(at, 12, "date1904=\"true\"");
    }
    CHECK_TEXT(cells_of(zipped(parts)), "d:2026-12-24|d:10:30:00");
}

static void test_packages()
{
    const std::string one = sheet_xml("<row><c><v>1</v></c></row>");
    const auto changed = [&](const std::string& name, const std::string& from, const std::string& to) {
        std::vector<books::Part> parts = book_parts(one);
        replace(part(&parts, name), from, to);
        return cells_of(zipped(parts));
    };
    CHECK_TEXT(cells_of(one_sheet(one)), "n:1");
    CHECK_TEXT(changed("xl/_rels/workbook.xml.rels", "/worksheet\"", "/chartsheet\""), status_text(Status::NoSheet));
    CHECK_TEXT(changed("xl/_rels/workbook.xml.rels", "rId1", "rId9"), status_text(Status::Damaged));
    CHECK_TEXT(changed("xl/_rels/workbook.xml.rels", "worksheets/sheet1", "./x/../worksheets/SHEET1"), "n:1");
    CHECK_TEXT(changed("xl/_rels/workbook.xml.rels", "worksheets/sheet1", "worksheets/sheet7"), status_text(Status::Damaged));
    CHECK_TEXT(changed("_rels/.rels", "workbook.xml", "workbook.bin"), status_text(Status::BinaryWorkbook));
    CHECK_TEXT(changed("xl/worksheets/sheet1.xml", "encoding=\"UTF-8\"", "encoding='utf-8'"), "n:1");
    CHECK_TEXT(changed("xl/worksheets/sheet1.xml", "encoding=\"UTF-8\"", "encoding=\"ISO-8859-1\""),
               status_text(Status::BadXmlEncoding));
    for (const char* const cut : { "encoding", "encoding=", "encoding=\"", "encoding=\"U", "encoding=UTF-8" })
        CHECK_TEXT(changed("xl/worksheets/sheet1.xml", "encoding=\"UTF-8\" standalone=\"yes\"", cut),
                   status_text(Status::BadXmlEncoding));
    CHECK_TEXT(changed("xl/worksheets/sheet1.xml", "<?xml", "\xEF\xBB\xBF<?xml"), "n:1");
    std::vector<books::Part> parts = book_parts(one);
    std::string* const sheet = part(&parts, "xl/worksheets/sheet1.xml");
    *sheet = utf16(*sheet, false, true);
    CHECK_TEXT(cells_of(zipped(parts)), status_text(Status::BadXmlEncoding));
    // Without any of the files that are not needed.
    parts = book_parts(one);
    std::vector<books::Part> few;
    for (const books::Part& p : parts) {
        if (p.name != "_rels/.rels" && p.name != "[Content_Types].xml")
            few.push_back(p);
    }
    CHECK_TEXT(cells_of(zipped(few)), "n:1");

    // ZIP.
    Random r(3);
    books::ZipOptions options;
    options.stored = true;
    std::string z = books::zip(r, parts, options);
    CHECK_TEXT(cells_of(z), "n:1");
    CHECK_TEXT(cells_of(z + std::string(100, 'x')), "n:1"); // something after the end
    for (const size_t cut : { size_t(1), size_t(21), size_t(22), size_t(60), z.size() / 2, z.size() - 3 })
        CHECK_TEXT(cells_of(z.substr(0, z.size() - cut)), status_text(Status::Damaged));
    std::string damaged = z;
    replace(&damaged, "<v>1</v>", "<v>2</v>"); // does not match its check sum
    CHECK_TEXT(cells_of(damaged), status_text(Status::Damaged));
    // What is wrong after the last row, in a sheet that is read in several pieces.
    std::vector<books::Part> longer = parts;
    replace(part(&longer, "xl/worksheets/sheet1.xml"), "</sheetData>", "</sheetData><!--" + std::string(600000, 'x') + "-->");
    options.stored = true;
    std::string after = books::zip(r, longer, options);
    CHECK_TEXT(cells_of(after), "n:1");
    replace(&after, "xx-->", "xy-->");
    CHECK_TEXT(cells_of(after), status_text(Status::Damaged));

    options.zip64 = true;
    options.comment = "PK\x05\x06 hello";
    CHECK_TEXT(cells_of(books::zip(r, parts, options)), "n:1");
    std::vector<books::Part> repeated = parts;
    repeated.push_back({ "XL/workbook.xml", "x" });
    CHECK_TEXT(cells_of(zipped(repeated)), status_text(Status::Damaged));
    std::vector<books::Part> many = parts;
    for (int i = 0; i < 9994; i++)
        many.push_back({ "f" + std::to_string(i), "" });
    CHECK_TEXT(cells_of(zipped(many)), "n:1");
    many.push_back({ "last", "" });
    CHECK_TEXT(cells_of(zipped(many)), status_text(Status::TooManyFiles));

    // What the list of files says: overlapped, encrypted, larger than it is, or too large.
    const auto listed = [&](size_t field, const std::string& value) {
        std::string s = books::zip(r, parts, { true, false, "" });
        size_t at = s.find("PK\x01\x02");
        while (s.compare(at + 46, 24, "xl/worksheets/sheet1.xml"))
            at = s.find("PK\x01\x02", at + 1);
        const size_t second = s.find("PK\x01\x02", at + 1);
        s.replace(at + field, 4, value.empty() ? s.substr(second + 42, 4) : value + s.substr(at + field + value.size(), 4 - value.size()));
        return cells_of(s);
    };
    CHECK_TEXT(listed(42, ""), status_text(Status::Damaged)); // where the next one is
    CHECK_TEXT(listed(8, std::string("\1\0", 2)), status_text(Status::Damaged));
    CHECK_TEXT(listed(10, std::string("\x0C\0", 2)), status_text(Status::Damaged));
    CHECK_TEXT(listed(20, "\xF0\xFF\xFF\x7F"), status_text(Status::Damaged));
    CHECK_TEXT(listed(24, "\x01"), status_text(Status::Damaged));
    Table t;
    std::string big = books::zip(r, parts, { true, true, "" });
    const size_t strings = big.rfind("sheet1.xml"); // in the extra field: 8 bytes for the size
    big.replace(strings + 10 + 4, 8, std::string("\1\0\0\0\1\0\0\0", 8));
    CHECK_TEXT(cells_of(big), status_text(Status::ContentTooBig));

    // A few KB that would be 1 MB in each of its cells.
    std::vector<books::Part> bomb = book_parts("x");
    std::string cells;
    for (int i = 0; i < 5000; i++)
        cells += "<row><c t=\"s\"><v>0</v></c></row>";
    *part(&bomb, "xl/worksheets/sheet1.xml") = sheet_xml(cells);
    *part(&bomb, "xl/sharedStrings.xml") = "<sst><si><t>" + std::string(1 << 20, 'a') + "</t></si></sst>";
    replace(part(&bomb, "xl/_rels/workbook.xml.rels"), "<Relationship ",
            "<Relationship Id=\"q\" Type=\"/sharedStrings\" Target=\"sharedStrings.xml\"/><Relationship ");
    CHECK_TEXT(cells_of(books::zip(r, bomb, { true, false, "" })), status_text(Status::TextTooBig));

    // Files made to keep the program busy, or to use all the memory.
    const auto with = [&](const std::string& name, const std::string& from, const std::string& to) {
        std::vector<books::Part> hostile = book_parts(one);
        replace(part(&hostile, name), from, to);
        return zipped(hostile);
    };
    std::string charts;
    for (u32 i = 0; i <= kMaxZipEntries; i++)
        charts += "<sheet r:id=\"s3\"/>"; // the theme
    CHECK_TEXT(cells_of(with("xl/workbook.xml", "</sheets>", charts + "</sheets>")), status_text(Status::TooManyFiles));
    CHECK_TEXT(cells_of(with("xl/styles.xml", "<cellXfs", "<numFmts/><cellXfs")), status_text(Status::Damaged));
    std::string formats;
    for (int i = 0; i < 1 << 20; i++)
        formats += "<a/>";
    CHECK_TEXT(cells_of(with("xl/styles.xml", "</numFmts>", formats + "</numFmts>")), status_text(Status::Damaged));
    std::string wide;
    for (int i = 0; i < 66000; i++)
        wide += "<row><c r=\"XFD" + std::to_string(i + 1) + "\"><v>1</v></c></row>";
    CHECK_TEXT(cells_of(one_sheet(sheet_xml(wide))), status_text(Status::TextTooBig));
    Table columns;
    std::string lists;
    for (int i = 0; i < 20000; i++)
        lists += "<cols><col min=\"1\" max=\"1\" hidden=\"1\"/></cols>";
    CHECK_TEXT(cells_of(one_sheet(sheet_xml("<row><c><v>1</v></c></row>", lists)), "", &columns), "n:1");
    CHECK(columns.hidden_columns == 1);

    // Blocks that write nothing: it returns from time to time, to be stopped.
    std::string empty;
    for (int i = 0; i < 4000; i++)
        empty += std::string("\x02\x08\x20\x80\x00", 5); // four blocks with the fixed codes
    empty += std::string("\x03\x00", 2) + std::string(kPad, '\0');
    static Inflater inflater;
    char out[Inflater::kSlack + 16];
    size_t n = 1, calls = 0;
    bool ok = true;
    inflater.start(empty.data(), empty.size() - kPad);
    for (; ok && !inflater.done() && calls < 10; calls++)
        ok = inflater.run(out, sizeof(out), &n);
    CHECK(ok && inflater.done() && n == 0 && calls == 4);
}

// The rules between a workbook and a CSV, one cell against another.
static void test_mixed()
{
    const auto cells = [](const naive::Cell& a, const std::string& b, char date = 0, char decimal = 0) {
        Random r(1);
        books::Book book;
        book.plain = true;
        book.sheets.push_back({ "Hoja1", "", { { { "id" }, { "v" } }, { { "1", 'n' }, a } }, "" });
        Test t;
        t.date = date;
        t.decimal = decimal;
        t.old_text = books::write(r, book);
        t.new_text = "id\tv\n1\t" + b + "\n";
        const std::string s = t.facts_line();
        return s == "equal 2 2"                  ? std::string("same")
               : s == "equal 2 2, format only 1" ? "value"
               : s == "changed 2 2 1"            ? "different"
               : t.status == Status::NeedsAnswer ? (t.result.ask[0].about_dates ? "ask date" : "ask sign")
                                                 : s;
    };
    CHECK_TEXT(cells({ "0.30000000000000004", 'n' }, "0.3"), "same");
    CHECK_TEXT(cells({ "0.30000000000000004", 'n' }, "0,30"), "value");
    CHECK_TEXT(cells({ "0.3", 'n' }, "0.30000000000000004"), "value");
    CHECK_TEXT(cells({ "0.3", 'n' }, "0.31"), "different");
    CHECK_TEXT(cells({ "7", 'n' }, "007"), "different");
    CHECK_TEXT(cells({ "100000", 'n' }, "1E5"), "different");
    CHECK_TEXT(cells({ "1E5", 'n' }, "100.000,0"), "value");
    CHECK_TEXT(cells({ "0.15", 'n' }, "15%"), "different");
    CHECK_TEXT(cells({ "1000", 'n' }, "$1.000"), "different");
    CHECK_TEXT(cells({ "123456789012345678", 'n' }, "123456789012346000"), "different");
    CHECK_TEXT(cells({ "123456789012345678", 'n' }, "123456789012345678"), "same");
    CHECK_TEXT(cells({ "123456789012345678", 'n' }, "123456789012345679"), "different");
    CHECK_TEXT(cells({ "1234", 'n' }, "1.234"), "ask sign");
    CHECK_TEXT(cells({ "1234", 'n' }, "1.234", 0, ','), "value");
    CHECK_TEXT(cells({ "1234", 'n' }, "1.234", 0, '.'), "different");
    CHECK_TEXT(cells({ "1.234", 'n' }, "1.234"), "ask sign");
    CHECK_TEXT(cells({ "TRUE", 'b' }, "TRUE"), "same");
    CHECK_TEXT(cells({ "TRUE", 'b' }, "Verdadero"), "value");
    CHECK_TEXT(cells({ "FALSE", 'b' }, "FALSO"), "value");
    CHECK_TEXT(cells({ "FALSE", 'b' }, "TRUE"), "different");
    CHECK_TEXT(cells({ "TRUE", 'b' }, "1"), "different");
    CHECK_TEXT(cells({ "TRUE" }, "VERDADERO"), "different"); // here it is a text
    CHECK_TEXT(cells({ "#N/A" }, "#N/A"), "same");
    CHECK_TEXT(cells({ "2026-12-24", 'd' }, "2026-12-24"), "same");
    CHECK_TEXT(cells({ "2026-12-24", 'd' }, "24/12/2026"), "value");
    CHECK_TEXT(cells({ "2026-12-24", 'd' }, "12-24-2026"), "value");
    CHECK_TEXT(cells({ "2026-12-24", 'd' }, "24/12/2026 0:00:00"), "value");
    CHECK_TEXT(cells({ "2026-12-24", 'd' }, "25/12/2026"), "different");
    CHECK_TEXT(cells({ "2026-02-01", 'd' }, "01/02/2026"), "ask date");
    CHECK_TEXT(cells({ "2026-02-01", 'd' }, "01/02/2026", 'd'), "value");
    CHECK_TEXT(cells({ "2026-02-01", 'd' }, "01/02/2026", 'm'), "different");
    CHECK_TEXT(cells({ "2026-02-02", 'd' }, "02/02/2026"), "value");
    CHECK_TEXT(cells({ "2026-02-05", 'd' }, "03/04/2026"), "different"); // in any order
    CHECK_TEXT(cells({ "2026-02-01 14:30:00", 'd' }, "2026-02-01 2:30 p. m."), "value");
    CHECK_TEXT(cells({ "14:30:00", 'd' }, "14:30"), "value");
    CHECK_TEXT(cells({ "14:30:00", 'd' }, "2:30\xE2\x80\xAF" "PM"), "value");
    CHECK_TEXT(cells({ "14:30:00", 'd' }, "2:30\xC2\xA0p.\xC2\xA0m."), "value");
    for (const char* const other : { "\xE2\x80\xA0", "\xC2\xAF", "\xE2\x80", "\xAF", "x" }) // almost those spaces
        CHECK_TEXT(cells({ "14:30:00", 'd' }, std::string("2:30 PM") + other), "different");
    CHECK_TEXT(cells({ "00:30:00", 'd' }, "12:30 AM"), "value");
    CHECK_TEXT(cells({ "12:30:00", 'd' }, "12:30 AM"), "different");
    CHECK_TEXT(cells({ "12:30:00", 'd' }, "12:30 PM"), "value");
    CHECK_TEXT(cells({ "10:30:00.250", 'd' }, "10:30:00.25"), "value");
    CHECK_TEXT(cells({ "10:30:00.250", 'd' }, "10:30:00"), "different");
    CHECK_TEXT(cells({ "10:30:00", 'd' }, "10:30:00.250"), "different");
    CHECK_TEXT(cells({ "1900-01-00", 'd' }, "1900-01-00"), "same");
    CHECK_TEXT(cells({ "2029-01-01", 'd' }, "01/01/29", 'd'), "value");
    CHECK_TEXT(cells({ "1930-01-01", 'd' }, "01/01/30", 'd'), "value");
    CHECK_TEXT(cells({ "a\n" }, "a"), "different");
    CHECK_TEXT(cells({ "2026-12-24", 'd' }, "46380"), "different");

    // Another row says the order of the column.
    Random r(1);
    books::Book book;
    book.plain = true;
    book.sheets.push_back({ "Hoja1", "", { { { "id" }, { "v" } }, { { "1" }, { "2026-02-01", 'd' } }, { { "2" }, { "2026-12-24", 'd' } } }, "" });
    CHECK_TEXT(diff(books::write(r, book), "id;v\n1;01/02/2026\n2;24/12/2026\n"), "equal 2 2, equal 3 3, format only 2");
    CHECK_TEXT(diff(books::write(r, book), "id;v\n1;01/02/2026\n2;12/24/2026\n"), "changed 2 2 1, equal 3 3, format only 1");
    CHECK_TEXT(diff(books::write(r, book), "id;v\n1;01/02/2026\n2;12/24/2026\n3;24/12/2026\n"),
               "added 4, changed 2 2 1, equal 3 3, format only 1");

    // The result says the sheet, and what could not be compared.
    Test t;
    t.old_text = one_sheet(sheet_xml("<row><c t=\"inlineStr\"><is><t>id</t></is></c><c t=\"inlineStr\"><is><t>v</t></is></c></row>"
                                  "<row><c><v>1</v></c><c><f>A1</f></c></row>"));
    t.new_text = "id;v\n1;\n";
    CHECK(t.run() == Status::Ok && outcome(t.a, t.b, t.columns, t.result) == Outcome::Incomplete);
    const std::string s = t.json();
    CHECK(valid_json(s) && s.find("\"sheet\": \"Hoja1\"") != std::string::npos);
    CHECK(s.find("{\"code\": \"formula_without_value\", \"file\": \"old\", \"count\": 1, \"cell\": \"B2\"}") != std::string::npos);
    // Long numbers are not mixed up when they are the key, nor in a cell.
    const auto one_row = [](const std::string& id, const std::string& v) {
        return one_sheet(sheet_xml("<row><c t=\"inlineStr\"><is><t>id</t></is></c><c t=\"inlineStr\"><is><t>v</t></is></c></row><row><c><v>" +
                                   id + "</v></c><c><v>" + v + "</v></c></row>"));
    };
    CHECK_TEXT(diff(one_row("9007199254740001", "1"), one_row("9007199254740004", "1")), "added 2, removed 2");
    CHECK_TEXT(diff(one_row("1", "1234567890123456781"), one_row("1", "1234567890123456999")), "changed 2 2 1");
    CHECK_TEXT(diff(one_row("1234567890123456", "1"), "id;v\n1234567890123456;1\n"), "equal 2 2");
    CHECK_TEXT(diff(one_row("1", "0.30000000000000004"), one_row("1", "0.3")), "equal 2 2");

    // Everything that a workbook adds to the result, in either file.
    std::vector<books::Part> full = book_parts(sheet_xml(
        "<row hidden=\"1\"><c t=\"inlineStr\"><is><t>id</t></is></c><c t=\"inlineStr\"><is><t>v</t></is></c></row>"
        "<row><c><v>1</v></c><c t=\"e\" vm=\"1\"><f>A1</f><v>#VALUE!</v></c></row>",
        "<cols><col min=\"2\" max=\"2\" hidden=\"1\"/></cols>"));
    replace(part(&full, "xl/workbook.xml"), "calcId=\"1\"", "calcCompleted=\"0\"");
    replace(part(&full, "xl/workbook.xml"), "</sheets>", "<sheet name=\"b\" sheetId=\"2\" r:id=\"rId1\"/></sheets>");
    Test all;
    all.old_text = all.new_text = zipped(full);
    CHECK(all.run() == Status::Ok && outcome(all.a, all.b, all.columns, all.result) == Outcome::Incomplete);
    const std::string told = all.json();
    for (const char* const file : { "old", "new" }) {
        for (const char* const what : { "formula_not_calculated", "cell_not_compared" })
            CHECK(told.find(std::string("{\"code\": \"") + what + "\", \"file\": \"" + file + "\", \"count\": 1, \"cell\": \"B2\"}") != std::string::npos);
        for (const char* const what : { "hidden_rows", "hidden_columns", "other_sheets" })
            CHECK(told.find(std::string("{\"code\": \"") + what + "\", \"file\": \"" + file + "\", \"count\": 1}") != std::string::npos);
    }
    // Each of them is enough to not say that they are equal.
    const auto alone = [&](const std::string& cell, const std::string& calculation) {
        std::vector<books::Part> parts = book_parts(sheet_xml("<row><c><v>5</v></c></row><row><c><v>1</v></c></row><row>" + cell + "</row>"));
        replace(part(&parts, "xl/workbook.xml"), "calcId=\"1\"", calculation);
        Test one;
        one.old_text = one.new_text = zipped(parts);
        return one.run() == Status::Ok ? outcome(one.a, one.b, one.columns, one.result) : Outcome::Different;
    };
    CHECK(alone("<c><v>2</v></c>", "calcId=\"1\"") == Outcome::Equal);
    CHECK(alone("<c><f>A1</f><v>2</v></c>", "calcId=\"1\"") == Outcome::Equal);
    CHECK(alone("<c><f>A1</f><v>2</v></c>", "calcCompleted=\"0\"") == Outcome::Incomplete);
    CHECK(alone("<c t=\"e\" vm=\"1\"><v>#VALUE!</v></c>", "calcId=\"1\"") == Outcome::Incomplete);
    CHECK(alone("<c><v>2</v></c><c><f>A1</f></c>", "calcId=\"1\"") == Outcome::Incomplete);

    // Codes that lost their zeros because Excel took them as numbers.
    std::string ids = "<row><c t=\"inlineStr\"><is><t>id</t></is></c></row>", codes = "id\n";
    for (int i = 100; i < 150; i++) {
        ids += "<row><c><v>" + std::to_string(i) + "</v></c></row>";
        codes += "00" + std::to_string(i) + "\n";
    }
    Test zeros;
    zeros.old_text = codes;
    zeros.new_text = one_sheet(sheet_xml(ids));
    CHECK(zeros.run() == Status::Ok && zeros.result.few_matches && zeros.result.match_without_zeros == 50);
    double p = 0;
    CHECK(percent_change({ "1.234", Kind::Number }, { "2.468", Kind::Number }, {}, {}, &p) == Percent::Known && p == 100);
    CHECK(percent_change({ "1000", Kind::Number }, { "1.200" }, {}, {}, &p) == Percent::Depends);
    CHECK(percent_change({ "1000", Kind::Number }, { "1200,0" }, {}, {}, &p) == Percent::Known && p == 20);
    CHECK(percent_change({ "2026-12-24", Kind::Date }, { "5" }, {}, {}, &p) == Percent::None);
}

// The real one against the naive one, with valid and damaged data, and in pieces of any size.
static bool same_inflate(unsigned seed)
{
    static Inflater inflater;
    static std::vector<char> buffer((4 << 20) + Inflater::kSlack);
    Random r(seed);
    std::string data;
    const size_t size = pick(r, 4) ? pick(r, 2000) : pick(r, 70000), kind = pick(r, 4);
    while (data.size() < size) {
        if (kind == 3 && !data.empty() && pick(r, 4))
            data += data.substr(pick(r, data.size()), pick(r, 300));
        else
            data += static_cast<char>(kind == 0 ? r() : kind == 1 ? 'a' + pick(r, 3) : 'a');
    }
    std::string packed = books::deflate(r, data), wanted;
    const bool damaged = pick(r, 2) != 0;
    for (size_t n = damaged ? 1 + pick(r, 3) : 0; n && !packed.empty(); n--) {
        if (pick(r, 4))
            packed[pick(r, packed.size() < 200 || pick(r, 2) ? packed.size() : 200)] ^= static_cast<char>(1 << pick(r, 8));
        else
            packed.resize(pick(r, packed.size() + 1));
    }
    const bool good = books::inflate(packed, &wanted, 4 << 20);
    if (!damaged && (!good || wanted != data))
        return printf("FAIL: the naive inflate is wrong, seed %u\n", seed), false;
    packed.resize(packed.size() + kPad); // after it there can be anything
    for (size_t i = packed.size() - kPad; i < packed.size(); i++)
        packed[i] = static_cast<char>(r());
    inflater.start(packed.data(), packed.size() - kPad);
    size_t at = 0;
    bool ok = true;
    const bool pieces = pick(r, 2) != 0;
    while (ok && !inflater.done() && at < (4u << 20)) {
        size_t n = 0, room = pieces ? 1 + pick(r, 3000) : 1 << 20;
        room = std::min(room, (size_t(4) << 20) - at) + Inflater::kSlack;
        ok = inflater.run(buffer.data() + at, room, &n);
        at += ok ? n : 0;
    }
    ok = ok && inflater.done();
    if (ok == good && (!good || std::string_view(buffer.data(), at) == wanted))
        return true;
    printf("FAIL: inflate seed %u: %d, and the naive one %d\n", seed, ok, good);
    return false;
}

// Damaged workbooks: there must be an answer, without crashing.
static void broken_book(unsigned seed)
{
    Random r(seed);
    naive::Input a, b;
    make_sheets(r, &a, &b);
    if (!a.is_sheet)
        std::swap(a, b);
    books::Book book;
    book.sheets.push_back({ "Hoja1", "", a.sheet, "" });
    std::vector<books::Part> parts = books::parts(r, book);
    static const char* const kPieces[] = { "<", ">", "/>", "</", "\"", "&", "&#0;", "&#x110000;", "]]>", "<![CDATA[", "<!--", "-->",
                                           "<?", "<c>", "</c>", "<row>", "<v>", "</v>", "<is><t>", " r=\"A1\"", " t=\"s\"", "_x0000_",
                                           "_xD800_", "\xFF", "\xF9", "\r", "9", "99999999999", "<!DOCTYPE a>", "=", " ", "x:", "?>" };
    const size_t kind = pick(r, 3);
    for (size_t n = kind ? 1 + pick(r, 4) : 0; n; n--) {
        std::string& s = parts[pick(r, parts.size())].data;
        const size_t at = pick(r, pick(r, 4) || s.size() < 80 ? s.size() + 1 : 80); // also the first line
        switch (pick(r, 4)) {
        case 0: s.insert(at, kPieces[pick(r, sizeof(kPieces) / sizeof(kPieces[0]))]); break;
        case 1: s.erase(at, pick(r, 20)); break;
        case 2: s.insert(at, s.substr(pick(r, s.size() + 1), pick(r, 60))); break;
        default:
            if (at < s.size())
                s[at] = kPieces[pick(r, sizeof(kPieces) / sizeof(kPieces[0]))][0];
        }
    }
    const std::unique_ptr<Test> t(new Test);
    books::ZipOptions options;
    options.stored = pick(r, 2) != 0;
    options.zip64 = pick(r, 4) == 0;
    t->old_text = books::zip(r, parts, options);
    for (size_t n = kind != 1 ? 1 + pick(r, 4) : 0; n; n--) { // mostly in the list of files
        const size_t last = t->old_text.size(), from = pick(r, 2) && last > 700 ? last - 700 : 0;
        const size_t at = from + pick(r, last - from);
        if (pick(r, 6))
            t->old_text[at] = static_cast<char>(pick(r, 2) ? r() : "\0\xFF\x01\x7F"[pick(r, 4)]);
        else
            t->old_text.resize(at);
        if (t->old_text.size() < 2)
            t->old_text = "PK";
        t->old_text[0] = 'P';
        t->old_text[1] = 'K';
    }
    t->new_text = b.is_sheet ? sheet_bytes(r, b) : b.text;
    t->run();
    if (t->status == Status::Ok && !valid_json(t->json())) {
        printf("FAIL: invalid JSON, broken_book seed %u\n", seed);
        g_errors++;
    }
}

static unsigned g_seed = 0;

// A test that closes without a word looks like one that found nothing.
static void say_seed()
{
    printf("FAIL: closed at seed %u\n", g_seed);
    fflush(stdout);
}

static LONG WINAPI on_crash(EXCEPTION_POINTERS*)
{
    say_seed();
    return EXCEPTION_CONTINUE_SEARCH;
}

static void on_terminate()
{
    say_seed();
    abort();
}

// Everything that a seed checks.
static bool random_checks(unsigned seed)
{
    g_seed = seed;
    Random r(seed);
    kPiece = pick(r, 2) ? size_t(256) << 10 : 1 + pick(r, 90);
    kLongText = pick(r, 2) ? size_t(64) << 10 : 17 + pick(r, 40);
    bool ok = same_as_naive(seed, false);
    ok = same_as_naive(seed, true) && ok;
    ok = same_inflate(seed) && ok;
    any_bytes(seed);
    broken_book(seed);
    return ok;
}

static void test_cases()
{
    test_basics();
    test_columns();
    test_characters();
    test_keys();
    test_few_matches();
    test_numbers();
    test_csv();
    test_encodings();
    test_json();
    test_export();
    test_full_sheet();
    test_proposed_key();
    test_wide();
    for (const bool sheets : { false, true }) {
        test_memory(sheets);
        test_cancel(sheets);
    }
    test_values();
    test_sheets();
    test_packages();
    test_mixed();
}

// The random files take most of the time, so other processes like this one check them at once.
static bool random_parts(int rounds)
{
    constexpr int kParts = 6;
    HANDLE parts[kParts];
    char path[MAX_PATH];
    bool ok = GetModuleFileNameA(nullptr, path, MAX_PATH) != 0;
    for (int i = 0; i < kParts; i++) {
        std::string line = std::string("\"") + path + "\" random " + std::to_string(rounds * i / kParts + 1) +
                           " " + std::to_string(rounds * (i + 1) / kParts);
        STARTUPINFOA start = { sizeof(start) };
        PROCESS_INFORMATION process = {};
        if (!CreateProcessA(path, line.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &start, &process))
            abort();
        CloseHandle(process.hThread);
        parts[i] = process.hProcess;
    }
    for (const HANDLE part : parts) {
        DWORD code = 1;
        WaitForSingleObject(part, INFINITE);
        GetExitCodeProcess(part, &code);
        CloseHandle(part);
        ok &= code == 0;
    }
    return ok;
}

int main(int count, char** arguments)
{
    SetConsoleOutputCP(CP_UTF8);
    SetUnhandledExceptionFilter(on_crash);
    std::set_terminate(on_terminate);
    if (count > 2 && !strcmp(arguments[1], "seed"))
        return random_checks(static_cast<unsigned>(atoll(arguments[2]))) && !g_errors ? 0 : 1;
    if (count > 2 && !strcmp(arguments[1], "fuzz")) {
        const ULONGLONG end = GetTickCount64() + static_cast<ULONGLONG>(atoi(arguments[2])) * 1000;
        unsigned seed = count > 3 ? static_cast<unsigned>(atoll(arguments[3])) : std::random_device()();
        printf("fuzz from seed %u\n", seed);
        fflush(stdout);
        unsigned long long runs = 0;
        for (; GetTickCount64() < end && !g_errors; runs++, seed++) {
            g_errors += !random_checks(seed);
        }
        printf("%llu runs, %d errors\n", runs, g_errors);
        return g_errors != 0;
    }

    if (count > 3 && !strcmp(arguments[1], "random")) {
        const unsigned to = static_cast<unsigned>(atoll(arguments[3]));
        for (unsigned seed = static_cast<unsigned>(atoll(arguments[2])); seed <= to && g_errors < 3; seed++)
            g_errors += !random_checks(seed);
        return g_errors != 0;
    }

    const int kRounds = count > 1 && !strcmp(arguments[1], "cases") ? 0 : 3000;
    test_cases();
    if (kRounds && !random_parts(kRounds))
        g_errors++;
    if (g_errors) {
        printf("%d errors in %d checks\n", g_errors, g_checks);
        return 1;
    }
    printf("%d checks and %d rounds of random files: OK\n", g_checks, kRounds);
    return 0;
}
