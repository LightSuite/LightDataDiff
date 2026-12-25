#include "workbook.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <map>

namespace books {

// ---- Deflate ----

static const int kLengthBase[29] = { 3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                     31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
static const int kLengthExtra[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                      2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
static const int kDistanceBase[30] = { 1,   2,   3,   4,   5,   7,    9,    13,   17,   25,
                                       33,  49,  65,  97,  129, 193,  257,  385,  513,  769,
                                       1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
static const int kDistanceExtra[30] = { 0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                        6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };
static const int kOrder[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };

struct BitWriter {
    std::string out;
    int used = 0; // bits of the last byte

    void put(unsigned value, int bits)
    {
        for (int i = 0; i < bits; i++) {
            if (!used)
                out += '\0';
            out.back() = static_cast<char>(out.back() | (value >> i & 1) << used);
            used = (used + 1) & 7;
        }
    }
    void code(unsigned value, int bits) // from its first bit
    {
        for (int i = bits - 1; i >= 0; i--)
            put(value >> i & 1, 1);
    }
};

struct Code {
    std::vector<int> size;
    std::vector<unsigned> value;

    void assign()
    {
        unsigned next = 0;
        value.assign(size.size(), 0);
        for (int bits = 1; bits <= 15; bits++) {
            for (size_t i = 0; i < size.size(); i++) {
                if (size[i] == bits)
                    value[i] = next++;
            }
            next <<= 1;
        }
    }
};

// Any complete code for these symbols: starts with one leaf, and divides some of them.
static Code random_code(Random& r, const std::vector<bool>& used, int longest)
{
    Code code;
    code.size.assign(used.size(), 0);
    std::vector<size_t> symbols;
    for (size_t i = 0; i < used.size(); i++) {
        if (used[i])
            symbols.push_back(i);
    }
    if (symbols.size() == 1) {
        code.size[symbols[0]] = 1; // the only code that can be incomplete
    } else if (!symbols.empty()) {
        std::vector<int> leaves = { 0 };
        const bool deep = !pick(r, 3);
        while (leaves.size() < symbols.size()) {
            size_t i = deep ? leaves.size() - 1 : pick(r, leaves.size());
            while (leaves[i] == longest)
                i = pick(r, leaves.size());
            leaves[i]++;
            leaves.push_back(leaves[i]);
        }
        std::shuffle(leaves.begin(), leaves.end(), r);
        for (size_t i = 0; i < symbols.size(); i++)
            code.size[symbols[i]] = leaves[i];
    }
    code.assign();
    return code;
}

struct Token {
    int symbol; // literal, or length
    int extra;
    int distance; // symbol, or -1
    int distance_extra;
};

static void write_lengths(Random& r, BitWriter* out, const std::vector<int>& sizes)
{
    struct Item {
        int symbol, extra, bits;
    };
    std::vector<Item> items;
    std::vector<bool> used(19);
    for (size_t i = 0; i < sizes.size();) {
        size_t run = 1;
        while (i + run < sizes.size() && sizes[i + run] == sizes[i])
            run++;
        Item item = { sizes[i], 0, 0 };
        size_t n = 1;
        if (!sizes[i] && run >= 11 && pick(r, 8)) {
            n = std::min<size_t>(run, 138);
            item = { 18, static_cast<int>(n) - 11, 7 };
        } else if (!sizes[i] && run >= 3 && pick(r, 8)) {
            n = std::min<size_t>(run, 10);
            item = { 17, static_cast<int>(n) - 3, 3 };
        } else if (i && sizes[i] == sizes[i - 1] && run >= 3 && pick(r, 8)) {
            n = std::min<size_t>(run, 6);
            item = { 16, static_cast<int>(n) - 3, 2 };
        }
        items.push_back(item);
        used[static_cast<size_t>(item.symbol)] = true;
        i += n;
    }
    if (std::count(used.begin(), used.end(), true) < 2)
        used[used[0] ? 1 : 0] = true;
    const Code code = random_code(r, used, 7);
    int last = 19;
    while (last > 4 && !code.size[static_cast<size_t>(kOrder[last - 1])])
        last--;
    out->put(static_cast<unsigned>(last - 4), 4);
    for (int i = 0; i < last; i++)
        out->put(static_cast<unsigned>(code.size[static_cast<size_t>(kOrder[i])]), 3);
    for (const Item& item : items) {
        out->code(code.value[static_cast<size_t>(item.symbol)], code.size[static_cast<size_t>(item.symbol)]);
        out->put(static_cast<unsigned>(item.extra), item.bits);
    }
}

std::string deflate(Random& r, const std::string& data)
{
    BitWriter out;
    std::map<std::string, size_t> seen; // where three bytes were last
    size_t at = 0;
    do {
        const size_t block = pick(r, 4) ? data.size() - at : pick(r, data.size() - at + 1);
        const size_t end = at + (pick(r, 6) ? block : std::min<size_t>(block, 65535));
        int kind = pick(r, 6) ? 2 : static_cast<int>(pick(r, 3));
        if (kind == 0 && end - at > 65535)
            kind = 1;
        const bool last = end == data.size() && pick(r, 5);
        out.put(last, 1);
        out.put(static_cast<unsigned>(kind), 2);
        if (kind == 0) {
            const unsigned n = static_cast<unsigned>(end - at);
            out.used = 0;
            for (const unsigned v : { n, ~n & 0xFFFF }) {
                out.out += static_cast<char>(v);
                out.out += static_cast<char>(v >> 8);
            }
            out.out.append(data, at, n);
            at = end;
            if (last)
                return out.out;
            continue;
        }
        std::vector<Token> tokens;
        std::vector<bool> literals(286), distances(30);
        while (at < end) {
            const std::string three = data.substr(at, 3);
            const auto found = seen.find(three);
            size_t size = 0, distance = 0;
            if (three.size() == 3 && found != seen.end() && at - found->second <= 32768 && pick(r, 10)) {
                distance = at - found->second;
                while (at + size < end && size < 258 && data[at + size] == data[at + size - distance])
                    size++;
            }
            if (three.size() == 3)
                seen[three] = at;
            if (size < 3) {
                const int c = static_cast<unsigned char>(data[at++]);
                tokens.push_back({ c, 0, -1, 0 });
                literals[static_cast<size_t>(c)] = true;
                continue;
            }
            int s = 28, d = 29;
            while (kLengthBase[s] > static_cast<int>(size))
                s--;
            while (kDistanceBase[d] > static_cast<int>(distance))
                d--;
            tokens.push_back({ 257 + s, static_cast<int>(size) - kLengthBase[s], d,
                               static_cast<int>(distance) - kDistanceBase[d] });
            literals[static_cast<size_t>(257 + s)] = distances[static_cast<size_t>(d)] = true;
            at += size;
        }
        literals[256] = true;
        Code literal, distance;
        if (kind == 1) {
            for (int i = 0; i < 288; i++)
                literal.size.push_back(i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8);
            distance.size.assign(32, 5);
            literal.assign();
            distance.assign();
        } else {
            literals[pick(r, 256)] = true; // two symbols at least
            literals[pick(r, 256)] = true;
            literal = random_code(r, literals, 15);
            distance = random_code(r, distances, 15);
            size_t n = 286, m = 30;
            while (n > 257 && !literal.size[n - 1] && pick(r, 50))
                n--;
            while (m > 1 && !distance.size[m - 1])
                m--;
            std::vector<int> sizes(literal.size.begin(), literal.size.begin() + static_cast<ptrdiff_t>(n));
            sizes.insert(sizes.end(), distance.size.begin(), distance.size.begin() + static_cast<ptrdiff_t>(m));
            out.put(static_cast<unsigned>(n - 257), 5);
            out.put(static_cast<unsigned>(m - 1), 5);
            write_lengths(r, &out, sizes);
        }
        tokens.push_back({ 256, 0, -1, 0 });
        for (const Token& t : tokens) {
            out.code(literal.value[static_cast<size_t>(t.symbol)], literal.size[static_cast<size_t>(t.symbol)]);
            if (t.distance < 0)
                continue;
            out.put(static_cast<unsigned>(t.extra), kLengthExtra[t.symbol - 257]);
            out.code(distance.value[static_cast<size_t>(t.distance)], distance.size[static_cast<size_t>(t.distance)]);
            out.put(static_cast<unsigned>(t.distance_extra), kDistanceExtra[t.distance]);
        }
        if (last)
            return out.out;
    } while (true);
}

namespace {
struct BitReader {
    const std::string& in;
    size_t at = 0; // bit
    bool failed = false;

    int bit()
    {
        if (at / 8 >= in.size()) {
            failed = true;
            return 0;
        }
        const int v = in[at / 8] >> (at % 8) & 1;
        at++;
        return v;
    }
    int bits(int n)
    {
        int v = 0;
        for (int i = 0; i < n; i++)
            v |= bit() << i;
        return v;
    }
    int symbol(const std::map<std::pair<int, unsigned>, int>& code)
    {
        unsigned v = 0;
        for (int n = 1; n <= 15 && !failed; n++) {
            v = v << 1 | static_cast<unsigned>(bit());
            const auto found = code.find({ n, v });
            if (found != code.end() && !failed)
                return found->second;
        }
        failed = true;
        return -1;
    }
};
}

// False if there are too many codes, or if some are missing and there is more than one.
static bool read_code(const std::vector<int>& sizes, std::map<std::pair<int, unsigned>, int>* out)
{
    Code code;
    code.size = sizes;
    code.assign();
    long long room = 1 << 15;
    int longest = 0;
    out->clear();
    for (size_t i = 0; i < sizes.size(); i++) {
        if (!sizes[i])
            continue;
        room -= 1LL << (15 - sizes[i]);
        longest = std::max(longest, sizes[i]);
        (*out)[{ sizes[i], code.value[i] }] = static_cast<int>(i);
    }
    return room == 0 || (room > 0 && longest <= 1);
}

bool inflate(const std::string& in, std::string* out, size_t most)
{
    BitReader r = { in };
    out->clear();
    for (bool last = false; !last;) {
        last = r.bit() != 0;
        const int kind = r.bits(2);
        if (r.failed || kind == 3)
            return false;
        if (kind == 0) {
            r.at = (r.at + 7) / 8 * 8;
            const int n = r.bits(16), other = r.bits(16);
            if (r.failed || n != (~other & 0xFFFF) || r.at / 8 + static_cast<size_t>(n) > in.size())
                return false;
            out->append(in, r.at / 8, static_cast<size_t>(n));
            r.at += static_cast<size_t>(n) * 8;
            continue;
        }
        std::map<std::pair<int, unsigned>, int> literals, distances;
        std::vector<int> sizes;
        if (kind == 1) {
            for (int i = 0; i < 288; i++)
                sizes.push_back(i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8);
            read_code(sizes, &literals);
            read_code(std::vector<int>(32, 5), &distances);
        } else {
            const int n = r.bits(5) + 257, m = r.bits(5) + 1, k = r.bits(4) + 4;
            if (n > 286 || m > 30)
                return false;
            std::vector<int> short_sizes(19);
            for (int i = 0; i < k; i++)
                short_sizes[static_cast<size_t>(kOrder[i])] = r.bits(3);
            std::map<std::pair<int, unsigned>, int> code;
            if (r.failed || !read_code(short_sizes, &code))
                return false;
            while (static_cast<int>(sizes.size()) < n + m) {
                const int s = r.symbol(code);
                if (r.failed || (s == 16 && sizes.empty()))
                    return false;
                const int times = s < 16 ? 1 : s == 16 ? 3 + r.bits(2) : s == 17 ? 3 + r.bits(3) : 11 + r.bits(7);
                sizes.insert(sizes.end(), static_cast<size_t>(times), s < 16 ? s : s == 16 ? sizes.back() : 0);
            }
            if (static_cast<int>(sizes.size()) > n + m || r.failed || !sizes[256])
                return false;
            if (!read_code({ sizes.begin(), sizes.begin() + n }, &literals) ||
                !read_code({ sizes.begin() + n, sizes.end() }, &distances))
                return false;
        }
        for (;;) {
            const int s = r.symbol(literals);
            if (r.failed || s > 285)
                return false;
            if (s == 256)
                break;
            if (s < 256) {
                *out += static_cast<char>(s);
            } else {
                const int size = kLengthBase[s - 257] + r.bits(kLengthExtra[s - 257]);
                const int d = r.symbol(distances);
                if (r.failed || d > 29)
                    return false;
                const size_t distance = static_cast<size_t>(kDistanceBase[d] + r.bits(kDistanceExtra[d]));
                if (r.failed || distance > out->size())
                    return false;
                for (int i = 0; i < size; i++)
                    *out += (*out)[out->size() - distance];
            }
            if (out->size() > most)
                return false;
        }
    }
    return !r.failed && out->size() <= most;
}

// ---- ZIP ----

static std::string number(uint64_t v, int bytes)
{
    std::string s;
    for (int i = 0; i < bytes; i++)
        s += static_cast<char>(v >> (8 * i));
    return s;
}

std::string crc32_bytes(const std::string& data)
{
    uint32_t c = 0xFFFFFFFF;
    for (const char byte : data) {
        c ^= static_cast<unsigned char>(byte);
        for (int i = 0; i < 8; i++)
            c = c & 1 ? c >> 1 ^ 0xEDB88320 : c >> 1;
    }
    return number(c ^ 0xFFFFFFFF, 4);
}

std::string zip(Random& r, const std::vector<Part>& parts, const ZipOptions& options)
{
    std::string out, list;
    for (const Part& part : parts) {
        const bool stored = options.stored || !pick(r, 6);
        const std::string data = stored ? part.data : deflate(r, part.data);
        const std::string crc = crc32_bytes(part.data);
        const std::string method = number(stored ? 0 : 8, 2);
        const uint64_t offset = out.size();
        const bool later = !pick(r, 4); // sizes after the data, as when it is written in one go
        const std::string sizes = number(data.size(), 4) + number(part.data.size(), 4);
        const std::string flags = number(later ? 8 : 0, 2);
        out += "PK\x03\x04" + number(20, 2) + flags + method + number(0, 4) +
               (later ? std::string(12, '\0') : crc + sizes) + number(part.name.size(), 2) + number(4, 2) +
               part.name + number(0x9999, 2) + number(0, 2) + data;
        if (later)
            out += "PK\x07\x08" + crc + sizes;
        const std::string big(4, '\xFF');
        const std::string extra = options.zip64 ? number(1, 2) + number(24, 2) + number(part.data.size(), 8) +
                                                      number(data.size(), 8) + number(offset, 8)
                                                : "";
        list += "PK\x01\x02" + number(20, 2) + number(20, 2) + flags + method + number(0, 4) + crc +
                (options.zip64 ? big + big : sizes) + number(part.name.size(), 2) + number(extra.size(), 2) +
                number(0, 2) + number(0, 8) + (options.zip64 ? big : number(offset, 4)) + part.name + extra;
    }
    const uint64_t start = out.size(), n = parts.size();
    out += list;
    if (options.zip64) {
        const uint64_t record = out.size();
        out += "PK\x06\x06" + number(44, 8) + number(45, 2) + number(45, 2) + number(0, 8) + number(n, 8) +
               number(n, 8) + number(list.size(), 8) + number(start, 8);
        out += "PK\x06\x07" + number(0, 4) + number(record, 8) + number(1, 4);
        out += "PK\x05\x06" + number(0, 4) + std::string(12, '\xFF');
    } else {
        out += "PK\x05\x06" + number(0, 4) + number(n, 2) + number(n, 2) + number(list.size(), 4) +
               number(start, 4);
    }
    return out + number(options.comment.size(), 2) + options.comment;
}

// ---- Workbook ----

std::string escape(const std::string& s)
{
    std::string out;
    for (const char c : s) {
        if (c == '&')
            out += "&amp;";
        else if (c == '<')
            out += "&lt;";
        else if (c == '>')
            out += "&gt;";
        else if (c == '"')
            out += "&quot;";
        else if (c == '\r')
            out += "_x000D_"; // XML would read it as a line break
        else
            out += c;
    }
    return out;
}

std::string column_name(size_t column)
{
    std::string s;
    for (column++; column; column = (column - 1) / 26)
        s.insert(s.begin(), static_cast<char>('A' + (column - 1) % 26));
    return s;
}

std::string serial(const std::string& date, bool from_1904)
{
    int y = 0, m = 0, d = 0, h = 0, mi = 0;
    double s = 0;
    long days = 0;
    std::string clock = date;
    if (date.size() >= 10 && date[4] == '-') {
        sscanf(date.c_str(), "%d-%d-%d", &y, &m, &d);
        clock = date.size() > 11 ? date.substr(11) : "";
        static const int kDays[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
        for (int i = 1900; i < y; i++)
            days += (i % 4 == 0 && i % 100) || i % 400 == 0 || i == 1900 ? 366 : 365;
        for (int i = 1; i < m; i++)
            days += kDays[i - 1] + (i == 2 && ((y % 4 == 0 && y % 100) || y % 400 == 0 || y == 1900));
        days += d - (from_1904 ? 1462 : 0);
    }
    if (!clock.empty())
        sscanf(clock.c_str(), "%d:%d:%lf", &h, &mi, &s);
    char out[64];
    snprintf(out, sizeof(out), "%.15g", static_cast<double>(days) + (h * 3600 + mi * 60 + s) / 86400);
    return out;
}

static std::string text_xml(Random& r, const std::string& s, bool plain)
{
    const auto t = [&](const std::string& piece) {
        if (!plain && !pick(r, 9) && piece.find("]]>") == std::string::npos &&
            piece.find('\r') == std::string::npos)
            return "<t xml:space=\"preserve\"><![CDATA[" + piece + "]]></t>";
        std::string text = escape(piece);
        if (!plain && !pick(r, 9) && !piece.empty() && static_cast<unsigned char>(piece[0]) < 128 && piece[0] != '\r') {
            char coded[16];
            snprintf(coded, sizeof(coded), pick(r, 2) ? "&#%d;" : "&#x%X;", piece[0]);
            text = coded + escape(piece.substr(1));
        }
        return (text.empty() && pick(r, 2) ? "<t/>" : "<t xml:space=\"preserve\">" + text + "</t>");
    };
    if (plain || pick(r, 4))
        return t(s);
    size_t cut = pick(r, s.size() + 1);
    while (cut < s.size() && (s[cut] & 0xC0) == 0x80)
        cut++;
    return "<r><rPr><b/><sz val=\"11\"/></rPr>" + t(s.substr(0, cut)) + "</r><r>" + t(s.substr(cut)) +
           "</r><rPh sb=\"0\" eb=\"1\"><t>no</t></rPh><phoneticPr fontId=\"1\"/>";
}

std::vector<Part> parts(Random& r, const Book& book)
{
    const bool plain = book.plain;
    const std::string p = plain || pick(r, 3) ? "" : "x:"; // prefix of every element
    const std::string open = "<" + p, close = "</" + p;
    const std::string space = "http://schemas.openxmlformats.org/spreadsheetml/2006/main";
    const std::string strict = "http://purl.oclc.org/ooxml/officeDocument/relationships/";
    const std::string types = plain || pick(r, 3)
                                  ? "http://schemas.openxmlformats.org/officeDocument/2006/relationships/"
                                  : strict;
    const std::string start = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\r\n";
    const std::string main = (p.empty() ? "xmlns=\"" : "xmlns:x=\"") + space + "\" xmlns:r=\"rel\"";
    const auto prefixed = [&](std::string xml) { // the elements of a text
        for (size_t i = 0; !p.empty() && (i = xml.find('<', i)) != std::string::npos; i++) {
            if (xml.compare(i, 9, "<![CDATA[") == 0)
                i = xml.find("]]>", i);
            else if (xml.compare(i, 4, "<!--") == 0)
                i = xml.find("-->", i);
            else
                xml.insert(i + (xml[i + 1] == '/' ? 2 : 1), p);
        }
        return xml;
    };
    const std::string folder = plain || pick(r, 3) ? "xl/" : "otra/";
    const std::string absolute = plain || pick(r, 3) ? "" : "/" + folder;

    std::map<std::string, size_t> shared;
    std::vector<std::string> strings;
    std::vector<Part> out;
    std::string sheets, relations;
    // Styles: 0 General, 1 a built-in date, 2 a date of its own, 3 a time, 4 a number, 5 more than a day.
    const std::string styles =
        start + open + "styleSheet " + main + ">" +
        prefixed("<numFmts count=\"4\"><numFmt numFmtId=\"200\" formatCode=\"[$-409]dd/mm/yyyy\\ hh:mm;@\"/>"
                 "<numFmt numFmtId=\"164\" formatCode=\"h:mm:ss AM/PM\"/>"
                 "<numFmt numFmtId=\"165\" formatCode=\"#,##0.00\\ &quot;days&quot;;[Red]-0\"/>"
                 "<numFmt numFmtId=\"166\" formatCode=\"[h]:mm:ss\"/></numFmts>"
                 "<cellStyleXfs count=\"1\"><xf numFmtId=\"14\"/></cellStyleXfs>"
                 "<cellXfs count=\"6\"><xf numFmtId=\"0\"/><xf numFmtId=\"14\" applyNumberFormat=\"1\"/>"
                 "<xf numFmtId=\"200\"><alignment horizontal=\"left\"/></xf><xf numFmtId=\"164\"/>"
                 "<xf numFmtId=\"165\"/><xf numFmtId=\"166\"/></cellXfs>") +
        close + "styleSheet>";

    for (size_t i = 0; i < book.sheets.size(); i++) {
        const Sheet& sheet = book.sheets[i];
        const std::string id = "rId" + std::to_string(i + 1), file = "worksheets/sheet" + std::to_string(i + 1) + ".xml";
        sheets += "<sheet name=\"" + escape(sheet.name) + "\" sheetId=\"" + std::to_string(i + 1) + "\"" +
                  (sheet.state.empty() ? "" : " state=\"" + sheet.state + "\"") + " r:id=\"" + id + "\"/>";
        relations += "<Relationship Id=\"" + id + "\" Type=\"" + types + "worksheet\" Target=\"" + absolute + file + "\"/>";
        if (!sheet.xml.empty()) {
            out.push_back({ folder + file, start + sheet.xml });
            continue;
        }
        const bool references = plain || pick(r, 4);
        std::string xml;
        for (size_t row = 0; row < sheet.cells.size(); row++) {
            const std::string n = std::to_string(row + 1);
            std::string cells;
            size_t last = 0; // cells written
            for (size_t column = 0; column < sheet.cells[row].size(); column++) {
                const naive::Cell& cell = sheet.cells[row][column];
                if (cell.text.empty() && references && pick(r, 4))
                    continue;
                std::string c = "<c";
                if (references || last < column)
                    c += " r=\"" + column_name(column) + n + "\"";
                last = column + 1;
                if (cell.text.empty()) {
                    cells += c + (pick(r, 2) ? " s=\"1\"/>" : "></c>");
                    continue;
                }
                const std::string formula = !plain && !pick(r, 6) ? "<f>A1&amp;&quot;&lt;&quot;</f>" : "";
                switch (cell.kind) {
                case 'b':
                    c += " t=\"b\">" + formula + "<v>" + (cell.text == "TRUE" ? "1" : "0") + "</v>";
                    break;
                case 'n':
                    c += (pick(r, 2) ? " s=\"4\">" : !plain && pick(r, 2) ? " t=\"n\">" : ">") + formula + "<v>" + cell.text + "</v>";
                    break;
                case 'd': {
                    const bool only_time = cell.text[2] == ':';
                    if (!plain && !only_time && !pick(r, 5)) {
                        std::string iso = cell.text;
                        if (iso.size() > 10)
                            iso[10] = 'T';
                        c += " t=\"d\"><v>" + iso + "</v>";
                    } else {
                        // With days, a format of only the time does not hide them.
                        c += (only_time || (cell.text.size() > 10 && !pick(r, 4)) ? " s=\"3\">"
                              : pick(r, 2)                                         ? " s=\"1\">"
                                                                                   : " s=\"2\">") + formula + "<v>" +
                             serial(cell.text, book.from_1904) + "</v>";
                    }
                    break;
                }
                default: {
                    const size_t way = plain ? 0 : pick(r, 6);
                    if (way == 1) {
                        c += " t=\"inlineStr\"><is>" + text_xml(r, cell.text, plain) + "</is>";
                    } else if (way == 2) {
                        c += " t=\"str\"><f>A1</f><v>" + escape(cell.text) + "</v>";
                    } else {
                        const auto [at, is_new] = shared.insert({ cell.text, strings.size() });
                        if (is_new)
                            strings.push_back(cell.text);
                        c += " t=\"s\"><v>" + std::to_string(at->second) + "</v>";
                    }
                }
                }
                cells += c + "</c>";
            }
            if (static_cast<int>(row) == sheet.no_value)
                cells += "<c r=\"" + column_name(sheet.cells[row].size()) + n + "\"><f>A1</f></c>";
            if (cells.empty() && references && pick(r, 3))
                continue;
            xml += "<row" + (references ? " r=\"" + n + "\" spans=\"1:9\"" : std::string()) +
                   (cells.empty() && pick(r, 2) ? "/>" : ">" + cells + "</row>");
            if (!plain && !pick(r, 9))
                xml += "\n  <!-- <row> -->";
        }
        const std::string before = plain ? "" : "<dimension ref=\"A1\"/><sheetViews><sheetView workbookViewId=\"0\"/></sheetViews>";
        out.push_back({ folder + file, start + open + "worksheet " + main + ">" + prefixed(before + "<sheetData>") +
                                           prefixed(xml) + prefixed("</sheetData><pageMargins left=\"1\"/>") + close + "worksheet>" });
    }

    std::string text;
    for (const std::string& s : strings)
        text += "<si>" + text_xml(r, s, plain) + "</si>";
    if (!strings.empty()) {
        out.push_back({ folder + "sharedStrings.xml", start + open + "sst " + main + " count=\"9\" uniqueCount=\"9\">" +
                                                          prefixed(text) + close + "sst>" });
        relations += "<Relationship Type=\"" + types + "sharedStrings\" Target=\"" + absolute + "sharedStrings.xml\" Id=\"s1\"/>";
    }
    out.push_back({ folder + "styles.xml", styles });
    relations += "<Relationship Id=\"s2\" Type=\"" + types + "styles\" Target=\"" + absolute + "styles.xml\"/>";
    relations += "<Relationship Id=\"s3\" Type=\"" + types + "theme\" Target=\"../missing.xml\"/>";
    out.push_back({ folder + "workbook.xml",
                    start + open + "workbook " + main + ">" +
                        prefixed(book.from_1904 ? "<workbookPr date1904=\"1\"/>" : "<workbookPr/>") +
                        prefixed("<sheets>" + sheets + "</sheets><calcPr calcId=\"1\"/>") + close + "workbook>" });
    const std::string packages = "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">";
    out.push_back({ folder + "_rels/workbook.xml.rels", start + packages + relations + "</Relationships>" });
    out.push_back({ "_rels/.rels", start + packages + "<Relationship Id=\"rId1\" Type=\"" + types + "officeDocument\" Target=\"" +
                                       (plain || pick(r, 2) ? "" : "/") + folder + "workbook.xml\"/></Relationships>" });
    out.push_back({ "[Content_Types].xml", start + "<Types/>" });
    if (!plain)
        std::shuffle(out.begin(), out.end(), r);
    return out;
}

std::string write(Random& r, const Book& book)
{
    ZipOptions options;
    options.stored = !pick(r, 3);
    options.zip64 = !book.plain && !pick(r, 5);
    if (!book.plain && !pick(r, 5))
        options.comment = std::string(pick(r, 300), 'P');
    return zip(r, parts(r, book), options);
}

} // namespace books
