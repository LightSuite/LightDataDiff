#include "xlsx_write.h"

#include "xlsx.h"

namespace ldd {
namespace {

// Compresses with the fixed codes of "deflate", looking only at the last place where the same four bytes
// were. The XML of a sheet repeats itself so much that more work gains little.
class Deflater {
public:
    explicit Deflater(const Sink& sink) : sink_(sink) {}

    bool init()
    {
        for (u32 i = 0; i < 288; i++) {
            const u32 code = i < 144 ? 0x30 + i : i < 256 ? 0x190 + i - 144 : i < 280 ? i - 256 : 0xC0 + i - 280;
            codes_[i] = { static_cast<u16>(reversed(code, size_of(i))), size_of(i) };
        }
        return in_.init(kRoom) && in_.resize(kRoom) && heads_.init(kHeads) && heads_.resize(kHeads) &&
               out_.init(kOut) && out_.resize(kOut);
    }

    void start()
    {
        memset(heads_.data(), 0, kHeads * sizeof(u32));
        from_ = size_ = 0;
        base_ = 0;
        put_bits(3, 3); // the only block, with the fixed codes
    }

    void add(const char* data, size_t size)
    {
        while (size) {
            const size_t room = kRoom - size_, n = size < room ? size : room;
            memcpy(in_.data() + size_, data, n);
            size_ += n;
            data += n;
            size -= n;
            if (size_ == kRoom)
                compress(false);
        }
    }

    void finish()
    {
        compress(true);
        put_symbol(256);
        while (bit_count_ > 0) {
            put_byte(static_cast<char>(bits_));
            bits_ >>= 8;
            bit_count_ = bit_count_ > 8 ? bit_count_ - 8 : 0;
        }
    }

    // Without compressing, between two files.
    void put(const void* data, size_t size)
    {
        const char* const p = static_cast<const char*>(data);
        for (size_t i = 0; i < size; i++)
            put_byte(p[i]);
    }

    bool flush()
    {
        if (ok_ && used_)
            ok_ = sink_.write(sink_.context, out_.data(), used_);
        used_ = 0;
        return ok_;
    }

    bool ok() const { return ok_; }
    u64 written() const { return written_; }

private:
    static constexpr size_t kWindow = 32768, kLongest = 258, kRoom = kWindow * 4, kOut = 65536;
    static constexpr u32 kHeadBits = 15, kHeads = 1 << kHeadBits;

    struct Code {
        u16 bits;
        u8 size;
    };

    static u8 size_of(u32 symbol) { return symbol < 144 ? 8 : symbol < 256 ? 9 : symbol < 280 ? 7 : 8; }

    static u32 reversed(u32 code, u32 size)
    {
        u32 out = 0;
        for (; size; size--, code >>= 1)
            out = out << 1 | (code & 1);
        return out;
    }

    static u32 log2(u32 v)
    {
        u32 n = 0;
        while (v >>= 1)
            n++;
        return n;
    }

    void put_byte(char c)
    {
        if (used_ == kOut)
            flush();
        out_[used_++] = c;
        written_++;
    }

    void put_bits(u32 bits, u32 size)
    {
        bits_ |= u64(bits) << bit_count_;
        bit_count_ += size;
        for (; bit_count_ >= 8; bit_count_ -= 8, bits_ >>= 8)
            put_byte(static_cast<char>(bits_));
    }

    void put_symbol(u32 symbol) { put_bits(codes_[symbol].bits, codes_[symbol].size); }

    void put_match(u32 length, u32 distance)
    {
        u32 n = length - 3;
        if (length == kLongest) {
            put_symbol(285);
        } else if (n < 8) {
            put_symbol(257 + n);
        } else {
            const u32 extra = log2(n) - 2;
            put_symbol(257 + 4 * extra + (n >> extra));
            put_bits(n & ((1u << extra) - 1), extra);
        }
        n = distance - 1;
        const u32 extra = n < 4 ? 0 : log2(n) - 1;
        put_bits(reversed(2 * extra + (n >> extra), 5), 5);
        put_bits(n & ((1u << extra) - 1), extra);
    }

    // Leaves the end for later unless `all`: the next text could make its last match longer.
    void compress(bool all)
    {
        const char* const in = in_.data();
        const size_t limit = all ? size_ : size_ - kLongest;
        size_t i = from_;
        while (i < limit) {
            u32 four, other;
            if (size_ - i < sizeof(four)) {
                put_symbol(static_cast<u8>(in[i++]));
                continue;
            }
            memcpy(&four, in + i, sizeof(four));
            u32& head = heads_[four * 0x9E3779B1u >> (32 - kHeadBits)];
            const u32 here = base_ + static_cast<u32>(i) + 1, before = head; // from 1, 0 is empty
            head = here;
            if (!before || before <= base_ || here - before > kWindow) {
                put_symbol(static_cast<u8>(in[i++]));
                continue;
            }
            const char* const old = in + (before - base_ - 1);
            memcpy(&other, old, sizeof(other));
            if (four != other) {
                put_symbol(static_cast<u8>(in[i++]));
                continue;
            }
            const size_t most = size_ - i < kLongest ? size_ - i : kLongest;
            size_t n = sizeof(four);
            while (n < most && old[n] == in[i + n])
                n++;
            put_match(static_cast<u32>(n), here - before);
            for (size_t k = i + 1; k < i + n && size_ - k >= sizeof(four); k++) {
                memcpy(&four, in + k, sizeof(four));
                heads_[four * 0x9E3779B1u >> (32 - kHeadBits)] = base_ + static_cast<u32>(k) + 1;
            }
            i += n;
        }
        const size_t drop = i > kWindow ? i - kWindow : 0;
        memmove(in_.data(), in + drop, size_ - drop);
        base_ += static_cast<u32>(drop);
        from_ = i - drop;
        size_ -= drop;
    }

    Sink sink_;
    Array<char> in_, out_;
    Array<u32> heads_;
    Code codes_[288];
    size_t from_ = 0, size_ = 0, used_ = 0;
    u32 base_ = 0; // where in_ starts in its file
    u64 bits_ = 0, written_ = 0;
    u32 bit_count_ = 0;
    bool ok_ = true;
};

// A ZIP that is written from start to end: the size of each file goes after it.
class Package {
public:
    explicit Package(const Sink& sink) : out_(sink) {}

    bool init()
    {
        crc_.init();
        return out_.init();
    }

    void begin(std::string_view name)
    {
        File& f = files_[count_];
        f = { name, out_.written(), 0, 0, 0 };
        const u16 head[] = { 0x4B50, 0x0403, 20, kFlags, 8, 0, kDate, 0, 0, 0, 0, 0, 0, static_cast<u16>(name.size()), 0 };
        out_.put(head, sizeof(head));
        out_.put(name.data(), name.size());
        packed_from_ = out_.written();
        out_.start();
    }

    void add(std::string_view s)
    {
        File& f = files_[count_];
        f.crc = crc_.add(f.crc, s.data(), s.size());
        f.size += s.size();
        full_ |= f.size > kMost;
        if (!full_) // the compressor counts with 32 bits
            out_.add(s.data(), s.size());
    }

    void end()
    {
        File& f = files_[count_++];
        out_.finish();
        f.packed = out_.written() - packed_from_;
        const u32 tail[] = { 0x08074B50, f.crc, static_cast<u32>(f.packed), static_cast<u32>(f.size) };
        out_.put(tail, sizeof(tail));
    }

    bool too_big() const { return full_ || out_.written() > kMost; }
    bool ok() const { return out_.ok(); }

    bool finish()
    {
        const u64 from = out_.written();
        for (u32 i = 0; i < count_; i++) {
            const File& f = files_[i];
            const u32 sizes[] = { f.crc, static_cast<u32>(f.packed), static_cast<u32>(f.size) };
            const u16 head[] = { 0x4B50, 0x0201, 20, 20, kFlags, 8, 0, kDate };
            const u16 more[] = { static_cast<u16>(f.name.size()), 0, 0, 0, 0, 0, 0 };
            const u32 at = static_cast<u32>(f.from);
            out_.put(head, sizeof(head));
            out_.put(sizes, sizeof(sizes));
            out_.put(more, sizeof(more));
            out_.put(&at, sizeof(at));
            out_.put(f.name.data(), f.name.size());
        }
        const u16 end[] = { 0x4B50, 0x0605, 0, 0, static_cast<u16>(count_), static_cast<u16>(count_) };
        const u32 place[] = { static_cast<u32>(out_.written() - from), static_cast<u32>(from) };
        const u16 comment = 0;
        out_.put(end, sizeof(end));
        out_.put(place, sizeof(place));
        out_.put(&comment, sizeof(comment));
        return out_.flush();
    }

private:
    static constexpr u64 kMost = 0xFFFF0000;
    static constexpr u16 kFlags = 0x0808; // sizes after the data, names in UTF-8
    static constexpr u16 kDate = 0x21;    // 1980-01-01: the same files always give the same workbook
    static constexpr u32 kFiles = 9;

    struct File {
        std::string_view name;
        u64 from, packed, size;
        u32 crc;
    };

    Deflater out_;
    Crc32 crc_;
    File files_[kFiles] = {};
    u32 count_ = 0;
    u64 packed_from_ = 0;
    bool full_ = false;
};

enum class Style : u8 { Normal, Title, Percent };

// The sheets, cell by cell.
class Book {
public:
    Book(const Sink& sink, ExportResult* result) : zip_(sink), result_(*result) {}

    bool init() { return zip_.init(); }

    Status status() const
    {
        return !zip_.ok() ? Status::WriteFailed : zip_.too_big() ? Status::FileTooBig : Status::Ok;
    }

    void part(std::string_view name, std::string_view xml)
    {
        zip_.begin(name);
        zip_.add(xml);
        zip_.end();
    }

    void begin_workbook() { zip_.begin("xl/workbook.xml"); }
    void raw(std::string_view s) { zip_.add(s); }
    void escaped(std::string_view s) { characters(s, 31); } // the name of a sheet
    void end_part() { zip_.end(); }

    // `widths` in characters, the last one also for the columns that follow.
    void begin_sheet(std::string_view name, const u8* widths, u32 count, bool titles)
    {
        zip_.begin(name);
        raw(kHead);
        raw("<worksheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\"><sheetViews>"
            "<sheetView workbookViewId=\"0\"");
        raw(titles ? "><pane ySplit=\"1\" topLeftCell=\"A2\" activePane=\"bottomLeft\" state=\"frozen\"/></sheetView>"
                     "</sheetViews><cols>"
                   : "/></sheetViews><cols>");
        for (u32 i = 0; i < count; i++) {
            raw("<col min=\"");
            digits(i + 1);
            raw("\" max=\"");
            digits(i + 1 < count ? i + 1 : kMaxColumns);
            raw("\" width=\"");
            digits(widths[i]);
            raw("\" customWidth=\"1\"/>");
        }
        raw("</cols><sheetData>");
        row_ = 0;
        widest_ = 0;
    }

    // False if the sheet is full.
    bool begin_row()
    {
        if (row_ == kMaxSheetRows) {
            result_.left_out++;
            return false;
        }
        row_++;
        column_ = 0;
        raw("<row r=\"");
        digits(row_);
        raw("\">");
        return true;
    }

    void end_row() { raw("</row>"); }

    // `filter`: with the arrows of Excel in the titles.
    void end_sheet(bool filter)
    {
        raw("</sheetData>");
        if (filter && widest_) {
            raw("<autoFilter ref=\"A1:");
            column_ = widest_ - 1;
            place();
            raw("\"/>");
        }
        raw("</worksheet>");
        zip_.end();
    }

    void skip() { column_++; }

    void text(std::string_view s, Style style = Style::Normal)
    {
        if (s.empty())
            return skip();
        open(style);
        raw(" t=\"inlineStr\"><is><t xml:space=\"preserve\">");
        characters(s, kMostCellText);
        raw("</t></is></c>");
        next();
    }

    void number(u64 v)
    {
        open(Style::Normal);
        raw("><v>");
        digits(v);
        raw("</v></c>");
        next();
    }

    void value(const Value& v)
    {
        const bool is_bool = v.kind == Kind::Bool;
        if (!is_bool && (v.kind != Kind::Number || !fits(v.text)))
            return text(v.text);
        open(Style::Normal);
        raw(is_bool ? " t=\"b\"><v>" : "><v>");
        raw(is_bool ? v.text == "TRUE" ? "1" : "0" : v.text);
        raw("</v></c>");
        next();
    }

    // With two decimals at most.
    void percent(double v)
    {
        open(Style::Percent);
        raw(v < 0 ? "><v>-" : "><v>");
        const u64 cents = static_cast<u64>((v < 0 ? -v : v) * 100 + 0.5);
        digits(cents / 10000);
        const u32 rest = static_cast<u32>(cents % 10000);
        const char fraction[] = { '.', static_cast<char>('0' + rest / 1000), static_cast<char>('0' + rest / 100 % 10),
                                  static_cast<char>('0' + rest / 10 % 10), static_cast<char>('0' + rest % 10) };
        raw({ fraction, sizeof(fraction) });
        raw("</v></c>");
        next();
    }

    bool finish() { return zip_.finish(); }

    static constexpr std::string_view kHead = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n";

private:
    // Excel keeps 15 digits: with more it would be another number. And with 255 characters, like 1E-260, it
    // does not open the workbook.
    static bool fits(std::string_view s)
    {
        u32 n = 0;
        for (const char c : s)
            n += c >= '0' && c <= '9' && (n || c != '0');
        return n <= 15 && s.size() < 255;
    }

    void digits(u64 v)
    {
        char d[20];
        size_t at = sizeof(d);
        do {
            d[--at] = static_cast<char>('0' + v % 10);
            v /= 10;
        } while (v);
        raw({ d + at, sizeof(d) - at });
    }

    void place() // like AB12
    {
        char letters[4];
        size_t at = sizeof(letters);
        for (u32 v = column_ + 1; v; v = (v - 1) / 26)
            letters[--at] = static_cast<char>('A' + (v - 1) % 26);
        raw({ letters + at, sizeof(letters) - at });
        digits(row_);
    }

    void open(Style style)
    {
        raw("<c r=\"");
        place();
        raw(style == Style::Title ? "\" s=\"1\"" : style == Style::Percent ? "\" s=\"2\"" : "\"");
    }

    void next()
    {
        column_++;
        widest_ = column_ > widest_ ? column_ : widest_;
    }

    static bool is_hex(char c) { return (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'f'); }

    // Excel writes _x000D_ for the characters that XML does not allow, so a text like that one changes too.
    void escape(u32 c)
    {
        static const char kHex[] = "0123456789ABCDEF";
        const char s[] = { '_', 'x', kHex[c >> 12 & 15], kHex[c >> 8 & 15], kHex[c >> 4 & 15], kHex[c & 15], '_' };
        raw({ s, sizeof(s) });
    }

    void characters(std::string_view s, u32 most)
    {
        size_t from = 0, i = 0; // the ones between them go as they are
        const auto rest = [&] { raw(s.substr(from, i - from)); };
        for (u32 count = 0; i < s.size();) {
            const u8 c = static_cast<u8>(s[i]);
            const size_t n = c < 0x80 ? 1 : char_size(s, i);
            count += n == 4 ? 2 : 1;
            if (count > most) {
                result_.cut_cells++;
                break;
            }
            const bool not_character = n == 3 && c == 0xEF && s[i + 1] == '\xBF' && static_cast<u8>(s[i + 2]) >= 0xBE;
            const bool looks_escaped = c == '_' && s.size() - i >= 7 && s[i + 1] == 'x' && is_hex(s[i + 2]) &&
                                       is_hex(s[i + 3]) && is_hex(s[i + 4]) && is_hex(s[i + 5]) && s[i + 6] == '_';
            if (n && !not_character && !looks_escaped && c != '&' && c != '<' && c != '>' && c != '"' &&
                (c >= 0x20 || c == '\n' || c == '\t')) {
                i += n;
                continue;
            }
            rest();
            if (!n)
                raw("\xEF\xBF\xBD");
            else if (not_character)
                escape(0xFF00 | static_cast<u8>(s[i + 2]) | 0xC0);
            else if (looks_escaped || c < 0x20)
                escape(c);
            else
                raw(c == '&' ? "&amp;" : c == '<' ? "&lt;" : c == '>' ? "&gt;" : "&quot;");
            i += n ? n : 1;
            from = i;
        }
        rest();
    }

    Package zip_;
    ExportResult& result_;
    u32 row_ = 0, column_ = 0, widest_ = 0;
};

constexpr std::string_view kContentTypes =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
    "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
    "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
    "<Default Extension=\"xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml\"/>"
    "<Override PartName=\"/xl/workbook.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml\"/>"
    "<Override PartName=\"/xl/styles.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.styles+xml\"/>"
    "</Types>";

constexpr std::string_view kPackageLinks =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
    "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
    "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" "
    "Target=\"xl/workbook.xml\"/></Relationships>";

constexpr std::string_view kStyles =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
    "<styleSheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\">"
    "<numFmts count=\"1\"><numFmt numFmtId=\"164\" formatCode=\"+0.0%;-0.0%;0.0%\"/></numFmts>"
    "<fonts count=\"2\"><font><sz val=\"11\"/><name val=\"Calibri\"/></font>"
    "<font><b/><sz val=\"11\"/><name val=\"Calibri\"/></font></fonts>"
    "<fills count=\"2\"><fill><patternFill patternType=\"none\"/></fill><fill><patternFill patternType=\"gray125\"/></fill></fills>"
    "<borders count=\"1\"><border><left/><right/><top/><bottom/><diagonal/></border></borders>"
    "<cellStyleXfs count=\"1\"><xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\"/></cellStyleXfs>"
    "<cellXfs count=\"3\"><xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\" xfId=\"0\"/>"
    "<xf numFmtId=\"0\" fontId=\"1\" fillId=\"0\" borderId=\"0\" xfId=\"0\" applyFont=\"1\"/>"
    "<xf numFmtId=\"164\" fontId=\"0\" fillId=\"0\" borderId=\"0\" xfId=\"0\" applyNumberFormat=\"1\"/></cellXfs>"
    "</styleSheet>";

class Exporter {
public:
    Exporter(const Report& report, const ExportText& text, const Job& job, const Sink& sink, ExportResult* result)
        : r_(report), old_(*report.old_table), new_(*report.new_table), c_(*report.comparison), text_(text), job_(job),
          book_(sink, result)
    {
    }

    Status run(const ExportLine* lines, u32 count)
    {
        if (!book_.init() || !old_cells_.init(old_.columns.size()) || !old_cells_.resize(old_.columns.size()) ||
            !new_cells_.init(new_.columns.size()) || !new_cells_.resize(new_.columns.size()) ||
            !old_scratch_.init(old_.text.size() + 1) || !new_scratch_.init(new_.text.size() + 1))
            return Status::NoMemory;
        book_.part("[Content_Types].xml", kContentTypes);
        book_.part("_rels/.rels", kPackageLinks);
        workbook();
        book_.part("xl/styles.xml", kStyles);
        summary(lines, count);
        Status status = changes();
        if (status == Status::Ok)
            status = rows("xl/worksheets/sheet3.xml", new_, true);
        if (status == Status::Ok)
            status = rows("xl/worksheets/sheet4.xml", old_, false);
        if (status == Status::Ok)
            status = book_.status();
        if (status != Status::Ok)
            return status;
        return book_.finish() ? book_.status() : Status::WriteFailed;
    }

private:
    static constexpr u32 kSheets = 4;

    void workbook()
    {
        const std::string_view names[kSheets] = { text_.summary, text_.changes, text_.added, text_.removed };
        book_.begin_workbook();
        book_.raw(Book::kHead);
        book_.raw("<workbook xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\" "
                  "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\"><sheets>");
        for (u32 i = 0; i < kSheets; i++) {
            const char id = static_cast<char>('1' + i);
            book_.raw("<sheet name=\"");
            book_.escaped(names[i]);
            book_.raw("\" sheetId=\"");
            book_.raw({ &id, 1 });
            book_.raw("\" r:id=\"rId");
            book_.raw({ &id, 1 });
            book_.raw("\"/>");
        }
        book_.raw("</sheets></workbook>");
        book_.end_part();
        book_.part("xl/_rels/workbook.xml.rels",
                   "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
                   "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
#define LDD_SHEET(n)                                                                                                    \
    "<Relationship Id=\"rId" n "\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/"        \
    "worksheet\" Target=\"worksheets/sheet" n ".xml\"/>"
                   LDD_SHEET("1") LDD_SHEET("2") LDD_SHEET("3") LDD_SHEET("4")
#undef LDD_SHEET
                   "<Relationship Id=\"rId5\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/"
                   "styles\" Target=\"styles.xml\"/></Relationships>");
    }

    void summary(const ExportLine* lines, u32 count)
    {
        static constexpr u8 kWidths[] = { 34, 60 };
        book_.begin_sheet("xl/worksheets/sheet1.xml", kWidths, 2, false);
        for (u32 i = 0; i < count && book_.begin_row(); i++) {
            const ExportLine& line = lines[i];
            const bool title = !line.is_number && line.text.empty();
            book_.text(line.label, title ? Style::Title : Style::Normal);
            if (line.is_number)
                book_.number(line.number);
            else
                book_.text(line.text);
            book_.end_row();
        }
        book_.end_sheet(false);
    }

    Status check() const { return job_.stop() ? Status::Cancelled : book_.status(); }

    // One row for each cell.
    Status changes()
    {
        static constexpr u8 kWidths[] = { 18 };
        constexpr u32 kOther = 6; // columns after the key
        if (!keys_.init(r_.columns->pairs.size()))
            return Status::NoMemory;
        for (const Pair& pair : r_.columns->pairs) {
            if (pair.is_key && keys_.size() < kMaxColumns - kOther && !keys_.push(pair.new_column))
                return Status::NoMemory;
        }
        book_.begin_sheet("xl/worksheets/sheet2.xml", kWidths, 1, true);
        book_.begin_row();
        for (const u32 column : keys_)
            book_.text(new_.name(column), Style::Title);
        for (const std::string_view title : { text_.old_row, text_.new_row, text_.column, text_.old_value, text_.new_value, text_.percent })
            book_.text(title, Style::Title);
        book_.end_row();
        for (u32 row = new_.first; row < new_.rows; row++) {
            Status status = row & 255 ? Status::Ok : check();
            if (status != Status::Ok)
                return status;
            if (c_.state(row) != NewRow::Changed)
                continue;
            const u32 old_row = c_.old_row(row);
            read_row(old_, old_row, &old_cells_);
            read_row(new_, row, &new_cells_);
            for (const Pair& pair : r_.columns->pairs) {
                Value a, b;
                if (pair.is_key)
                    continue;
                if (!cell_value(old_cells_[pair.old_column], &old_scratch_, &a) ||
                    !cell_value(new_cells_[pair.new_column], &new_scratch_, &b))
                    return Status::NoMemory;
                const CellDiff found = compare_values(a, b, pair.old_format, pair.new_format);
                if (found == CellDiff::Same || found == CellDiff::SameValue || !book_.begin_row())
                    continue;
                if (!write_key())
                    return Status::NoMemory;
                book_.number(u64(old_row) + 1);
                book_.number(u64(row) + 1);
                book_.text(new_.name(pair.new_column));
                // The key may have used the same memory.
                if (!cell_value(new_cells_[pair.new_column], &new_scratch_, &b))
                    return Status::NoMemory;
                book_.value(a);
                book_.value(b);
                double percent;
                if (percent_change(a, b, pair.old_format, pair.new_format, &percent) == Percent::Known &&
                    percent < 1e15 && percent > -1e15)
                    book_.percent(percent);
                book_.end_row();
                status = check();
                if (status != Status::Ok)
                    return status;
            }
        }
        book_.end_sheet(true);
        return Status::Ok;
    }

    // Of the row that was read last in the new file.
    bool write_key()
    {
        for (const u32 column : keys_) {
            Value v;
            if (!cell_value(new_cells_[column], &new_scratch_, &v))
                return false;
            book_.value(v);
        }
        return true;
    }

    // Whole rows, with the columns of their file.
    Status rows(std::string_view name, const Table& table, bool is_new)
    {
        static constexpr u8 kWidths[] = { 10, 18 };
        const u32 columns = static_cast<u32>(table.columns.size());
        const bool numbered = columns < kMaxColumns; // the number of the row would not fit
        Array<Cell>& cells = is_new ? new_cells_ : old_cells_;
        Array<char>& scratch = is_new ? new_scratch_ : old_scratch_;
        book_.begin_sheet(name, kWidths, 2, true);
        book_.begin_row();
        if (numbered)
            book_.text(text_.row, Style::Title);
        for (u32 i = 0; i < columns; i++)
            book_.text(table.name(i), Style::Title);
        book_.end_row();
        for (u32 row = table.first; row < table.rows; row++) {
            Status status = row & 255 ? Status::Ok : check();
            if (status != Status::Ok)
                return status;
            if (is_new ? c_.state(row) != NewRow::Added : c_.old_state(row) != OldRow::Removed)
                continue;
            if (!book_.begin_row())
                continue;
            read_row(table, row, &cells);
            if (numbered)
                book_.number(u64(row) + 1);
            for (const Cell& cell : cells) {
                Value v;
                if (!cell_value(cell, &scratch, &v))
                    return Status::NoMemory;
                book_.value(v);
            }
            book_.end_row();
            status = check();
            if (status != Status::Ok)
                return status;
        }
        book_.end_sheet(true);
        return Status::Ok;
    }

    const Report& r_;
    const Table& old_;
    const Table& new_;
    const Comparison& c_;
    const ExportText& text_;
    const Job& job_;
    Book book_;
    Array<u32> keys_; // columns of the new file
    Array<Cell> old_cells_, new_cells_;
    Array<char> old_scratch_, new_scratch_;
};

} // namespace

Status write_xlsx(const Report& report, const ExportText& text, const ExportLine* lines, u32 line_count,
                  const Job& job, const Sink& sink, ExportResult* result)
{
    *result = ExportResult();
    return Exporter(report, text, job, sink, result).run(lines, line_count);
}

} // namespace ldd
