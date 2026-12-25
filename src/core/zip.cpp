#include "zip.h"

#include <algorithm>
#include <emmintrin.h>

namespace ldd {

static u32 get16(const char* p)
{
    u16 v;
    memcpy(&v, p, 2);
    return v;
}

static u32 get32(const char* p)
{
    u32 v;
    memcpy(&v, p, 4);
    return v;
}

static u64 get64(const void* p)
{
    u64 v;
    memcpy(&v, p, 8);
    return v;
}

// ---- Inflate ----

// An entry of a table: bits 0-7, how many bits to drop; 8-15, extra bits or what it is; 16-31, value.
static constexpr u32 kLiteral = 0x8000, kEndOfBlock = 0x4000, kSubtable = 0x2000, kInvalid = 0x1000;

static constexpr u16 kLengthBase[29] = { 3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                         31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
static constexpr u8 kLengthExtra[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                         2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
static constexpr u16 kDistanceBase[30] = { 1,   2,   3,   4,   5,   7,    9,    13,   17,   25,
                                           33,  49,  65,  97,  129, 193,  257,  385,  513,  769,
                                           1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };

static u32 literal_entry(u32 symbol)
{
    if (symbol < 256)
        return symbol << 16 | kLiteral;
    if (symbol == 256)
        return kEndOfBlock;
    if (symbol > 285)
        return kInvalid;
    return u32(kLengthBase[symbol - 257]) << 16 | u32(kLengthExtra[symbol - 257]) << 8;
}

static u32 distance_entry(u32 symbol)
{
    if (symbol > 29)
        return kInvalid;
    return u32(kDistanceBase[symbol]) << 16 | (symbol < 4 ? 0 : symbol / 2 - 1) << 8;
}

static u32 plain_entry(u32 symbol) { return symbol << 16; }

static u32 reversed(u32 code, u32 size)
{
    u32 out = 0;
    for (; size; size--, code >>= 1)
        out = out << 1 | (code & 1);
    return out;
}

// Codes longer than `primary` bits continue in a second table, all of the same size.
static bool build_table(const u8* lengths, u32 symbols, u32 primary, u32 (*entry)(u32), u32* table)
{
    u32 counts[16] = {};
    for (u32 i = 0; i < symbols; i++)
        counts[lengths[i]]++;
    counts[0] = 0;
    u32 longest = 15;
    while (longest && !counts[longest])
        longest--;
    u32 next[16] = {}, code = 0;
    long long left = 1; // codes without a symbol
    for (u32 size = 1; size < 16; size++) {
        code = (code + counts[size - 1]) << 1;
        next[size] = code;
        left = left * 2 - counts[size];
        if (left < 0)
            return false;
    }
    if (left > 0 && longest > 1) // like zlib: only a single code can be incomplete
        return false;

    for (u32 i = 0; i < 1u << primary; i++)
        table[i] = kInvalid;
    const u32 sub_bits = longest > primary ? longest - primary : 0;
    u32 used = 1 << primary;
    for (u32 symbol = 0; symbol < symbols; symbol++) {
        const u32 size = lengths[symbol];
        if (!size)
            continue;
        const u32 at = reversed(next[size]++, size);
        const u32 value = entry(symbol);
        if (size <= primary) {
            for (u32 i = at; i < 1u << primary; i += 1u << size)
                table[i] = value | size;
            continue;
        }
        u32& first = table[at & ((1u << primary) - 1)];
        if (first == kInvalid) {
            first = used << 16 | kSubtable | sub_bits << 8 | primary;
            used += 1u << sub_bits; // complete codes: every one of these has two symbols or more
        }
        u32* const sub = table + (first >> 16);
        for (u32 i = at >> primary; i < 1u << sub_bits; i += 1u << (size - primary))
            sub[i] = value | (size - primary);
    }
    return true;
}

void Inflater::start(const char* in, size_t size)
{
    in_ = reinterpret_cast<const u8*>(in);
    end_ = in_ + size;
    bits_ = 0;
    count_ = 0;
    state_ = State::Header;
    last_ = fixed_ = false;
    total_ = 0;
}

// Leaves 56 bits or more. Reads at most 8 bytes after in_, that never goes far beyond the end.
void Inflater::refill()
{
    bits_ |= get64(in_) << count_;
    in_ += (63 - count_) >> 3;
    count_ |= 56;
}

u32 Inflater::take(u32 bits)
{
    const u32 v = static_cast<u32>(bits_ & ((u64(1) << bits) - 1));
    bits_ >>= bits;
    count_ -= bits;
    return v;
}

bool Inflater::stored_block()
{
    take(count_ & 7);
    in_ -= count_ / 8; // gives back the whole bytes
    bits_ = 0;
    count_ = 0;
    if (in_ > end_ || end_ - in_ < 4)
        return false;
    const u32 sizes = get32(reinterpret_cast<const char*>(in_));
    in_ += 4;
    stored_ = sizes & 0xFFFF;
    return stored_ == (~sizes >> 16) && stored_ <= static_cast<size_t>(end_ - in_);
}

void Inflater::fixed_codes()
{
    if (fixed_) // a file can have millions of empty blocks
        return;
    fixed_ = true;
    u8 lengths[288];
    for (u32 i = 0; i < 288; i++)
        lengths[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
    build_table(lengths, 288, kLiteralBits, literal_entry, literals_);
    memset(lengths, 5, 32);
    build_table(lengths, 32, kDistanceBits, distance_entry, distances_);
}

bool Inflater::dynamic_codes()
{
    static constexpr u8 kOrder[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
    refill();
    const u32 literals = take(5) + 257, distances = take(5) + 1, codes = take(4) + 4;
    if (literals > 286 || distances > 30)
        return false;
    u8 lengths[286 + 30 + 138] = {};
    for (u32 i = 0; i < codes; i++) {
        refill();
        lengths[kOrder[i]] = static_cast<u8>(take(3));
    }
    u32 table[1 << 7];
    if (!build_table(lengths, 19, 7, plain_entry, table))
        return false;
    memset(lengths, 0, 19);
    const u32 total = literals + distances;
    for (u32 i = 0; i < total;) {
        refill();
        if (in_ > end_ + 8)
            return false;
        const u32 e = table[bits_ & 127];
        if (e & kInvalid)
            return false;
        take(e & 0xFF);
        const u32 symbol = e >> 16;
        if (symbol < 16) {
            lengths[i++] = static_cast<u8>(symbol);
            continue;
        }
        if (symbol == 16 && !i)
            return false;
        const u8 value = symbol == 16 ? lengths[i - 1] : 0;
        const u32 times = symbol == 16 ? 3 + take(2) : symbol == 17 ? 3 + take(3) : 11 + take(7);
        if (i + times > total)
            return false;
        memset(lengths + i, value, times);
        i += times;
    }
    if (!lengths[256])
        return false;
    fixed_ = false;
    return build_table(lengths, literals, kLiteralBits, literal_entry, literals_) &&
           build_table(lengths + literals, distances, kDistanceBits, distance_entry, distances_);
}

static void copy_match(u8* to, u32 distance, u32 size)
{
    const u8* from = to - distance;
    u8* const end = to + size;
    if (distance >= 16) {
        do {
            _mm_storeu_si128(reinterpret_cast<__m128i*>(to),
                             _mm_loadu_si128(reinterpret_cast<const __m128i*>(from)));
            to += 16;
            from += 16;
        } while (to < end);
    } else if (distance >= 8) {
        do {
            memcpy(to, from, 8);
            to += 8;
            from += 8;
        } while (to < end);
    } else {
        do
            *to++ = *from++;
        while (to < end);
    }
}

// Until the end of the block or until `limit`, that has kSlack bytes after it.
bool Inflater::decode(u8** to, u8* limit)
{
    u8* out = *to;
    const u8* const start = out - total_; // only to measure
    const u8* in = in_;
    const u8* const stop = end_ + 8;
    u64 bits = bits_;
    u32 count = count_;
    const auto fill = [&] {
        bits |= get64(in) << count;
        in += (63 - count) >> 3;
        count |= 56;
    };
    const auto drop = [&](u32 n) {
        bits >>= n;
        count -= n;
    };
    const auto literal = [&] {
        u32 e = literals_[bits & ((1 << kLiteralBits) - 1)];
        if (e & kSubtable) {
            drop(kLiteralBits);
            e = literals_[(e >> 16) + (bits & ((1u << (e >> 8 & 15)) - 1))];
        }
        drop(e & 0xFF);
        return e;
    };
    bool ok = false;
    for (;;) {
        if (out >= limit) {
            ok = true;
            break;
        }
        if (in > stop)
            break;
        fill();
        u32 e = literal(); // 15 bits at most, so three of them fit
        if (e & kLiteral) {
            *out++ = static_cast<u8>(e >> 16);
            e = literal();
            if (e & kLiteral) {
                *out++ = static_cast<u8>(e >> 16);
                e = literal();
                if (e & kLiteral) {
                    *out++ = static_cast<u8>(e >> 16);
                    continue;
                }
            }
        }
        if (e & (kEndOfBlock | kInvalid)) {
            if (e & kInvalid)
                break;
            state_ = last_ ? State::Done : State::Header;
            ok = true;
            break;
        }
        u32 extra = e >> 8 & 15;
        const u32 size = (e >> 16) + static_cast<u32>(bits & ((1u << extra) - 1));
        drop(extra);
        fill();
        e = distances_[bits & ((1 << kDistanceBits) - 1)];
        if (e & kSubtable) {
            drop(kDistanceBits);
            e = distances_[(e >> 16) + (bits & ((1u << (e >> 8 & 15)) - 1))];
        }
        if (e & kInvalid)
            break;
        drop(e & 0xFF);
        extra = e >> 8 & 15;
        const u32 distance = (e >> 16) + static_cast<u32>(bits & ((1u << extra) - 1));
        drop(extra);
        if (distance > static_cast<size_t>(out - start))
            break;
        copy_match(out, distance, size);
        out += size;
    }
    in_ = in;
    bits_ = bits;
    count_ = count;
    *to = out;
    return ok;
}

bool Inflater::run(char* to, size_t room, size_t* written)
{
    u8* const from = reinterpret_cast<u8*>(to);
    u8* out = from;
    u8* const limit = from + room - kSlack;
    for (u32 blocks = 0; out < limit && state_ != State::Done && blocks < kBlocksAtOnce;) {
        const u8* const before = out;
        switch (state_) {
        case State::Header:
            if (in_ > end_ + 8)
                return false;
            blocks++;
            refill();
            last_ = take(1) != 0;
            switch (take(2)) {
            case 0:
                if (!stored_block())
                    return false;
                state_ = State::Stored;
                break;
            case 1:
                fixed_codes();
                state_ = State::Codes;
                break;
            case 2:
                if (!dynamic_codes())
                    return false;
                state_ = State::Codes;
                break;
            default:
                return false;
            }
            break;
        case State::Stored: {
            const size_t fits = static_cast<size_t>(limit - out);
            const size_t n = stored_ < fits ? stored_ : fits;
            memcpy(out, in_, n);
            out += n;
            in_ += n;
            stored_ -= n;
            if (!stored_)
                state_ = last_ ? State::Done : State::Header;
            break;
        }
        case State::Codes:
            if (!decode(&out, limit))
                return false;
            break;
        case State::Done:
            break;
        }
        total_ += static_cast<u64>(out - before);
    }
    // What it took from after the end are zeros or other files: not part of this one.
    if (in_ - count_ / 8 > end_)
        return false;
    *written = static_cast<size_t>(out - from);
    return true;
}

// ---- Check sum ----

void Crc32::init()
{
    for (u32 i = 0; i < 256; i++) {
        u32 c = i;
        for (int bit = 0; bit < 8; bit++)
            c = c & 1 ? c >> 1 ^ 0xEDB88320 : c >> 1;
        t_[0][i] = c;
    }
    for (u32 i = 0; i < 256; i++) {
        for (int k = 1; k < 8; k++)
            t_[k][i] = t_[k - 1][i] >> 8 ^ t_[0][t_[k - 1][i] & 255];
    }
}

u32 Crc32::add(u32 crc, const void* data, size_t size) const
{
    const u8* p = static_cast<const u8*>(data);
    crc = ~crc;
    for (; size >= 8; size -= 8, p += 8) {
        const u64 v = get64(p) ^ crc;
        crc = t_[7][v & 255] ^ t_[6][v >> 8 & 255] ^ t_[5][v >> 16 & 255] ^ t_[4][v >> 24 & 255] ^
              t_[3][v >> 32 & 255] ^ t_[2][v >> 40 & 255] ^ t_[1][v >> 48 & 255] ^ t_[0][v >> 56];
    }
    for (; size; size--)
        crc = crc >> 8 ^ t_[0][(crc ^ *p++) & 255];
    return ~crc;
}

// ---- ZIP ----

static char simple(char c) // a few programs write names with backslashes
{
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c | 32) : c == '\\' ? '/' : c;
}

static bool same_name(std::string_view a, std::string_view b)
{
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); i++) {
        if (simple(a[i]) != simple(b[i]))
            return false;
    }
    return true;
}

static u64 hash_name(std::string_view s)
{
    u64 h = 0xCBF29CE484222325;
    for (const char c : s)
        h = (h ^ static_cast<u8>(simple(c))) * 0x100000001B3;
    return h;
}

Status Zip::open(const Array<char>& file)
{
    file_ = file.data();
    crc_.init();
    const size_t size = file.size() - kPad;
    // The list of files is at the end, before a comment of up to 64 KB.
    if (size < 22 || size > 0xFFFFFFFF)
        return Status::Damaged;
    size_t at = size - 22;
    const size_t lowest = at > 0xFFFF ? at - 0xFFFF : 0;
    while (get32(file_ + at) != 0x06054B50 || at + 22 + get16(file_ + at + 20) > size) {
        if (at-- == lowest)
            return Status::Damaged;
    }
    u64 count = get16(file_ + at + 10), list_size = get32(file_ + at + 12), list = get32(file_ + at + 16);
    if (at >= 20 && get32(file_ + at - 20) == 0x07064B50) { // ZIP64
        const u64 more = get64(file_ + at - 12);
        if (more > at || at - more < 56 || get32(file_ + more) != 0x06064B50)
            return Status::Damaged;
        count = get64(file_ + more + 32);
        list_size = get64(file_ + more + 40);
        list = get64(file_ + more + 48);
    }
    if (list > at || list_size > at - list || !count)
        return Status::Damaged;
    if (count > kMaxZipEntries)
        return Status::TooManyFiles;

    Array<u64> ranges, names; // where each file starts and ends, and a hash of its name
    const size_t n = static_cast<size_t>(count);
    if (!entries_.init(n) || !ranges.init(n) || !names.init(n))
        return Status::NoMemory;
    const char* p = file_ + list;
    const char* const end = p + list_size;
    for (u64 i = 0; i < count; i++) {
        if (end - p < 46 || get32(p) != 0x02014B50)
            return Status::Damaged;
        const u32 name_size = get16(p + 28), extra_size = get16(p + 30), comment = get16(p + 32);
        if (static_cast<size_t>(end - p) < size_t(46) + name_size + extra_size + comment)
            return Status::Damaged;
        Entry e;
        e.name = { p + 46, name_size };
        e.method = static_cast<u16>(get16(p + 10));
        e.crc = get32(p + 16);
        u64 packed = get32(p + 20), offset = get32(p + 42);
        e.size = get32(p + 24);
        for (const char* x = p + 46 + name_size; extra_size - (x - (p + 46 + name_size)) >= 4;) {
            const size_t left = extra_size - static_cast<size_t>(x - (p + 46 + name_size)) - 4;
            const size_t field_size = get16(x + 2);
            if (field_size > left)
                break;
            if (get16(x) == 1) { // only has the sizes that did not fit
                const char* v = x + 4;
                for (u64* field : { &e.size, &packed, &offset }) {
                    if (*field == 0xFFFFFFFF && v + 8 <= x + 4 + field_size) {
                        *field = get64(v);
                        v += 8;
                    }
                }
            }
            x += 4 + field_size;
        }
        if (get16(p + 8) & 1) // encrypted
            return Status::Damaged;
        p += size_t(46) + name_size + extra_size + comment;

        if (offset > list || list - offset < 30 || get32(file_ + offset) != 0x04034B50)
            return Status::Damaged;
        const u64 from = offset + 30 + get16(file_ + offset + 26) + get16(file_ + offset + 28);
        if (from > list || packed > list - from)
            return Status::Damaged;
        e.from = static_cast<size_t>(from);
        e.packed = static_cast<size_t>(packed);
        // Two names with the same hash are taken as repeated: by chance it never happens.
        if (!ranges.push(offset << 32 | (from + packed)) || !names.push(hash_name(e.name)) ||
            !entries_.push(e))
            return Status::NoMemory;
    }
    std::sort(ranges.begin(), ranges.end());
    std::sort(names.begin(), names.end());
    for (size_t i = 1; i < n; i++) {
        if (ranges[i] >> 32 < static_cast<u32>(ranges[i - 1]) || names[i] == names[i - 1])
            return Status::Damaged;
    }
    return Status::Ok;
}

const Zip::Entry* Zip::find(std::string_view name) const
{
    for (const Entry& e : entries_) {
        if (same_name(e.name, name))
            return &e;
    }
    return nullptr;
}

// ---- Parts ----

Status PartReader::open(const Zip& zip, const Zip::Entry& entry, u64 max_size, const Job& job)
{
    if (entry.size > max_size)
        return Status::ContentTooBig;
    if (entry.method != 0 && entry.method != 8)
        return Status::Damaged;
    if (entry.method == 0 && entry.packed != entry.size)
        return Status::Damaged;
    const size_t room = Inflater::kWindow + kLongest + kPiece + Inflater::kSlack + kPad;
    if (!buffer_.init(room) || !buffer_.resize(room))
        return Status::NoMemory;
    stored_ = entry.method == 0 ? zip.data(entry) : nullptr;
    if (!stored_)
        inflater_.start(zip.data(entry), entry.packed);
    p = end = buffer_.data();
    left_ = entry.size;
    crc_ = 0;
    crc_table_ = &zip.crc();
    wanted_crc_ = entry.crc;
    finished = false;
    check_ = {};
    job_ = &job;
    return more();
}

Status PartReader::more()
{
    if (finished)
        return Status::Ok;
    if (job_->stop())
        return Status::Cancelled;
    const size_t unread = static_cast<size_t>(end - p);
    if (unread > kLongest)
        return Status::Damaged;
    char* const buffer = buffer_.data();
    size_t keep = static_cast<size_t>(end - buffer);
    const size_t needed = unread > Inflater::kWindow ? unread : Inflater::kWindow;
    if (keep > needed) {
        memmove(buffer, end - needed, needed);
        keep = needed;
    }
    char* const to = buffer + keep;
    size_t n = 0;
    if (stored_) {
        n = left_ < kPiece ? static_cast<size_t>(left_) : kPiece;
        memcpy(to, stored_, n);
        stored_ += n;
    }
    while (!stored_ && !n && !inflater_.done()) {
        if (job_->stop())
            return Status::Cancelled;
        if (!inflater_.run(to, kPiece + Inflater::kSlack, &n) || n > left_)
            return Status::Damaged;
    }
    left_ -= n;
    crc_ = crc_table_->add(crc_, to, n);
    check_.feed(to, n);
    end = to + n;
    p = end - n - unread;
    memset(to + n, 0, kPad);
    if (stored_ ? !left_ : inflater_.done()) {
        finished = true;
        check_.finish();
        if (left_ || crc_ != wanted_crc_)
            return Status::Damaged;
    }
    return Status::Ok;
}

} // namespace ldd
