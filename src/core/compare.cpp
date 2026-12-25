#include "compare.h"

#include <algorithm>
#include <emmintrin.h>
#include <intrin.h>

namespace ldd {

// ---- Hash ----

static constexpr u64 kMix1 = 0x9E3779B97F4A7C15, kMix2 = 0xD6E8FEB86659FD93;

static u64 mix(u64 a, u64 b)
{
    u64 high;
    const u64 low = _umul128(a, b, &high);
    return high ^ low;
}

static u64 hash_text(std::string_view s, u64 seed)
{
    const char* p = s.data();
    size_t n = s.size();
    u64 h = seed ^ mix(n + kMix2, kMix1), v = 0;
    for (; n > 8; p += 8, n -= 8) {
        memcpy(&v, p, 8);
        h = mix(h ^ v, kMix1);
    }
    if (n >= 4) {
        u32 head, tail;
        memcpy(&head, p, 4);
        memcpy(&tail, p + n - 4, 4);
        v = u64(head) << 32 | tail;
    } else {
        v = n ? u64(u8(p[0])) << 16 | u64(u8(p[n / 2])) << 8 | u8(p[n - 1]) : 0;
    }
    return mix(h ^ v ^ kMix2, kMix1 ^ seed);
}

// Another one in each run, so that no file can be made to collide.
static u64 new_seed()
{
    int here;
    return mix(__rdtsc() ^ kMix1, reinterpret_cast<uintptr_t>(&here) ^ kMix2);
}

// ---- Columns ----

// Order of the columns by name, and by position when it is the same.
static bool sort_names(const Table& table, Array<u32>* out)
{
    const u32 n = static_cast<u32>(table.columns.size());
    if (!out->init(n) || !out->resize(n))
        return false;
    for (u32 i = 0; i < n; i++)
        (*out)[i] = i;
    std::sort(out->begin(), out->end(), [&](u32 a, u32 b) {
        const int order = table.name(a).compare(table.name(b));
        return order ? order < 0 : a < b;
    });
    return true;
}

static u32 count_repeated(const Table& table, const Array<u32>& sorted)
{
    u32 n = 0;
    for (size_t i = 1; i < sorted.size(); i++)
        n += table.name(sorted[i]) == table.name(sorted[i - 1]);
    return n;
}

// Marks in `has_data` the columns without a name that have some text.
static Status find_data(const Table& table, const Array<u8>& single, const Job& job,
                        Array<u8>* has_data)
{
    const size_t n = table.columns.size();
    if (!has_data->init(n) || !has_data->resize(n))
        return Status::NoMemory;
    u32 wanted = 0;
    for (size_t i = 0; i < n; i++)
        wanted += single[i] && table.columns[i].unnamed;
    Array<Cell> cells;
    if (!cells.init(n) || !cells.resize(n))
        return Status::NoMemory;
    for (u32 row = table.first; wanted && row < table.rows; row++) {
        if ((row & 4095) == 0 && job.stop())
            return Status::Cancelled;
        const u32 count = split_row(table, row, cells.data(), static_cast<u32>(n));
        for (u32 i = 0; i < count; i++) {
            if (cells[i].size && single[i] && table.columns[i].unnamed && !(*has_data)[i]) {
                (*has_data)[i] = 1;
                wanted--;
            }
        }
    }
    return Status::Ok;
}

Status match_columns(const Table& old_table, const Table& new_table, const Job& job, Columns* out)
{
    Array<u32> old_sorted, new_sorted;
    const size_t old_n = old_table.columns.size(), new_n = new_table.columns.size();
    Array<u8> old_single, new_single, old_data, new_data;
    if (!sort_names(old_table, &old_sorted) || !sort_names(new_table, &new_sorted) ||
        !out->pairs.init(new_n) || !out->removed.init(old_n) || !out->added.init(new_n) ||
        !old_single.init(old_n) || !old_single.resize(old_n) || !new_single.init(new_n) ||
        !new_single.resize(new_n))
        return Status::NoMemory;
    out->repeated =
        count_repeated(old_table, old_sorted) + count_repeated(new_table, new_sorted);

    // Both are sorted: a repeated name matches by order of appearance.
    size_t i = 0, j = 0;
    while (i < old_n || j < new_n) {
        const int order = i == old_n   ? 1
                          : j == new_n ? -1
                                       : old_table.name(old_sorted[i])
                                             .compare(new_table.name(new_sorted[j]));
        if (order < 0) {
            old_single[old_sorted[i++]] = 1;
        } else if (order > 0) {
            new_single[new_sorted[j++]] = 1;
        } else if (!out->pairs.push(
                       { old_sorted[i++], new_sorted[j++], false, Format(), Format() })) {
            return Status::NoMemory;
        }
    }
    std::sort(out->pairs.begin(), out->pairs.end(),
              [](const Pair& a, const Pair& b) { return a.new_column < b.new_column; });
    out->reordered = false;
    for (size_t k = 1; k < out->pairs.size(); k++)
        out->reordered |= out->pairs[k].old_column < out->pairs[k - 1].old_column;

    Status status = find_data(old_table, old_single, job, &old_data);
    if (status == Status::Ok)
        status = find_data(new_table, new_single, job, &new_data);
    if (status != Status::Ok)
        return status;
    out->ignored = 0;
    for (u32 k = 0; k < old_n; k++) {
        if (old_single[k] && old_table.columns[k].unnamed && !old_data[k])
            out->ignored++;
        else if (old_single[k] && !out->removed.push(k))
            return Status::NoMemory;
    }
    for (u32 k = 0; k < new_n; k++) {
        if (new_single[k] && new_table.columns[k].unnamed && !new_data[k])
            out->ignored++;
        else if (new_single[k] && !out->added.push(k))
            return Status::NoMemory;
    }
    return out->pairs.empty() ? Status::NoCommonColumn : Status::Ok;
}

// ---- Keys ----

namespace {

// Reads the key of the rows of one file.
class KeyReader {
public:
    bool init(const Table& table, const Columns& columns, bool is_old, const KeyOptions& options,
              u64 seed)
    {
        if (!begin(table, columns.pairs.size(), options, seed))
            return false;
        for (const Pair& pair : columns.pairs) {
            if (pair.is_key && !add(is_old ? pair.old_column : pair.new_column))
                return false;
        }
        return true;
    }

    // To try one column as the key.
    bool init(const Table& table, u32 column, u64 seed)
    {
        return begin(table, 1, {}, seed) && add(column);
    }

    void read(u32 row)
    {
        const u32 n = split_row(*table_, row, cells_.data(), needed_);
        for (u32 i = n; i < needed_; i++)
            cells_[i] = {};
    }

    // Of the last row read. False if there is no memory.
    bool part(size_t i, std::string_view* out)
    {
        if (!cell_text(cells_[parts_[i]], &scratch_, out))
            return false;
        if (options_.ignore_spaces)
            *out = trim(*out);
        if (options_.ignore_zeros) {
            while (out->size() > 1 && out->front() == '0')
                out->remove_prefix(1);
        }
        return true;
    }

    // Whether the options change something in the last key read.
    bool shortened(bool* out)
    {
        *out = false;
        for (size_t i = 0; !*out && i < parts_.size(); i++) {
            std::string_view whole, text;
            if (!cell_text(cells_[parts_[i]], &scratch_, &whole) || !part(i, &text))
                return false;
            *out = text.size() != whole.size();
        }
        return true;
    }

    // Zero means that the key is empty.
    bool hash(u32* out)
    {
        u64 h = seed_;
        bool empty = true;
        for (size_t i = 0; i < parts_.size(); i++) {
            std::string_view text;
            if (!part(i, &text))
                return false;
            empty &= text.empty();
            h = hash_text(text, h);
        }
        const u32 folded = static_cast<u32>(h ^ h >> 32);
        *out = empty ? 0 : folded ? folded : 1;
        return true;
    }

    size_t parts() const { return parts_.size(); }

private:
    bool begin(const Table& table, size_t parts, const KeyOptions& options, u64 seed)
    {
        table_ = &table;
        options_ = options;
        seed_ = seed;
        needed_ = 0;
        const size_t n = table.columns.size();
        return parts_.init(parts) && cells_.init(n) && cells_.resize(n) &&
               scratch_.init(table.text.size() + 1);
    }

    bool add(u32 column)
    {
        if (column >= needed_)
            needed_ = column + 1;
        return parts_.push(column);
    }

    const Table* table_ = nullptr;
    Array<u32> parts_; // columns
    Array<Cell> cells_;
    Array<char> scratch_;
    KeyOptions options_;
    u64 seed_ = 0;
    u32 needed_ = 0; // cells to split
};

// Both readers must have read their row, and must not be the same one.
bool same_key(KeyReader* a, KeyReader* b, bool* same)
{
    *same = true;
    for (size_t i = 0; *same && i < a->parts(); i++) {
        std::string_view x, y;
        if (!a->part(i, &x) || !b->part(i, &y))
            return false;
        *same = x == y;
    }
    return true;
}

void prefetch_line(const void* at) { _mm_prefetch(static_cast<const char*>(at), _MM_HINT_T0); }

// The rows of an index: item i is rows[i], or just i without that list.
struct IndexedRows {
    const u32* hashes;
    const u32* rows = nullptr;
};

// Items by key: open addressing, each slot is an item + 1.
class KeyIndex {
public:
    bool init(u32 items)
    {
        size_t size = 16;
        while (size * 3 < size_t(items) * 4)
            size *= 2;
        mask_ = static_cast<u32>(size - 1);
        return slots_.init(size) && slots_.resize(size);
    }

    void release() { slots_.release(); }

    // To look up many keys at once: ask for the slot of each one, and later see what it has.
    void prefetch(u32 hash) const { prefetch_line(&slots_[hash & mask_]); }
    u32 first_item(u32 hash) const { return slots_[hash & mask_] - 1; } // kNone if it is free

    // Item with the key that `probe` has read, or kNone. `other` reads the rows of the index.
    // With `add` != kNone, adds that item if the key is new.
    bool find(u32 hash, KeyReader* probe, KeyReader* other, const IndexedRows& items, u32 add,
              u32* out)
    {
        for (u32 at = hash & mask_;; at = (at + 1) & mask_) {
            const u32 slot = slots_[at];
            if (!slot) {
                if (add != kNone)
                    slots_[at] = add + 1;
                *out = kNone;
                return true;
            }
            if (items.hashes[slot - 1] != hash)
                continue;
            bool same;
            other->read(items.rows ? items.rows[slot - 1] : slot - 1);
            if (!same_key(probe, other, &same))
                return false;
            if (same) {
                *out = slot - 1;
                return true;
            }
        }
    }

private:
    Array<u32> slots_;
    u32 mask_ = 0;
};

u32 link(NewRow state, u32 old_row = 0) { return static_cast<u32>(state) << 29 | old_row; }

bool is_matched(NewRow state) { return state == NewRow::Equal || state == NewRow::Changed; }

class Comparer {
public:
    Comparer(const Table& old_table, const Table& new_table, Columns* columns,
             const CompareOptions& options, const Job& job, Comparison* out)
        : old_(old_table), new_(new_table), columns_(*columns), options_(options), job_(job),
          out_(*out)
    {
    }

    Status run()
    {
        Status status = prepare();
        if (status == Status::Ok)
            status = index_old();
        if (status == Status::Ok)
            status = match_new();
        index_.release();
        old_hash_.release();
        if (status == Status::Ok)
            status = settle_duplicates();
        if (status == Status::Ok)
            status = compare_matched();
        if (status == Status::Ok)
            status = find_opposite();
        if (status == Status::Ok && (doubts_ || hints_)) {
            bool again = doubts_;
            status = find_formats(&again);
            if (status == Status::Ok && again)
                status = compare_matched();
        }
        if (status == Status::Ok)
            status = compare_above();
        if (status == Status::Ok)
            count();
        if (status == Status::Ok)
            status = check_few_matches();
        return status;
    }

private:
    Status prepare()
    {
        seed_ = new_seed();
        for (const Pair& pair : columns_.pairs)
            same_order_ &= pair.old_column == pair.new_column;
        same_order_ &= old_.delimiter == new_.delimiter;
        const size_t pairs = columns_.pairs.size();
        const bool ok =
            old_key_.init(old_, columns_, true, options_.key, seed_) &&
            new_key_.init(new_, columns_, false, options_.key, seed_) &&
            old_cells_.init(old_.columns.size()) && old_cells_.resize(old_.columns.size()) &&
            new_cells_.init(new_.columns.size()) && new_cells_.resize(new_.columns.size()) &&
            old_scratch_.init(old_.text.size() + 1) && new_scratch_.init(new_.text.size() + 1) &&
            out_.old_flags.init(old_.rows) && out_.old_flags.resize(old_.rows) &&
            out_.links.init(new_.rows) && out_.links.resize(new_.rows) &&
            old_hash_.init(old_.rows) && old_hash_.resize(old_.rows) &&
            added_hash_.init(new_.rows) && index_.init(old_.rows) && points_.init(pairs) &&
            points_.resize(pairs) && dates_.init(pairs) && dates_.resize(pairs) &&
            old_seen_.init(pairs) && old_seen_.resize(pairs) && new_seen_.init(pairs) &&
            new_seen_.resize(pairs) && out_.ask.init(pairs * 2);
        return ok ? Status::Ok : Status::NoMemory;
    }

    Status index_old()
    {
        KeyReader other;
        if (!other.init(old_, columns_, true, options_.key, seed_))
            return Status::NoMemory;
        for (u32 row = old_.first; row < old_.rows; row++) {
            if ((row & 4095) == 0 && job_.stop())
                return Status::Cancelled;
            old_key_.read(row);
            u32 hash;
            if (!old_key_.hash(&hash))
                return Status::NoMemory;
            if (!hash) {
                out_.old_flags[row] = blank_row(old_, row, old_cells_.data()) ? kOldBlank : kOldNoKey;
                continue;
            }
            old_hash_[row] = hash;
            u32 found;
            if (!index_.find(hash, &old_key_, &other, { old_hash_.data() }, row, &found))
                return Status::NoMemory;
            if (found != kNone) {
                out_.old_flags[found] |= kOldDuplicate;
                out_.old_flags[row] |= kOldDuplicate;
            }
        }
        return Status::Ok;
    }

    Status match_new()
    {
        u32 next = old_.first; // most files keep their order: try first the row after the last match
        for (u32 row = 0; row < new_.first; row++)
            out_.links[row] = link(NewRow::Blank);
        u32 jumps = 0; // rows of the last block that were not after the previous match
        for (u32 row = new_.first; row < new_.rows; row++) {
            if ((row & 4095) == 0 && job_.stop())
                return Status::Cancelled;
            if ((row & (kAhead - 1)) == 0) {
                if (jumps > kAhead / 2 && !look_ahead(row))
                    return Status::NoMemory;
                jumps = 0;
            }
            u32 found = kNone;
            NewRow state = NewRow::Changed; // until its cells are compared
            if (same_order_ && next < old_.rows && old_hash_[next] &&
                old_.row(next) == new_.row(row)) {
                found = next;
                state = NewRow::Equal;
            } else {
                new_key_.read(row);
                u32 hash;
                if (!new_key_.hash(&hash))
                    return Status::NoMemory;
                if (!hash) {
                    out_.links[row] = link(blank_row(new_, row, new_cells_.data()) ? NewRow::Blank
                                                                                   : NewRow::NoKey);
                    continue;
                }
                if (next < old_.rows && old_hash_[next] == hash) {
                    bool same;
                    old_key_.read(next);
                    if (!same_key(&new_key_, &old_key_, &same))
                        return Status::NoMemory;
                    if (same)
                        found = next;
                }
                if (found == kNone) {
                    jumps++;
                    if (!index_.find(hash, &new_key_, &old_key_, { old_hash_.data() }, kNone, &found))
                        return Status::NoMemory;
                }
                if (found == kNone) {
                    out_.links[row] = link(NewRow::Added);
                    if (!added_hash_.push(hash))
                        return Status::NoMemory;
                    continue;
                }
                if (same_order_ && old_.row(found) == new_.row(row))
                    state = NewRow::Equal;
            }
            next = found + 1;
            u8& flags = out_.old_flags[found];
            if (flags & kOldDuplicate) {
                out_.links[row] = link(NewRow::Duplicate, found);
                continue;
            }
            if (flags & kOldMatched) {
                flags |= kOldNewDuplicate;
                repeated_ = true;
            }
            flags |= kOldMatched;
            out_.links[row] = link(state, found);
        }
        return Status::Ok;
    }

    // When the rows are in another order, almost all the time goes in waiting for memory. This
    // asks for what the next rows will need, all at once.
    bool look_ahead(u32 from)
    {
        const u32 n = new_.rows - from < kAhead ? new_.rows - from : kAhead;
        u32 hashes[kAhead], items[kAhead];
        for (u32 i = 0; i < n; i++) {
            new_key_.read(from + i);
            if (!new_key_.hash(&hashes[i]))
                return false;
            index_.prefetch(hashes[i]);
        }
        for (u32 i = 0; i < n; i++) {
            items[i] = index_.first_item(hashes[i]);
            if (items[i] != kNone) {
                prefetch_line(&old_hash_[items[i]]);
                prefetch_line(&old_.starts[items[i]]);
                prefetch_line(&out_.old_flags[items[i]]);
            }
        }
        for (u32 i = 0; i < n; i++) {
            if (items[i] != kNone) {
                const char* const text = old_.text.data() + old_.starts[items[i]];
                prefetch_line(text);
                prefetch_line(text + 64); // inside the text or its padding
            }
        }
        return true;
    }

    // Keys repeated in the new file: first the ones that are also in the old one, then the rest.
    Status settle_duplicates()
    {
        if (repeated_) {
            for (u32 row = new_.first; row < new_.rows; row++) {
                if (is_matched(out_.state(row)) &&
                    (out_.old_flags[out_.old_row(row)] & kOldNewDuplicate))
                    out_.links[row] = link(NewRow::Duplicate, out_.old_row(row));
            }
        }
        const u32 added = static_cast<u32>(added_hash_.size());
        if (added < 2)
            return Status::Ok;

        Array<u32> rows;
        KeyReader other;
        if (!rows.init(added) || !other.init(new_, columns_, false, options_.key, seed_) ||
            !index_.init(added))
            return Status::NoMemory;
        for (u32 row = new_.first; row < new_.rows; row++) {
            if (out_.state(row) == NewRow::Added && !rows.push(row))
                return Status::NoMemory;
        }
        for (u32 i = 0; i < added; i++) {
            if ((i & 4095) == 0 && job_.stop())
                return Status::Cancelled;
            u32 found;
            new_key_.read(rows[i]);
            if (!index_.find(added_hash_[i], &new_key_, &other, { added_hash_.data(), rows.data() },
                             i, &found))
                return Status::NoMemory;
            if (found != kNone) {
                out_.links[rows[found]] = link(NewRow::Duplicate);
                out_.links[rows[i]] = link(NewRow::Duplicate);
            }
        }
        index_.release();
        added_hash_.release();
        return Status::Ok;
    }

    Status compare_matched()
    {
        out_.format_only = 0;
        const bool whole_rows = same_order_ && !opposite_points_;
        for (u32 row = new_.first; row < new_.rows; row++) {
            if ((row & 4095) == 0 && job_.stop())
                return Status::Cancelled;
            const NewRow state = out_.state(row);
            if (!is_matched(state))
                continue;
            matched_ = true;
            if (state == NewRow::Equal && first_pass_)
                continue;
            const u32 old_row = out_.old_row(row);
            bool changed = false;
            if (!whole_rows || old_.row(old_row) != new_.row(row)) {
                if (!compare_row(old_row, row, &changed))
                    return Status::NoMemory;
            }
            out_.links[row] = link(changed ? NewRow::Changed : NewRow::Equal, old_row);
        }
        first_pass_ = false;
        return Status::Ok;
    }

    bool compare_row(u32 old_row, u32 new_row, bool* changed)
    {
        const u32 old_n =
            split_row(old_, old_row, old_cells_.data(), static_cast<u32>(old_cells_.size()));
        const u32 new_n =
            split_row(new_, new_row, new_cells_.data(), static_cast<u32>(new_cells_.size()));
        for (size_t i = 0; i < columns_.pairs.size(); i++) {
            const Pair& pair = columns_.pairs[i];
            if (pair.is_key)
                continue;
            const Cell a = pair.old_column < old_n ? old_cells_[pair.old_column] : Cell{};
            const Cell b = pair.new_column < new_n ? new_cells_[pair.new_column] : Cell{};
            Value x, y;
            if (!cell_value(a, &old_scratch_, &x) || !cell_value(b, &new_scratch_, &y))
                return false;
            if (x.text == y.text && x.kind == y.kind && !opposite_points_)
                continue;
            switch (compare_values(x, y, pair.old_format, pair.new_format)) {
            case CellDiff::Same: // here only between a workbook and a text
                see(&old_seen_[i], x);
                see(&new_seen_[i], y);
                break;
            case CellDiff::SameValue:
                out_.format_only++;
                see(&old_seen_[i], x);
                see(&new_seen_[i], y);
                break;
            case CellDiff::Different:
                *changed = true;
                see(&old_seen_[i], x);
                see(&new_seen_[i], y);
                if (points_[i] == Need::Nothing && percent_depends(x, y)) {
                    points_[i] = Need::Hint;
                    hints_ = true;
                }
                break;
            case CellDiff::Depends:
                if (formats_known_) { // never hide it
                    *changed = true;
                    break;
                }
                if (x.kind == Kind::Date || y.kind == Kind::Date)
                    dates_[i] = true;
                else
                    points_[i] = Need::Answer;
                doubts_ = true;
                break;
            }
        }
        return true;
    }

    static void see(Point* seen, const Value& value)
    {
        if (*seen != Point::Unknown || value.kind != Kind::Text)
            return;
        const Evidence evidence = point_evidence(value.text);
        if (evidence == Evidence::Dot)
            *seen = Point::Dot;
        else if (evidence == Evidence::Comma)
            *seen = Point::Comma;
    }

    static bool percent_depends(const Value& x, const Value& y)
    {
        const auto ambiguous = [](const Value& v) { // 1.234 or 1,234
            const size_t n = v.text.size();
            return v.kind == Kind::Text && n >= 5 && (v.text[n - 4] == '.' || v.text[n - 4] == ',');
        };
        double percent;
        return (ambiguous(x) || ambiguous(y)) &&
               percent_change(x, y, Format(), Format(), &percent) == Percent::Depends;
    }

    Format given(u32 pair) const { return options_.given ? options_.given[pair] : Format(); }

    // The same 1.234 in both files is not the same number if one uses 0.5 and the other 0,5. A cell
    // equal in both files shows the same sign in both, so only the rows that differ can say it.
    Status find_opposite()
    {
        if (!matched_)
            return Status::Ok;
        Status status = see_unmatched(old_, true);
        if (status == Status::Ok)
            status = see_unmatched(new_, false);
        for (u32 i = 0; status == Status::Ok && i < columns_.pairs.size(); i++) {
            if (columns_.pairs[i].is_key || points_[i] != Need::Nothing)
                continue;
            const Point a = old_seen_[i] != Point::Unknown ? old_seen_[i] : given(i).point;
            const Point b = new_seen_[i] != Point::Unknown ? new_seen_[i] : given(i).point;
            if (a != Point::Unknown && b != Point::Unknown && a != b) {
                points_[i] = Need::Hint; // reading the whole column will confirm it or not
                hints_ = true;
            }
        }
        return status;
    }

    Status see_unmatched(const Table& table, bool is_old)
    {
        Array<Point>& seen = is_old ? old_seen_ : new_seen_;
        Array<Cell>& cells = is_old ? old_cells_ : new_cells_;
        Array<char>& scratch = is_old ? old_scratch_ : new_scratch_;
        Array<u32> wanted; // pairs
        u32 needed = 0;    // cells to split
        if (!wanted.init(columns_.pairs.size()))
            return Status::NoMemory;
        for (u32 i = 0; i < columns_.pairs.size(); i++) {
            const Pair& pair = columns_.pairs[i];
            if (pair.is_key || points_[i] != Need::Nothing || seen[i] != Point::Unknown ||
                (!is_old && old_seen_[i] == Point::Unknown && given(i).point == Point::Unknown))
                continue;
            const u32 column = is_old ? pair.old_column : pair.new_column;
            needed = column >= needed ? column + 1 : needed;
            if (!wanted.push(i))
                return Status::NoMemory;
        }
        for (u32 row = table.first; row < table.rows && !wanted.empty(); row++) {
            if ((row & 4095) == 0 && job_.stop())
                return Status::Cancelled;
            if (is_old ? out_.old_state(row) == OldRow::Matched : is_matched(out_.state(row)))
                continue;
            const u32 n = split_row(table, row, cells.data(), needed);
            for (const u32 i : wanted) {
                const Pair& pair = columns_.pairs[i];
                const u32 column = is_old ? pair.old_column : pair.new_column;
                Value value;
                if (column >= n || seen[i] != Point::Unknown)
                    continue;
                if (!cell_value(cells[column], &scratch, &value))
                    return Status::NoMemory;
                see(&seen[i], value);
            }
        }
        return Status::Ok;
    }

    // Learns the decimal sign of the columns that need it, and how they write their dates.
    Status find_formats(bool* again)
    {
        const size_t pairs = columns_.pairs.size();
        Array<u32> pending;
        Array<Hints> old_hints, new_hints;
        if (!pending.init(pairs) || !old_hints.init(pairs) || !old_hints.resize(pairs) ||
            !new_hints.init(pairs) || !new_hints.resize(pairs))
            return Status::NoMemory;
        for (u32 i = 0; i < pairs; i++) {
            if ((points_[i] != Need::Nothing || dates_[i]) && !pending.push(i))
                return Status::NoMemory;
        }
        Status status = read_hints(old_, true, pending, &old_hints);
        if (status == Status::Ok)
            status = read_hints(new_, false, pending, &new_hints);
        if (status != Status::Ok)
            return status;
        for (const u32 i : pending) {
            if (points_[i] != Need::Nothing && !set_points(i, old_hints[i], new_hints[i], again))
                return Status::NoMemory;
            if (dates_[i] && !set_orders(i, old_hints[i], new_hints[i]))
                return Status::NoMemory;
        }
        formats_known_ = true;
        return out_.ask.empty() ? Status::Ok : Status::NeedsAnswer;
    }

    // What the values of a column say, as bits.
    struct Hints {
        u8 signs;      // kDot...
        u8 not_orders; // the ones that some of its dates cannot have
        bool dates;    // there are dates that need an order
    };
    static constexpr u8 kDot = 1, kComma = 2, kAmbiguous = 4;

    static Point point_of(u8 signs)
    {
        const u8 clear = signs & (kDot | kComma);
        return clear == kDot     ? Point::Dot
               : clear == kComma ? Point::Comma
               : clear           ? Point::Mixed
                                 : Point::Unknown;
    }

    bool set_points(u32 i, const Hints& old_hints, const Hints& new_hints, bool* again)
    {
        Point& a = columns_.pairs[i].old_format.point;
        Point& b = columns_.pairs[i].new_format.point;
        a = point_of(old_hints.signs);
        b = point_of(new_hints.signs);
        if (old_hints.signs == kAmbiguous || new_hints.signs == kAmbiguous) {
            const Point known = given(i).point;
            if (known == Point::Unknown && points_[i] == Need::Answer)
                return out_.ask.push({ i, false });
            if (a == Point::Unknown)
                a = known;
            if (b == Point::Unknown)
                b = known;
        }
        if ((a == Point::Dot && b == Point::Comma) || (a == Point::Comma && b == Point::Dot))
            opposite_points_ = *again = true;
        return true;
    }

    // Dates are only compared as such between a workbook and a text, that is what has an order.
    bool set_orders(u32 i, const Hints& old_hints, const Hints& new_hints)
    {
        const auto several = [](u8 orders) { return (orders & (orders - 1)) != 0; };
        u8& a = columns_.pairs[i].old_format.orders;
        u8& b = columns_.pairs[i].new_format.orders;
        a = kAnyOrder & ~old_hints.not_orders;
        b = kAnyOrder & ~new_hints.not_orders;
        const u8 known = given(i).orders;
        if (known == kAnyOrder && ((old_hints.dates && several(a)) || (new_hints.dates && several(b))))
            return out_.ask.push({ i, true });
        if (several(a))
            a = known;
        if (several(b))
            b = known;
        return true;
    }

    // Reads the file once for all the columns.
    Status read_hints(const Table& table, bool is_old, const Array<u32>& pending, Array<Hints>* out)
    {
        Array<Cell>& cells = is_old ? old_cells_ : new_cells_;
        Array<char>& scratch = is_old ? old_scratch_ : new_scratch_;
        u32 needed = 0; // cells to split
        for (const u32 i : pending) {
            const u32 column = is_old ? columns_.pairs[i].old_column : columns_.pairs[i].new_column;
            needed = column >= needed ? column + 1 : needed;
        }
        for (u32 row = table.first; row < table.rows; row++) {
            if ((row & 4095) == 0 && job_.stop())
                return Status::Cancelled;
            const u32 n = split_row(table, row, cells.data(), needed);
            for (const u32 i : pending) {
                const u32 column =
                    is_old ? columns_.pairs[i].old_column : columns_.pairs[i].new_column;
                Hints& hints = (*out)[i];
                std::string_view text;
                if (column >= n || cells[column].kind != Kind::Text)
                    continue;
                if (!cell_text(cells[column], &scratch, &text))
                    return Status::NoMemory;
                if (dates_[i]) {
                    const u8 orders = date_orders(text);
                    if (orders) {
                        hints.dates = true;
                        hints.not_orders |= kAnyOrder & ~orders;
                    }
                }
                if (points_[i] == Need::Nothing || point_of(hints.signs) == Point::Mixed)
                    continue;
                switch (point_evidence(text)) {
                case Evidence::Dot: hints.signs |= kDot; break;
                case Evidence::Comma: hints.signs |= kComma; break;
                case Evidence::Ambiguous: hints.signs |= kAmbiguous; break;
                case Evidence::None: break;
                }
            }
        }
        return Status::Ok;
    }

    // Titles and totals above the header are not compared by key, but a change in them must be told.
    Status compare_above()
    {
        const u32 old_end = old_.header == kNone ? 0 : old_.header;
        const u32 new_end = new_.header == kNone ? 0 : new_.header;
        for (u32 a = 0, b = 0; !out_.above_differs; a++, b++) {
            while (a < old_end && blank_row(old_, a, old_cells_.data()))
                a++;
            while (b < new_end && blank_row(new_, b, new_cells_.data()))
                b++;
            if (a == old_end && b == new_end)
                break;
            out_.above = true;
            bool same = a < old_end && b < new_end;
            if (same && !same_cells(a, b, &same))
                return Status::NoMemory;
            out_.above_differs = !same;
        }
        return Status::Ok;
    }

    bool same_cells(u32 old_row, u32 new_row, bool* same)
    {
        const u32 old_n =
            split_row(old_, old_row, old_cells_.data(), static_cast<u32>(old_cells_.size()));
        const u32 new_n =
            split_row(new_, new_row, new_cells_.data(), static_cast<u32>(new_cells_.size()));
        *same = true;
        for (u32 i = 0; *same && (i < old_n || i < new_n); i++) {
            Value x, y;
            if (!cell_value(i < old_n ? old_cells_[i] : Cell{}, &old_scratch_, &x) ||
                !cell_value(i < new_n ? new_cells_[i] : Cell{}, &new_scratch_, &y))
                return false;
            const CellDiff found =
                x.kind == y.kind ? (x.text == y.text ? CellDiff::Same : CellDiff::Different)
                                 : compare_values(x, y, Format(), Format()); // 1200 and 1200,00
            *same = found == CellDiff::Same || found == CellDiff::SameValue;
        }
        return true;
    }

    void count()
    {
        for (u32 row = new_.first; row < new_.rows; row++) {
            switch (out_.state(row)) {
            case NewRow::Equal: out_.equal++; break;
            case NewRow::Changed: out_.changed++; break;
            case NewRow::Added: out_.added++; break;
            case NewRow::Duplicate: out_.new_duplicates++; break;
            case NewRow::NoKey: out_.new_without_key++; break;
            case NewRow::Blank: out_.new_blank++; break;
            }
        }
        for (u32 row = old_.first; row < old_.rows; row++) {
            switch (out_.old_state(row)) {
            case OldRow::Matched: break;
            case OldRow::Removed: out_.removed++; break;
            case OldRow::Duplicate: out_.old_duplicates++; break;
            case OldRow::NoKey: out_.old_without_key++; break;
            case OldRow::Blank: out_.old_blank++; break;
            }
        }
        out_.new_rows = new_.rows - new_.first - out_.new_blank;
        out_.old_rows = old_.rows - old_.first - out_.old_blank;
    }

    Status check_few_matches()
    {
        const u32 old_keys = out_.old_rows - out_.old_without_key - out_.old_duplicates;
        const u32 new_keys = out_.new_rows - out_.new_without_key - out_.new_duplicates;
        const u32 fewer = old_keys < new_keys ? old_keys : new_keys;
        if (fewer < 20 || u64(out_.equal + out_.changed) * 20 >= fewer)
            return Status::Ok;
        out_.few_matches = true;
        Status status = Status::Ok;
        KeyOptions key = options_.key;
        if (!key.ignore_zeros) {
            key.ignore_zeros = true;
            status = count_matches(key, &out_.match_without_zeros);
            key = options_.key;
        }
        if (status == Status::Ok && !key.ignore_spaces) {
            key.ignore_spaces = true;
            status = count_matches(key, &out_.match_without_spaces);
        }
        return status;
    }

    // Rows of the new file whose key would be in the old one with other options.
    Status count_matches(const KeyOptions& key, u32* out)
    {
        KeyReader reader, other, probe;
        KeyIndex index;
        Array<u32> hashes;
        if (!reader.init(old_, columns_, true, key, seed_) ||
            !other.init(old_, columns_, true, key, seed_) ||
            !probe.init(new_, columns_, false, key, seed_) || !index.init(old_.rows) ||
            !hashes.init(old_.rows))
            return Status::NoMemory;
        *out = out_.equal + out_.changed;
        bool useful = false; // some key has zeros or spaces to ignore
        for (const bool is_old : { true, false }) {
            const Table& table = is_old ? old_ : new_;
            for (u32 row = table.first; row < table.rows && !useful; row++) {
                if ((row & 4095) == 0 && job_.stop())
                    return Status::Cancelled;
                KeyReader& keys = is_old ? reader : probe;
                keys.read(row);
                if (!keys.shortened(&useful))
                    return Status::NoMemory;
            }
        }
        if (!useful)
            return Status::Ok;
        if (!hashes.resize(old_.rows))
            return Status::NoMemory;
        for (u32 row = old_.first; row < old_.rows; row++) {
            u32 found;
            if ((row & 4095) == 0 && job_.stop())
                return Status::Cancelled;
            reader.read(row);
            if (!reader.hash(&hashes[row]))
                return Status::NoMemory;
            if (hashes[row] &&
                !index.find(hashes[row], &reader, &other, { hashes.data() }, row, &found))
                return Status::NoMemory;
        }
        *out = 0;
        for (u32 row = new_.first; row < new_.rows; row++) {
            if ((row & 4095) == 0 && job_.stop())
                return Status::Cancelled;
            u32 hash, found = kNone;
            probe.read(row);
            if (!probe.hash(&hash))
                return Status::NoMemory;
            if (hash && !index.find(hash, &probe, &other, { hashes.data() }, kNone, &found))
                return Status::NoMemory;
            *out += hash && found != kNone;
        }
        return Status::Ok;
    }

    static constexpr u32 kAhead = 32; // rows, a power of two

    // What a pair of columns needs to know about its decimal sign.
    enum class Need : u8 {
        Nothing,
        Hint,   // useful for a percentage or for equal texts
        Answer, // the result depends on it
    };

    const Table& old_;
    const Table& new_;
    Columns& columns_;
    const CompareOptions& options_;
    const Job& job_;
    Comparison& out_;

    u64 seed_ = 0;
    bool same_order_ = true;       // whole rows can be compared
    bool opposite_points_ = false; // one file uses 1.5 and the other 1,5
    bool repeated_ = false;
    bool matched_ = false;         // there is some row in both files
    bool first_pass_ = true;       // rows already Equal are identical
    bool doubts_ = false, hints_ = false;
    bool formats_known_ = false;
    KeyReader old_key_, new_key_;
    KeyIndex index_;
    Array<u32> old_hash_; // zero if the row has no key
    Array<u32> added_hash_;
    Array<Cell> old_cells_, new_cells_;
    Array<char> old_scratch_, new_scratch_;
    Array<Need> points_; // for each pair
    Array<bool> dates_;  // for each pair, whether the order of its dates decides something
    Array<Point> old_seen_, new_seen_; // for each pair, a sign used in the rows that differ
};

} // namespace

OldRow Comparison::old_state(u32 old_row) const
{
    const u8 flags = old_flags[old_row];
    if (flags & kOldBlank)
        return OldRow::Blank;
    if (flags & kOldNoKey)
        return OldRow::NoKey;
    if (flags & (kOldDuplicate | kOldNewDuplicate))
        return OldRow::Duplicate;
    return flags & kOldMatched ? OldRow::Matched : OldRow::Removed;
}

Status compare(const Table& old_table, const Table& new_table, Columns* columns,
               const CompareOptions& options, const Job& job, Comparison* out)
{
    return Comparer(old_table, new_table, columns, options, job, out).run();
}

Status list_duplicates(const Table& old_table, const Table& new_table, const Columns& columns,
                       const KeyOptions& options, const Comparison& comparison, const Job& job,
                       DuplicateList* out)
{
    static constexpr u32 kIsNew = 1u << 29;
    const u32 total = comparison.old_duplicates + comparison.new_duplicates;
    const u64 seed = new_seed();
    KeyReader first[2], other[2]; // old, new
    Array<u64> items;             // hash, kIsNew and row
    if (!items.init(total) || !out->rows.init(total) || !out->groups.init(total) ||
        !first[0].init(old_table, columns, true, options, seed) ||
        !other[0].init(old_table, columns, true, options, seed) ||
        !first[1].init(new_table, columns, false, options, seed) ||
        !other[1].init(new_table, columns, false, options, seed))
        return Status::NoMemory;

    for (u32 is_new = 0; is_new < 2; is_new++) {
        const Table& table = is_new ? new_table : old_table;
        for (u32 row = table.first; row < table.rows; row++) {
            if ((row & 4095) == 0 && job.stop())
                return Status::Cancelled;
            if (is_new ? comparison.state(row) != NewRow::Duplicate
                       : comparison.old_state(row) != OldRow::Duplicate)
                continue;
            u32 hash;
            first[is_new].read(row);
            if (!first[is_new].hash(&hash) ||
                !items.push(u64(hash) << 32 | (is_new ? kIsNew : 0) | row))
                return Status::NoMemory;
        }
    }
    std::sort(items.begin(), items.end());

    for (size_t from = 0, end = 0; from < items.size();) {
        while (end < items.size() && items[end] >> 32 == items[from] >> 32)
            end++;
        // Different keys with the same hash are possible: take the ones equal to the first.
        const auto read = [](KeyReader* readers, u64 item) {
            KeyReader& reader = readers[(item & kIsNew) != 0];
            reader.read(static_cast<u32>(item) & (kIsNew - 1));
            return &reader;
        };
        KeyReader* const wanted = read(first, items[from]);
        size_t to = from + 1;
        for (size_t i = from + 1; i < end; i++) {
            bool same;
            if ((i & 4095) == 0 && job.stop())
                return Status::Cancelled;
            if (!same_key(wanted, read(other, items[i]), &same))
                return Status::NoMemory;
            if (same)
                std::swap(items[to++], items[i]);
        }
        std::sort(items.begin() + to, items.begin() + end);

        DuplicateGroup group = { static_cast<u32>(out->rows.size()), 0, 0 };
        for (; from < to; from++) {
            const u32 row = static_cast<u32>(items[from]);
            (row & kIsNew ? group.new_count : group.old_count)++;
            if (!out->rows.push(row & (kIsNew - 1)))
                return Status::NoMemory;
        }
        if (!out->groups.push(group))
            return Status::NoMemory;
    }
    std::sort(out->groups.begin(), out->groups.end(),
              [&](const DuplicateGroup& a, const DuplicateGroup& b) {
                  const bool a_new = !a.old_count, b_new = !b.old_count;
                  return a_new != b_new ? b_new : out->rows[a.first] < out->rows[b.first];
              });
    return Status::Ok;
}

// ---- Proposed key ----

static bool looks_like_key(std::string_view name)
{
    static const std::string_view kNames[] = {
        "id", "sku", "codigo", "c\xC3\xB3" "digo", "c\xC3\x93" "digo", "cod", "code", "key",
        "clave", "rut", "dni", "folio", "email", "correo", "numero", "n\xC3\xBAmero", "uuid", "guid",
        "ean", "isbn", "barcode",
    };
    char lower[32];
    if (name.size() > sizeof(lower))
        return false;
    for (size_t i = 0; i < name.size(); i++)
        lower[i] = name[i] >= 'A' && name[i] <= 'Z' ? static_cast<char>(name[i] | 32) : name[i];
    const std::string_view s(lower, name.size());
    for (const std::string_view known : kNames) {
        if (s == known)
            return true;
    }
    return s.size() > 3 && (s.substr(0, 3) == "id_" || s.substr(0, 3) == "id " ||
                            s.substr(s.size() - 3) == "_id" || s.substr(s.size() - 3) == " id");
}

// Adds how many of the first rows could not be compared by this column: empty, or with a value that is
// repeated. It stops at `most`.
static Status count_bad(const Table& table, u32 column, u64 seed, u32 most, u32* bad)
{
    constexpr u32 kSample = 10000;
    KeyReader reader, other;
    KeyIndex index;
    Array<u32> hashes, rows;
    Array<u8> repeated;
    Array<Cell> cells;
    if (!reader.init(table, column, seed) || !other.init(table, column, seed) ||
        !index.init(kSample) || !hashes.init(kSample) || !rows.init(kSample) || !repeated.init(kSample) ||
        !cells.init(table.columns.size()) || !cells.resize(table.columns.size()))
        return Status::NoMemory;
    u32 left = kSample;
    for (u32 row = table.first; row < table.rows && left && *bad < most; row++, left--) {
        u32 hash, found;
        reader.read(row);
        if (!reader.hash(&hash))
            return Status::NoMemory;
        if (!hash) {
            if (blank_row(table, row, cells.data()))
                left++;
            else
                ++*bad;
            continue;
        }
        const u32 item = static_cast<u32>(rows.size());
        if (!hashes.push(hash) || !rows.push(row) || !repeated.push(0) ||
            !index.find(hash, &reader, &other, { hashes.data(), rows.data() }, item, &found))
            return Status::NoMemory;
        if (found != kNone) {
            *bad += repeated[found] ? 1u : 2u; // the first one is left out too
            repeated[found] = 1;
        }
    }
    return Status::Ok;
}

Status propose_key(const Table& old_table, const Table& new_table, const Columns& columns,
                   u32* pair, u32* bad)
{
    const u64 seed = new_seed();
    *pair = kNone;
    *bad = kNone;
    u32 tried = 0;
    for (int by_name = 1; by_name >= 0; by_name--) {
        for (u32 i = 0; i < columns.pairs.size() && tried < 64; i++) {
            const Pair& p = columns.pairs[i];
            if (looks_like_key(new_table.name(p.new_column)) != (by_name == 1))
                continue;
            tried++;
            u32 found = 0;
            Status status = count_bad(old_table, p.old_column, seed, *bad, &found);
            if (status == Status::Ok)
                status = count_bad(new_table, p.new_column, seed, *bad, &found);
            if (status != Status::Ok)
                return status;
            if (found < *bad) {
                *bad = found;
                *pair = i;
            }
            if (!found)
                return Status::Ok;
        }
    }
    return Status::Ok;
}

Outcome outcome(const Table& old_table, const Table& new_table, const Columns& columns,
                const Comparison& comparison)
{
    if (comparison.changed || comparison.added || comparison.removed || !columns.added.empty() ||
        !columns.removed.empty())
        return Outcome::Different;
    return is_complete(old_table, new_table, comparison) ? Outcome::Equal : Outcome::Incomplete;
}

static bool is_complete(const Table& t)
{
    return !t.bad_text && t.open_quote == kNone && !t.without_value.count && !t.maybe_old.count &&
           !t.kept_apart.count;
}

bool is_complete(const Table& old_table, const Table& new_table, const Comparison& c)
{
    return !c.old_duplicates && !c.new_duplicates && !c.old_without_key && !c.new_without_key &&
           !c.above_differs && is_complete(old_table) && is_complete(new_table);
}

} // namespace ldd
