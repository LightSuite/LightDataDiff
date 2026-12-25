#include "xml.h"

#include <emmintrin.h>
#include <intrin.h>

namespace ldd {

static bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

// First `<` from p, or `end`. There are kPad bytes after it.
static const char* find_tag(const char* p, const char* end)
{
    const __m128i wanted = _mm_set1_epi8('<');
    for (; p < end; p += 16) {
        const int bits =
            _mm_movemask_epi8(_mm_cmpeq_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p)), wanted));
        if (bits) {
            unsigned long i;
            _BitScanForward(&i, static_cast<unsigned long>(bits));
            return p + i < end ? p + i : end;
        }
    }
    return end;
}

Status XmlReader::open(const Zip& zip, const Zip::Entry& entry, u64 max_size, const Job& job)
{
    token_ = Token::End;
    depth_ = 0;
    close_next_ = closed_ = in_data_ = started_ = false;
    bad_ = 0;
    Status status = part_.open(zip, entry, max_size, job);
    if (status == Status::Ok)
        status = need(200);
    if (status != Status::Ok)
        return status;
    std::string_view here(part_.p, static_cast<size_t>(part_.end - part_.p));
    if (here.substr(0, 3) == "\xEF\xBB\xBF") {
        part_.p += 3;
        here.remove_prefix(3);
    }
    // UTF-16 is allowed, but no known program writes it.
    const std::string_view mark = here.substr(0, 2);
    if (mark == "\xFF\xFE" || mark == "\xFE\xFF" || mark.find('\0') != std::string_view::npos)
        return Status::BadXmlEncoding;
    if (here.substr(0, 5) == "<?xml") {
        here = here.substr(0, here.find("?>"));
        const size_t at = here.find("encoding");
        if (at != std::string_view::npos) {
            const size_t quote = here.find_first_of("\"'", at);
            here = quote == std::string_view::npos ? std::string_view() : here.substr(quote);
            if (here.size() < 6 || (here[1] | 32) != 'u' || (here[2] | 32) != 't' ||
                (here[3] | 32) != 'f' || here[4] != '-' || here[5] != '8')
                return Status::BadXmlEncoding;
        }
    }
    return Status::Ok;
}

// Tries to have that many bytes. At the end of the part there can be fewer.
Status XmlReader::need(size_t bytes)
{
    while (static_cast<size_t>(part_.end - part_.p) < bytes && !part_.finished) {
        const Status status = part_.more();
        if (status != Status::Ok)
            return status;
    }
    return Status::Ok;
}

// Moves to after `what`, skipping everything before.
Status XmlReader::find(std::string_view what, bool* found)
{
    for (;;) {
        const std::string_view here(part_.p, static_cast<size_t>(part_.end - part_.p));
        const size_t at = here.find(what);
        *found = at != std::string_view::npos;
        if (*found) {
            part_.p += at + what.size();
            return Status::Ok;
        }
        if (part_.finished)
            return Status::Ok;
        if (here.size() >= what.size())
            part_.p = part_.end - (what.size() - 1);
        const Status status = part_.more();
        if (status != Status::Ok)
            return status;
    }
}

Status XmlReader::next()
{
    if (closed_) {
        depth_--;
        closed_ = false;
    }
    if (close_next_) {
        close_next_ = false;
        closed_ = true;
        token_ = Token::Close;
        return Status::Ok;
    }
    for (;;) {
        Status status = need(1);
        if (status != Status::Ok)
            return status;
        if (part_.p == part_.end) {
            token_ = Token::End;
            return depth_ || !started_ || in_data_ ? Status::Damaged : Status::Ok;
        }
        if (in_data_ || *part_.p != '<') {
            // Text up to the next tag, or a piece if it is very long.
            const char* stop;
            size_t after = 0;
            for (;;) {
                const std::string_view here(part_.p, static_cast<size_t>(part_.end - part_.p));
                bool whole;
                if (in_data_) {
                    const size_t at = here.find("]]>");
                    whole = at != std::string_view::npos;
                    stop = whole ? part_.p + at : part_.end;
                } else {
                    stop = find_tag(part_.p, part_.end);
                    whole = stop < part_.end;
                }
                if (whole) {
                    after = in_data_ ? 3 : 0;
                    break;
                }
                if (part_.finished) {
                    if (in_data_)
                        return Status::Damaged;
                    break;
                }
                if (here.size() >= kLongText) {
                    stop -= 16; // what could be cut: an entity, a line break or the end of the data
                    for (int i = 0; i < 16 && *stop != '&' && *stop != '\r'; i++)
                        stop++;
                    if (in_data_) {
                        stop = part_.end - 2;
                        stop -= stop[-1] == '\r';
                    }
                    break;
                }
                status = part_.more();
                if (status != Status::Ok)
                    return status;
            }
            text_ = { part_.p, static_cast<size_t>(stop - part_.p) };
            raw_ = in_data_;
            part_.p = stop + after;
            if (after)
                in_data_ = false;
            if (!depth_) { // only spaces can be outside of the main element
                for (const char c : text_) {
                    if (!is_space(c))
                        return Status::Damaged;
                }
                continue;
            }
            if (text_.empty())
                continue;
            token_ = Token::Text;
            return Status::Ok;
        }
        status = need(9);
        if (status != Status::Ok)
            return status;
        const std::string_view here(part_.p, static_cast<size_t>(part_.end - part_.p));
        bool found = true;
        if (here.size() < 3)
            return Status::Damaged;
        if (here[1] == '?') {
            status = find("?>", &found);
        } else if (here[1] == '!') {
            if (here.substr(0, 4) == "<!--") {
                part_.p += 4;
                status = find("-->", &found);
            } else if (here.substr(0, 9) == "<![CDATA[" && depth_) {
                part_.p += 9;
                in_data_ = true;
            } else {
                return Status::Damaged; // a DTD is never accepted
            }
        } else {
            return tag();
        }
        if (status != Status::Ok)
            return status;
        if (!found)
            return Status::Damaged;
    }
}

Status XmlReader::tag()
{
    // To its end, that is not a > inside of quotes.
    const char* p;
    for (size_t at = 1;;) {
        char quote = 0;
        const char* const end = part_.end;
        for (p = part_.p + at; p < end; p++) {
            const char c = *p;
            if (quote) {
                if (c == quote)
                    quote = 0;
            } else if (c == '>') {
                break;
            } else if (c == '"' || c == '\'') {
                quote = c;
            } else if (c == '<') {
                return Status::Damaged;
            }
        }
        if (p < end)
            break;
        if (part_.finished)
            return Status::Damaged;
        const Status status = part_.more(); // from the start again: a tag is hardly ever cut
        if (status != Status::Ok)
            return status;
    }
    const char* from = part_.p + 1;
    const char* to = p;
    part_.p = p + 1;
    const bool close = *from == '/';
    from += close;
    const char* name_end = from;
    const char* local = from;
    u32 hash = 0;
    for (; name_end < to && !is_space(*name_end) && *name_end != '/'; name_end++) {
        hash = (hash ^ static_cast<u8>(*name_end)) * 0x01000193;
        if (*name_end == ':')
            local = name_end + 1;
    }
    name_ = { local, static_cast<size_t>(name_end - local) };
    if (name_.empty())
        return Status::Damaged;
    if (close) {
        if (!depth_ || open_[depth_ - 1] != hash)
            return Status::Damaged;
        token_ = Token::Close;
        closed_ = true;
        return Status::Ok;
    }
    close_next_ = to[-1] == '/';
    attributes_ = name_end;
    attributes_end_ = to - close_next_;
    if (!depth_ && started_)
        return Status::Damaged;
    if (depth_ == kMaxXmlLevels)
        return Status::TooManyLevels;
    started_ = true;
    open_[depth_++] = hash;
    token_ = Token::Open;
    return Status::Ok;
}

bool XmlReader::attribute(std::string_view* name, std::string_view* value)
{
    const char* p = attributes_;
    const char* const end = attributes_end_;
    while (p < end && is_space(*p))
        p++;
    const char* const from = p;
    while (p < end && *p != '=' && !is_space(*p))
        p++;
    *name = { from, static_cast<size_t>(p - from) };
    while (p < end && *p != '"' && *p != '\'')
        p++;
    if (p >= end)
        return false;
    const char quote = *p++;
    const char* const text = p;
    while (p < end && *p != quote)
        p++;
    *value = { text, static_cast<size_t>(p - text) };
    attributes_ = p < end ? p + 1 : end;
    return true;
}

Status XmlReader::child(u32 parent, bool* found)
{
    for (;;) {
        const Status status = next();
        if (status != Status::Ok)
            return status;
        *found = token_ == Token::Open && depth_ == parent + 1;
        if (*found || token_ == Token::End || (token_ == Token::Close && depth_ == parent))
            return Status::Ok;
    }
}

Status XmlReader::content(u32 depth, Array<char>* out)
{
    for (;;) {
        const Status status = next();
        if (status != Status::Ok)
            return status;
        if (token_ == Token::Close && depth_ == depth)
            return Status::Ok;
        if (token_ == Token::Text && depth_ == depth && !append_xml(text_, raw_, out, &bad_))
            return Status::NoMemory;
    }
}

Status XmlReader::finish()
{
    while (!part_.finished) {
        part_.p = part_.end;
        const Status status = part_.more();
        if (status != Status::Ok)
            return status;
    }
    return Status::Ok;
}

// ---- Text ----

static bool is_character(u32 c) { return c && c < 0x110000 && (c < 0xD800 || c > 0xDFFF); }

// What is between & and ; or 0 if it means nothing.
static u32 entity(std::string_view s)
{
    if (s == "amp")
        return '&';
    if (s == "lt")
        return '<';
    if (s == "gt")
        return '>';
    if (s == "quot")
        return '"';
    if (s == "apos")
        return '\'';
    if (s.size() < 2 || s[0] != '#')
        return 0;
    const bool hex = s[1] == 'x';
    u32 c = 0;
    if (hex && s.size() < 3)
        return 0;
    for (size_t i = hex ? 2 : 1; i < s.size(); i++) {
        const char d = s[i], low = static_cast<char>(d | 32);
        const u32 v = d >= '0' && d <= '9' ? d - '0' : hex && low >= 'a' && low <= 'f' ? low - 'a' + 10 : 99;
        if (v == 99 || c > 0x110000)
            return 0;
        c = c * (hex ? 16 : 10) + v;
    }
    return is_character(c) ? c : 0;
}

bool append_xml(std::string_view s, bool raw, Array<char>* out, u64* bad)
{
    const size_t before = out->size();
    if (!out->resize(before + s.size() + 2)) // it never grows, but for the mark of a bad character
        return false;
    char* to = out->data() + before;
    const char* p = s.data();
    const char* const end = p + s.size();
    while (p < end) {
        const char c = *p;
        if (static_cast<u8>(c) >= 0xF8) { // never in UTF-8: the table uses them for itself
            *to++ = '?'; // counted by PartReader
            p++;
        } else if (c == '\r') { // XML reads every line break as \n
            *to++ = '\n';
            p += p + 1 < end && p[1] == '\n' ? 2 : 1;
        } else if (c == '&' && !raw) {
            const char* stop = p + 1;
            while (stop < end && *stop != ';' && stop - p < 12)
                stop++;
            const u32 found = stop < end && *stop == ';'
                                  ? entity({ p + 1, static_cast<size_t>(stop - p - 1) })
                                  : 0;
            if (found) {
                to = put_utf8(to, found);
                p = stop + 1;
            } else {
                *to++ = '&'; // left as it is
                p++;
                ++*bad;
            }
        } else {
            *to++ = c;
            p++;
        }
    }
    return out->resize(static_cast<size_t>(to - out->data()));
}

static bool escape_at(const char* p, const char* end, u32* unit)
{
    if (end - p < 7 || p[0] != '_' || p[1] != 'x' || p[6] != '_')
        return false;
    *unit = 0;
    for (int i = 2; i < 6; i++) {
        const char low = static_cast<char>(p[i] | 32);
        if (p[i] >= '0' && p[i] <= '9')
            *unit = *unit * 16 + (p[i] - '0');
        else if (low >= 'a' && low <= 'f')
            *unit = *unit * 16 + (low - 'a' + 10);
        else
            return false;
    }
    return true;
}

size_t resolve_escapes(char* s, size_t size, u64* bad)
{
    const size_t first = std::string_view(s, size).find("_x");
    if (first == std::string_view::npos)
        return size;
    const char* p = s + first;
    const char* const end = s + size;
    char* to = s + first;
    while (p < end) {
        u32 c, low;
        if (!escape_at(p, end, &c)) {
            *to++ = *p++;
            continue;
        }
        p += 7;
        if (c >= 0xD800 && c < 0xDC00 && escape_at(p, end, &low) && low >= 0xDC00 && low < 0xE000) {
            c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
            p += 7;
        }
        if (!is_character(c)) {
            c = '?';
            ++*bad;
        }
        to = put_utf8(to, c);
    }
    return static_cast<size_t>(to - s);
}

} // namespace ldd
