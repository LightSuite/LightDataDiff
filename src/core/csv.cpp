#include "csv.h"

#include <emmintrin.h>
#include <intrin.h>

namespace ldd {

#ifdef LDD_CHECK_BOUNDS
static constexpr size_t kBlock = 256; // the tests cross many block borders with small files
#else
static constexpr size_t kBlock = size_t(512) << 10;
#endif

static u64 equal_bits(const __m128i v[4], __m128i c)
{
    const u64 a = static_cast<u32>(_mm_movemask_epi8(_mm_cmpeq_epi8(v[0], c)));
    const u64 b = static_cast<u32>(_mm_movemask_epi8(_mm_cmpeq_epi8(v[1], c)));
    const u64 d = static_cast<u32>(_mm_movemask_epi8(_mm_cmpeq_epi8(v[2], c)));
    const u64 e = static_cast<u32>(_mm_movemask_epi8(_mm_cmpeq_epi8(v[3], c)));
    return a | b << 16 | d << 32 | e << 48;
}

static u32 count_bits(u64 v) // the popcnt instruction is not in every x64 processor
{
    v -= v >> 1 & 0x5555555555555555;
    v = (v & 0x3333333333333333) + (v >> 2 & 0x3333333333333333);
    return static_cast<u32>(((v + (v >> 4)) & 0x0F0F0F0F0F0F0F0F) * 0x0101010101010101 >> 56);
}

namespace {

// Finds where each row starts, 64 bytes at a time, while the file is being read.
class RowScanner {
public:
    Status start(Table* table, size_t from)
    {
        table_ = table;
        at_ = field_ = from;
        second_ = SIZE_MAX;
        cells_ = 1;
        widest_ = 0;
        in_quotes_ = false;
        table->starts.clear();
        table->open_quote = kNone;
        if (!widths_.init(kMaxColumns + 2) || !widths_.resize(kMaxColumns + 2))
            return Status::NoMemory;
        return table->starts.push(static_cast<u32>(from)) ? Status::Ok : Status::NoMemory;
    }

    // `end`: how much text there is. Without `last`, leaves the final block for the next call.
    Status run(size_t end, bool last)
    {
        const char* const text = table_->text.data();
        const __m128i quote = _mm_set1_epi8('"'), delimiter = _mm_set1_epi8(table_->delimiter),
                      lf = _mm_set1_epi8('\n'), cr = _mm_set1_epi8('\r');
        for (; at_ + 64 < end || (last && at_ < end); at_ += 64) {
            __m128i v[4];
            for (int i = 0; i < 4; i++)
                v[i] = _mm_loadu_si128(reinterpret_cast<const __m128i*>(text + at_ + 16 * i));
            const u64 inside = end - at_ < 64 ? (u64(1) << (end - at_)) - 1 : ~u64(0);
            const u64 quotes = equal_bits(v, quote) & inside;
            const u64 delimiters = equal_bits(v, delimiter) & inside;
            u64 lines = equal_bits(v, lf) & inside;
            const u64 returns = equal_bits(v, cr) & inside;
            if (returns) // CR alone also ends a row; in CRLF the row ends at the LF
                lines |= returns & ~(lines >> 1 | u64(at_ + 64 < end && text[at_ + 64] == '\n') << 63);

            const Status status = quotes || in_quotes_
                                      ? careful(text, quotes, delimiters, lines)
                                      : fast(delimiters, lines);
            if (status != Status::Ok)
                return status;
        }
        return Status::Ok;
    }

    Status finish(size_t end)
    {
        Array<u32>& starts = table_->starts;
        if (starts[starts.size() - 1] != end) {
            if (in_quotes_)
                table_->open_quote = static_cast<u32>(starts.size() - 1);
            const Status status = end_row(end);
            if (status != Status::Ok)
                return status;
        }
        table_->rows = static_cast<u32>(starts.size() - 1);
        return Status::Ok;
    }

    u32 widest() const { return widest_; }

    // Titles above the header do not count.
    Status count_uneven()
    {
        Array<Cell> cells;
        if (!cells.init(kMaxColumns) || !cells.resize(kMaxColumns))
            return Status::NoMemory;
        for (u32 i = 0; i < table_->header; i++) {
            if (!table_->row(i).empty())
                widths_[split_row(*table_, i, cells.data(), kMaxColumns)]--;
        }
        for (u32 i = 1; i < table_->header_cells; i++)
            table_->short_rows += widths_[i];
        for (u32 i = table_->header_cells + 1; i <= widest_; i++)
            table_->long_rows += widths_[i];
        return Status::Ok;
    }

private:
    Status fast(u64 delimiters, u64 lines)
    {
        const u64 all = delimiters | lines;
        for (; lines; lines &= lines - 1) {
            unsigned long i;
            _BitScanForward64(&i, lines);
            const u64 before = delimiters & ((u64(1) << i) - 1);
            cells_ += count_bits(before);
            delimiters ^= before;
            const Status status = end_row(at_ + i + 1);
            if (status != Status::Ok)
                return status;
        }
        cells_ += count_bits(delimiters);
        unsigned long top;
        if (_BitScanReverse64(&top, all))
            field_ = at_ + top + 1;
        return Status::Ok;
    }

    // A quote only opens at the start of a cell. Elsewhere it is plain text: 5" pipe
    Status careful(const char* text, u64 quotes, u64 delimiters, u64 lines)
    {
        for (u64 all = quotes | delimiters | lines; all; all &= all - 1) {
            unsigned long i;
            _BitScanForward64(&i, all);
            const u64 bit = u64(1) << i;
            const size_t at = at_ + i;
            if (quotes & bit) {
                if (!in_quotes_)
                    in_quotes_ = at == field_;
                else if (at == second_)
                    second_ = SIZE_MAX;
                else if (text[at + 1] == '"')
                    second_ = at + 1;
                else
                    in_quotes_ = false;
            } else if (in_quotes_) {
                continue;
            } else if (delimiters & bit) {
                cells_++;
                field_ = at + 1;
            } else {
                const Status status = end_row(at + 1);
                if (status != Status::Ok)
                    return status;
                field_ = at + 1;
            }
        }
        return Status::Ok;
    }

    Status end_row(size_t next)
    {
        if (cells_ > kMaxColumns)
            return Status::TooManyColumns;
        // Lines without text say nothing about how many cells a row has.
        const char* const row = table_->text.data() + table_->starts[table_->starts.size() - 1];
        if (cells_ > 1 || (*row != '\r' && *row != '\n'))
            widths_[cells_]++;
        if (cells_ > widest_)
            widest_ = cells_;
        cells_ = 1;
        if (table_->starts.size() > kMaxRows)
            return Status::TooManyRows;
        return table_->starts.push(static_cast<u32>(next)) ? Status::Ok : Status::NoMemory;
    }

    Table* table_ = nullptr;
    Array<u32> widths_;        // rows with each number of cells
    size_t at_;        // next block
    size_t field_;     // start of the current cell
    size_t second_;    // second quote of a pair
    u32 cells_;        // of the current row, so far
    u32 widest_;
    bool in_quotes_;
};

} // namespace

// The line "sep=;" that Excel understands. Returns how many bytes it takes.
static size_t separator_line(const char* p, size_t size, char* delimiter)
{
    if (size < 5 || (p[0] | 32) != 's' || (p[1] | 32) != 'e' || (p[2] | 32) != 'p' || p[3] != '=' ||
        p[4] == '"' || p[4] == '\r' || p[4] == '\n')
        return 0;
    size_t n = 5;
    if (n < size && p[n] == '\r')
        n++;
    if (n < size && p[n] == '\n')
        n++;
    if (n == 5 && n != size)
        return 0;
    *delimiter = p[4];
    return n;
}

// Of every 1000 rows of the sample, how many have two or more cells.
static u32 split_rows(const char* p, size_t size, char delimiter)
{
    u32 rows = 0, split = 0, cells = 1;
    bool in_quotes = false, start = true, text = false;
    for (size_t i = 0; i < size && rows < 200; i++) {
        const char c = p[i];
        if (in_quotes) {
            if (c == '"') {
                if (i + 1 < size && p[i + 1] == '"')
                    i++;
                else
                    in_quotes = false;
            }
            continue;
        }
        if (c == '\n' || c == '\r') {
            rows += text;
            split += cells > 1;
            cells = 1;
            start = true;
            text = false;
            continue;
        }
        text = true;
        in_quotes = c == '"' && start;
        start = c == delimiter;
        cells += c == delimiter;
    }
    if (text) {
        rows++;
        split += cells > 1;
    }
    return rows ? split * 1000 / rows : 0;
}

// The one that splits more rows. Commas also appear in 1,5 and in plain text, but hardly ever in
// the header too; when they tie, the other two win.
static char detect_delimiter(const char* p, size_t size)
{
    char found = ',';
    u32 best = 0;
    for (const char candidate : { '\t', ';', ',' }) {
        const u32 rows = split_rows(p, size, candidate);
        if (rows > best) {
            best = rows;
            found = candidate;
        }
    }
    return found;
}

// Fills `to` unless the file ends before. Returns -1 if it failed.
static long long read_block(const Source& source, char* to, size_t size)
{
    size_t done = 0;
    while (done < size) {
        const long long n = source.read(source.context, to + done, size - done);
        if (n < 0)
            return -1;
        if (n == 0)
            break;
        done += static_cast<size_t>(n);
    }
    return static_cast<long long>(done);
}

Status load_csv(const Source& source, const CsvOptions& options, const Job& job, Table* out)
{
    *out = Table();
    if (source.size > kMaxCsvSize)
        return Status::FileTooBig;
    const size_t size = static_cast<size_t>(source.size);
    const size_t first = size < kBlock ? size : kBlock;

    // Windows-1252 and UTF-16 can grow up to three times when they become UTF-8.
    Array<char>& text = out->text;
    Array<char> raw; // only for UTF-16
    if (!text.init(size * 3 + 2 * kPad) || !text.resize(first + kPad))
        return Status::NoMemory;
    long long got = read_block(source, text.data(), first);
    if (got != static_cast<long long>(first))
        return Status::ReadFailed;

    size_t mark = 0;
    const Encoding found = detect_encoding(text.data(), first, &mark);
    Encoding encoding = options.encoding == Encoding::Auto ? found : options.encoding;
    if (encoding != found)
        mark = 0;
    const bool utf16 = encoding == Encoding::Utf16Le || encoding == Encoding::Utf16Be;

    size_t from = mark; // where the text starts
    size_t end = first; // where it ends, so far
    Utf16Decoder decoder;
    if (utf16) {
        decoder.big_endian = encoding == Encoding::Utf16Be;
        if (!raw.init(kBlock) || !raw.resize(kBlock))
            return Status::NoMemory;
        memcpy(raw.data(), text.data(), first);
        if (!text.resize(Utf16Decoder::utf16_room(first) + kPad))
            return Status::NoMemory;
        from = 0;
        end = decoder.feed(raw.data() + mark, first - mark, text.data());
        if (first == size)
            end += decoder.finish(text.data() + end);
    } else if (!text.resize(size + kPad)) {
        return Status::NoMemory;
    }

    char delimiter = options.delimiter;
    char line_delimiter = 0;
    from += separator_line(text.data() + from, end - from, &line_delimiter);
    if (!delimiter || delimiter == '"' || delimiter == '\r' || delimiter == '\n')
        delimiter = line_delimiter;
    if (!delimiter)
        delimiter = detect_delimiter(text.data() + from, (end - from < 65536 ? end - from : 65536));
    out->delimiter = delimiter;

    if (!out->starts.init(size_t(utf16 ? size / 2 * 3 : size) + 8))
        return Status::NoMemory;
    Utf8Check check;
    RowScanner scanner;
    Status status = scanner.start(out, from);
    if (status != Status::Ok)
        return status;

    size_t done = first; // bytes of the file
    size_t checked = from;
    for (;;) {
        if (job.stop())
            return Status::Cancelled;
        const bool last = done == size;
        if (encoding == Encoding::Utf8)
            check.feed(text.data() + checked, end - checked);
        checked = end;
        if (last)
            memset(text.data() + end, 0, kPad);
        if (encoding != Encoding::Windows1252 && !check.bad) {
            status = scanner.run(end, last);
            if (status != Status::Ok)
                return status;
        }
        if (last)
            break;
        const size_t want = size - done < kBlock ? size - done : kBlock;
        if (utf16) {
            if (!text.resize(end + Utf16Decoder::utf16_room(want) + kPad))
                return Status::NoMemory;
            got = read_block(source, raw.data(), want);
        } else {
            got = read_block(source, text.data() + end, want);
        }
        if (got != static_cast<long long>(want))
            return Status::ReadFailed;
        done += want;
        if (utf16) {
            end += decoder.feed(raw.data(), want, text.data() + end);
            if (done == size)
                end += decoder.finish(text.data() + end);
            if (end > kMaxCsvSize)
                return Status::FileTooBig;
        } else {
            end += want;
        }
    }
    check.finish();
    out->bad_text = decoder.bad;

    if (check.bad || encoding == Encoding::Windows1252) {
        // One damaged character in a UTF-8 file must not change all the others.
        const bool damaged = encoding == Encoding::Utf8 &&
                             (options.encoding == Encoding::Utf8 || mark || check.good > check.bad);
        if (damaged) {
            out->bad_text = check.bad;
        } else {
            encoding = Encoding::Windows1252;
            size_t bytes = end - from;
            status = windows1252_to_utf8(&text, from, kMaxCsvSize, &bytes, &out->bad_text);
            if (status != Status::Ok)
                return status;
            end = from + bytes;
            if (!out->starts.init(end + 8))
                return Status::NoMemory;
        }
        status = scanner.start(out, from);
        for (size_t upto = from; status == Status::Ok && upto < end;) {
            if (job.stop())
                return Status::Cancelled;
            upto = end - upto < kBlock ? end : upto + kBlock;
            status = scanner.run(upto, upto == end);
        }
        if (status != Status::Ok)
            return status;
    }
    out->encoding = encoding;
    status = scanner.finish(end);
    if (status != Status::Ok)
        return status;
    if (!out->rows)
        return Status::Empty;

    status = name_columns(out, options.header, scanner.widest());
    if (status != Status::Ok)
        return status;
    return out->header == kNone ? Status::Ok : scanner.count_uneven();
}

} // namespace ldd
