#include "json.h"

namespace ldd {

// Not worth a copy of the code in each place that calls it.
#define LDD_ONCE __declspec(noinline)

namespace {

// Writes JSON with commas and spaces in their place. Remembers if anything failed.
class Writer {
public:
    explicit Writer(const Sink& sink) : sink_(sink) {}

    bool init() { return buffer_.init(kSize) && buffer_.resize(kSize); }

    bool finish()
    {
        put('\n');
        flush();
        return ok_;
    }

    bool ok() const { return ok_; }

    LDD_ONCE void open(char bracket)
    {
        before();
        put(bracket);
        depth_++;
        empty_ = true;
    }

    LDD_ONCE void close(char bracket)
    {
        depth_--;
        if (!empty_ && depth_ < kLines)
            line();
        put(bracket);
        empty_ = false;
    }

    LDD_ONCE void key(const char* name)
    {
        before();
        string(name);
        raw(": ");
        after_key_ = true;
    }

    LDD_ONCE void text(std::string_view s)
    {
        before();
        string(s);
    }

    LDD_ONCE void number(u64 v)
    {
        before();
        digits(v);
    }

    void boolean(bool v)
    {
        before();
        raw(v ? "true" : "false");
    }

    // With two decimals at most.
    void percent(double v)
    {
        before();
        if (v < 0)
            put('-');
        const u64 cents = static_cast<u64>((v < 0 ? -v : v) * 100 + 0.5);
        digits(cents / 100);
        if (cents % 100) {
            put('.');
            put(static_cast<char>('0' + cents / 10 % 10));
            if (cents % 10)
                put(static_cast<char>('0' + cents % 10));
        }
    }

    void field(const char* name, std::string_view v) { key(name), text(v); }
    void field(const char* name, const char* v) { key(name), text(v); }
    void field(const char* name, u32 v) { key(name), number(v); }
    void field(const char* name, u64 v) { key(name), number(v); }
    void field(const char* name, bool v) { key(name), boolean(v); }

private:
    static constexpr size_t kSize = 65536;
    static constexpr int kLines = 2; // deeper than this, everything stays on the same line

    void put(char c)
    {
        if (used_ == kSize)
            flush();
        buffer_[used_++] = c;
    }

    void raw(std::string_view s)
    {
        for (const char c : s)
            put(c);
    }

    void flush()
    {
        if (ok_ && used_)
            ok_ = sink_.write(sink_.context, buffer_.data(), used_);
        used_ = 0;
    }

    void line()
    {
        put('\n');
        for (int i = 0; i < depth_; i++)
            raw("  ");
    }

    LDD_ONCE void before()
    {
        if (after_key_) {
            after_key_ = false;
            return;
        }
        if (!depth_)
            return;
        if (!empty_)
            put(',');
        if (depth_ <= kLines)
            line();
        else if (!empty_)
            put(' ');
        empty_ = false;
    }

    void digits(u64 v)
    {
        char d[20];
        int n = 0;
        do {
            d[n++] = static_cast<char>('0' + v % 10);
            v /= 10;
        } while (v);
        while (n)
            put(d[--n]);
    }

    // The files may have damaged UTF-8; JSON cannot.
    LDD_ONCE void string(std::string_view s)
    {
        static const char kHex[] = "0123456789abcdef";
        put('"');
        for (size_t i = 0; i < s.size();) {
            const u8 c = static_cast<u8>(s[i]);
            if (c < 0x20) {
                if (c == '\n')
                    raw("\\n");
                else if (c == '\r')
                    raw("\\r");
                else if (c == '\t')
                    raw("\\t");
                else {
                    raw("\\u00");
                    put(kHex[c >> 4]);
                    put(kHex[c & 15]);
                }
                i++;
            } else if (c < 0x80) {
                if (c == '"' || c == '\\')
                    put('\\');
                put(static_cast<char>(c));
                i++;
            } else {
                const size_t n = char_size(s, i);
                raw(n ? s.substr(i, n) : "\xEF\xBF\xBD");
                i += n ? n : 1;
            }
        }
        put('"');
    }

    Sink sink_;
    Array<char> buffer_;
    size_t used_ = 0;
    int depth_ = 0;
    bool empty_ = true;
    bool after_key_ = false;
    bool ok_ = true;
};

class ReportWriter {
public:
    ReportWriter(const Report& report, const Job& job, const Sink& sink)
        : r_(report), old_(*report.old_table), new_(*report.new_table), c_(*report.comparison),
          job_(job), w_(sink)
    {
    }

    Status run()
    {
        if (!w_.init() || !old_cells_.init(old_.columns.size()) ||
            !old_cells_.resize(old_.columns.size()) || !new_cells_.init(new_.columns.size()) ||
            !new_cells_.resize(new_.columns.size()) || !old_scratch_.init(old_.text.size() + 1) ||
            !new_scratch_.init(new_.text.size() + 1))
            return Status::NoMemory;
        w_.open('{');
        w_.field("schema", 1u);
        const Outcome result = outcome(old_, new_, *r_.columns, c_);
        w_.field("result", result == Outcome::Equal       ? "equal"
                           : result == Outcome::Different ? "different"
                                                          : "incomplete");
        w_.field("complete", is_complete(old_, new_, c_));
        file("old", r_.old_path, old_, c_.old_rows);
        file("new", r_.new_path, new_, c_.new_rows);
        w_.key("key");
        w_.open('[');
        for (const Pair& pair : r_.columns->pairs) {
            if (pair.is_key)
                w_.text(new_.name(pair.new_column));
        }
        w_.close(']');
        counts();
        columns();
        Status status = changed();
        if (status == Status::Ok)
            status = added();
        if (status == Status::Ok)
            status = removed();
        if (status == Status::Ok)
            status = warnings();
        if (status != Status::Ok)
            return status;
        notices();
        w_.close('}');
        return w_.finish() ? Status::Ok : Status::WriteFailed;
    }

private:
    void file(const char* name, std::string_view path, const Table& table, u32 rows)
    {
        w_.key(name);
        w_.open('{');
        w_.field("path", path);
        if (table.is_sheet)
            w_.field("sheet", std::string_view(table.sheet.data(), table.sheet.size()));
        w_.field("rows", rows);
        w_.field("headerRow", table.header == kNone ? 0 : table.header + 1);
        if (table.is_sheet) {
            w_.close('}');
            return;
        }
        w_.field("delimiter", std::string_view(&table.delimiter, 1));
        w_.field("encoding", table.encoding == Encoding::Utf8          ? "utf-8"
                             : table.encoding == Encoding::Windows1252 ? "windows-1252"
                             : table.encoding == Encoding::Utf16Le     ? "utf-16le"
                                                                       : "utf-16be");
        w_.close('}');
    }

    void counts()
    {
        w_.key("counts");
        w_.open('{');
        w_.field("matched", c_.equal + c_.changed);
        w_.field("equal", c_.equal);
        w_.field("changed", c_.changed);
        w_.field("added", c_.added);
        w_.field("removed", c_.removed);
        w_.field("notComparedOld", c_.old_duplicates + c_.old_without_key);
        w_.field("notComparedNew", c_.new_duplicates + c_.new_without_key);
        w_.field("formatOnlyCells", c_.format_only);
        w_.close('}');
    }

    void columns()
    {
        w_.key("columns");
        w_.open('{');
        w_.key("added");
        w_.open('[');
        for (const u32 column : r_.columns->added)
            w_.text(new_.name(column));
        w_.close(']');
        w_.key("removed");
        w_.open('[');
        for (const u32 column : r_.columns->removed)
            w_.text(old_.name(column));
        w_.close(']');
        w_.close('}');
    }

    void read_old(u32 row) { read_row(old_, row, &old_cells_); }
    void read_new(u32 row) { read_row(new_, row, &new_cells_); }

    // Of the row that was read last.
    Status write_key(bool is_new)
    {
        w_.key("key");
        w_.open('[');
        for (const Pair& pair : r_.columns->pairs) {
            if (!pair.is_key)
                continue;
            std::string_view text;
            if (!(is_new ? cell_text(new_cells_[pair.new_column], &new_scratch_, &text)
                         : cell_text(old_cells_[pair.old_column], &old_scratch_, &text)))
                return Status::NoMemory;
            w_.text(text);
        }
        w_.close(']');
        return Status::Ok;
    }

    Status check(u32 row) const
    {
        if (!w_.ok())
            return Status::WriteFailed;
        return (row & 4095) == 0 && job_.stop() ? Status::Cancelled : Status::Ok;
    }

    Status changed()
    {
        w_.key("changed");
        w_.open('[');
        for (u32 row = new_.first; row < new_.rows; row++) {
            Status status = check(row);
            if (status != Status::Ok)
                return status;
            if (c_.state(row) != NewRow::Changed)
                continue;
            const u32 old_row = c_.old_row(row);
            read_old(old_row);
            read_new(row);
            w_.open('{');
            status = write_key(true);
            if (status != Status::Ok)
                return status;
            w_.field("oldRow", old_row + 1);
            w_.field("newRow", row + 1);
            w_.key("cells");
            w_.open('[');
            for (const Pair& pair : r_.columns->pairs) {
                Value a, b;
                if (pair.is_key)
                    continue;
                if (!cell_value(old_cells_[pair.old_column], &old_scratch_, &a) ||
                    !cell_value(new_cells_[pair.new_column], &new_scratch_, &b))
                    return Status::NoMemory;
                const CellDiff found = compare_values(a, b, pair.old_format, pair.new_format);
                if (found == CellDiff::Same || found == CellDiff::SameValue)
                    continue;
                w_.open('{');
                w_.field("column", new_.name(pair.new_column));
                w_.field("old", a.text);
                w_.field("new", b.text);
                double percent;
                if (percent_change(a, b, pair.old_format, pair.new_format, &percent) ==
                        Percent::Known &&
                    percent < 1e15 && percent > -1e15) {
                    w_.key("percent");
                    w_.percent(percent);
                }
                w_.close('}');
            }
            w_.close(']');
            w_.close('}');
        }
        w_.close(']');
        return Status::Ok;
    }

    Status added()
    {
        w_.key("added");
        w_.open('[');
        for (u32 row = new_.first; row < new_.rows; row++) {
            Status status = check(row);
            if (status != Status::Ok)
                return status;
            if (c_.state(row) != NewRow::Added)
                continue;
            read_new(row);
            w_.open('{');
            status = write_key(true);
            if (status != Status::Ok)
                return status;
            w_.field("newRow", row + 1);
            w_.close('}');
        }
        w_.close(']');
        return Status::Ok;
    }

    Status removed()
    {
        w_.key("removed");
        w_.open('[');
        for (u32 row = old_.first; row < old_.rows; row++) {
            Status status = check(row);
            if (status != Status::Ok)
                return status;
            if (c_.old_state(row) != OldRow::Removed)
                continue;
            read_old(row);
            w_.open('{');
            status = write_key(false);
            if (status != Status::Ok)
                return status;
            w_.field("oldRow", row + 1);
            w_.close('}');
        }
        w_.close(']');
        return Status::Ok;
    }

    Status warnings()
    {
        w_.key("warnings");
        w_.open('[');
        if (c_.old_duplicates || c_.new_duplicates) {
            DuplicateList list;
            const Status status =
                list_duplicates(old_, new_, *r_.columns, *r_.key, c_, job_, &list);
            if (status != Status::Ok)
                return status;
            for (const DuplicateGroup& group : list.groups) {
                if (!w_.ok())
                    return Status::WriteFailed;
                const u32* const rows = list.rows.data() + group.first;
                if (group.old_count)
                    read_old(rows[0]);
                else
                    read_new(rows[0]);
                w_.open('{');
                w_.field("code", "duplicate_key");
                const Status written = write_key(!group.old_count);
                if (written != Status::Ok)
                    return written;
                w_.key("oldRows");
                w_.open('[');
                for (u32 i = 0; i < group.old_count; i++)
                    w_.number(rows[i] + 1);
                w_.close(']');
                w_.key("newRows");
                w_.open('[');
                for (u32 i = 0; i < group.new_count; i++)
                    w_.number(rows[group.old_count + i] + 1);
                w_.close(']');
                w_.close('}');
            }
        }
        if (c_.old_without_key || c_.new_without_key) {
            w_.open('{');
            w_.field("code", "empty_key");
            w_.key("oldRows");
            w_.open('[');
            for (u32 row = old_.first; row < old_.rows; row++) {
                if (c_.old_state(row) == OldRow::NoKey)
                    w_.number(row + 1);
            }
            w_.close(']');
            w_.key("newRows");
            w_.open('[');
            for (u32 row = new_.first; row < new_.rows; row++) {
                if (c_.state(row) == NewRow::NoKey)
                    w_.number(row + 1);
            }
            w_.close(']');
            w_.close('}');
        }
        if (c_.above_differs)
            rows_above();
        reading_warnings("old", old_);
        reading_warnings("new", new_);
        w_.close(']');
        return Status::Ok;
    }

    void rows_above()
    {
        w_.open('{');
        w_.field("code", "rows_above_header");
        rows_above("oldRows", old_, &old_cells_);
        rows_above("newRows", new_, &new_cells_);
        w_.close('}');
    }

    void rows_above(const char* name, const Table& table, Array<Cell>* cells)
    {
        w_.key(name);
        w_.open('[');
        for (u32 row = 0; table.header != kNone && row < table.header; row++) {
            if (!blank_row(table, row, cells->data()))
                w_.number(row + 1);
        }
        w_.close(']');
    }

    void reading_warnings(const char* name, const Table& table)
    {
        if (table.open_quote != kNone) {
            w_.open('{');
            w_.field("code", "open_quote");
            w_.field("file", name);
            w_.field("row", table.open_quote + 1);
            w_.close('}');
        }
        if (table.bad_text)
            notice("bad_text", name, table.bad_text);
        cells("formula_without_value", name, table.without_value);
        cells("formula_not_calculated", name, table.maybe_old);
        cells("cell_not_compared", name, table.kept_apart);
    }

    void cells(const char* code, const char* file, const SheetCells& cells)
    {
        if (!cells.count)
            return;
        char where[16]; // of the first one, like AB12
        size_t at = sizeof(where);
        for (u32 v = cells.row; v; v /= 10)
            where[--at] = static_cast<char>('0' + v % 10);
        for (u32 v = cells.column; v; v = (v - 1) / 26)
            where[--at] = static_cast<char>('A' + (v - 1) % 26);
        w_.open('{');
        w_.field("code", code);
        w_.field("file", file);
        w_.field("count", cells.count);
        w_.field("cell", std::string_view(where + at, sizeof(where) - at));
        w_.close('}');
    }

    void notice(const char* code, const char* file, u64 count)
    {
        if (!count)
            return;
        w_.open('{');
        w_.field("code", code);
        if (file)
            w_.field("file", file);
        w_.field("count", count);
        w_.close('}');
    }

    // They do not prevent saying that both files are equal.
    void notices()
    {
        w_.key("notices");
        w_.open('[');
        if (r_.same_file) {
            w_.open('{');
            w_.field("code", "same_file");
            w_.close('}');
        }
        if (c_.above && !c_.above_differs)
            rows_above();
        if (r_.columns->reordered) {
            w_.open('{');
            w_.field("code", "columns_reordered");
            w_.close('}');
        }
        notice("repeated_column_names", nullptr, r_.columns->repeated);
        notice("empty_columns_ignored", nullptr, r_.columns->ignored);
        notice("blank_rows", "old", c_.old_blank);
        notice("blank_rows", "new", c_.new_blank);
        notice("short_rows", "old", old_.short_rows);
        notice("short_rows", "new", new_.short_rows);
        notice("long_rows", "old", old_.long_rows);
        notice("long_rows", "new", new_.long_rows);
        notice("hidden_rows", "old", old_.hidden_rows);
        notice("hidden_rows", "new", new_.hidden_rows);
        notice("hidden_columns", "old", old_.hidden_columns);
        notice("hidden_columns", "new", new_.hidden_columns);
        notice("other_sheets", "old", old_.other_sheets);
        notice("other_sheets", "new", new_.other_sheets);
        if (c_.few_matches) {
            w_.open('{');
            w_.field("code", "few_matches");
            w_.field("matches", c_.equal + c_.changed);
            w_.field("matchesIgnoringZeros", c_.match_without_zeros);
            w_.field("matchesIgnoringSpaces", c_.match_without_spaces);
            w_.close('}');
        }
        w_.close(']');
    }

    const Report& r_;
    const Table& old_;
    const Table& new_;
    const Comparison& c_;
    const Job& job_;
    Writer w_;
    Array<Cell> old_cells_, new_cells_;
    Array<char> old_scratch_, new_scratch_;
};

} // namespace

Status write_json(const Report& report, const Job& job, const Sink& sink)
{
    return ReportWriter(report, job, sink).run();
}

Status write_json_error(std::string_view code, std::string_view message, const Sink& sink)
{
    Writer w(sink);
    if (!w.init())
        return Status::NoMemory;
    w.open('{');
    w.field("schema", 1u);
    w.field("result", "error");
    w.key("error");
    w.open('{');
    w.field("code", code);
    w.field("message", message);
    w.close('}');
    w.close('}');
    return w.finish() ? Status::Ok : Status::WriteFailed;
}

} // namespace ldd
