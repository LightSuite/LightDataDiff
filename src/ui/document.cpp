#include "document.h"

namespace ldd {

template <class T>
static bool copy(const Array<T>& from, Array<T>* to)
{
    return to->init(from.size() + 1) && to->append(from.data(), from.size());
}

bool end_name(Array<char>* names, u32 pair)
{
    char place[sizeof(pair)];
    memcpy(place, &pair, sizeof(pair));
    return names->push(kNameEnd) && names->append(place, sizeof(place));
}

// The pair of the name at `from`, that moves after its place. Kept names always have both.
u32 Document::take_name(const Array<char>& names, size_t* from, u32 next) const
{
    const char* const name = names.data() + *from;
    const char* const end = static_cast<const char*>(memchr(name, kNameEnd, names.size() - *from));
    const std::string_view text(name, static_cast<size_t>(end - name));
    u32 place;
    memcpy(&place, end + 1, sizeof(place));
    *from += text.size() + 1 + sizeof(place);
    if (place < columns.pairs.size() && new_side.table.name(columns.pairs[place].new_column) == text)
        return place;
    return find_pair(new_side.table, columns, text, next);
}

bool Choice::copy(const Choice& other)
{
    for (int i = 0; i < 2; i++) {
        headers[i] = other.headers[i];
        if (!ldd::copy(other.files[i], &files[i]) || !ldd::copy(other.sheets[i], &sheets[i]))
            return false;
    }
    key = other.key;
    return ldd::copy(other.keys, &keys) && ldd::copy(other.answers, &answers);
}

Status Document::load(const Arguments* arguments, const Job& job, Reading* reading, Message* problem)
{
    if (!full_path(choice.files[0].data(), &old_path) || !full_path(choice.files[1].data(), &new_path))
        return Status::NoMemory;
    Side* const sides[] = { &old_side, &new_side };
    for (int i = 0; i < 2; i++) {
        sides[i]->path = (i ? new_path : old_path).data();
        sides[i]->options.header = choice.headers[i];
        sides[i]->sheet = { choice.sheets[i].data(), choice.sheets[i].size() };
    }
    load_both(&old_side, &new_side, job, reading);
    for (const Side* const side : sides) {
        if (side->error != LoadError::None)
            return side->status == Status::Ok ? Status::ReadFailed : side->status;
    }
    same_file = ldd::same_file(old_path.data(), new_path.data());
    Status status = match_columns(old_side.table, new_side.table, job, &columns);
    if (status != Status::Ok)
        return status;
    Arguments none;
    if (!read_formats(arguments ? *arguments : none, new_side.table, columns, &given, problem))
        return Status::NoMemory; // unless `problem` says something
    use_answers();
    status = choose_key();
    return status == Status::Ok ? compare_again(job) : status;
}

Status Document::choose_key()
{
    bool found = false;
    for (size_t from = 0; from < choice.keys.size();) {
        const u32 pair = take_name(choice.keys, &from, 0);
        key_not_found |= pair == kNone;
        if (pair != kNone)
            columns.pairs[pair].is_key = found = true;
    }
    if (found && !key_not_found)
        return Status::Ok;
    for (Pair& p : columns.pairs)
        p.is_key = false;
    u32 pair, bad;
    const Status status = propose_key(old_side.table, new_side.table, columns, &pair, &bad);
    no_good_key = status == Status::Ok && bad;
    if (status == Status::Ok)
        columns.pairs[pair].is_key = true;
    return status;
}

bool Document::keep_answers(Array<char>* out) const
{
    if (!out->init(size_t(1) << 32))
        return false;
    for (u32 i = 0; i < given.size(); i++) {
        if (given[i].point == Point::Unknown && given[i].orders == kAnyOrder)
            continue;
        const std::string_view name = new_side.table.name(columns.pairs[i].new_column);
        if (!out->append(name.data(), name.size()) || !end_name(out, i) || !out->push(static_cast<char>(given[i].point)) ||
            !out->push(static_cast<char>(given[i].orders)))
            return false;
    }
    return true;
}

// They are in the order of the columns, so that the search goes on from the last one. The columns can have
// changed since then: it does not insist.
void Document::use_answers()
{
    const Array<char>& answers = choice.answers;
    u32 next = 0, missing = 0;
    for (size_t from = 0; from < answers.size() && missing < 64; from += 2) {
        const u32 pair = take_name(answers, &from, next);
        if (pair == kNone) {
            missing++;
            continue;
        }
        next = pair + 1;
        if (given[pair].point == Point::Unknown)
            given[pair].point = static_cast<Point>(answers[from]);
        if (given[pair].orders == kAnyOrder)
            given[pair].orders = static_cast<u8>(answers[from + 1]);
    }
}

bool Document::keep_keys()
{
    if (!choice.keys.init(size_t(1) << 32))
        return false;
    for (u32 i = 0; i < columns.pairs.size(); i++) {
        const std::string_view name = new_side.table.name(columns.pairs[i].new_column);
        if (columns.pairs[i].is_key && (!choice.keys.append(name.data(), name.size()) || !end_name(&choice.keys, i)))
            return false;
    }
    return true;
}

Status Document::compare_again(const Job& job)
{
    comparison = Comparison();
    CompareOptions options;
    options.key = choice.key;
    options.given = given.data();
    Status status = compare(old_side.table, new_side.table, &columns, options, job, &comparison);
    if (status == Status::NeedsAnswer) {
        const Status found = find_examples(job);
        return found == Status::Ok ? status : found;
    }
    if (status == Status::Ok)
        status = list_rows();
    if (status == Status::Ok)
        status = list_columns();
    return status == Status::Ok ? count_changes(job) : status;
}

Status Document::find_examples(const Job& job)
{
    const Array<Question>& ask = comparison.ask;
    Array<u32> pending;
    RowReader reader;
    if (!examples.init(ask.size()) || !examples.resize(ask.size()) || !pending.init(ask.size()) || !reader.init(*this))
        return Status::NoMemory;
    for (u32 i = 0; i < ask.size(); i++) {
        examples[i] = kNone;
        if (!pending.push(i))
            return Status::NoMemory;
    }
    for (u32 row = new_side.table.first; row < new_side.table.rows && !pending.empty(); row++) {
        if (!(row & 1023) && job.stop())
            return Status::Cancelled;
        if (state(row) != RowState::Changed && state(row) != RowState::Equal)
            continue;
        reader.read(row);
        for (u32 i = 0; i < pending.size();) {
            const Pair& pair = columns.pairs[ask[pending[i]].pair];
            Value a, b;
            if (!reader.values({ pair.old_column, pair.new_column, kNone, false, 0, false }, &a, &b))
                return Status::NoMemory;
            if (compare_values(a, b, Format(), Format()) != CellDiff::Depends) {
                i++;
                continue;
            }
            examples[pending[i]] = row;
            pending[i] = pending[pending.size() - 1];
            pending.pop();
        }
    }
    return Status::Ok;
}

Status Document::list_rows()
{
    const Table& a = old_side.table;
    const Table& b = new_side.table;
    if (!rows.init(size_t(a.rows) + b.rows) || !changes.init(size_t(a.rows) + b.rows))
        return Status::NoMemory;
    const auto add = [&](u32 row) {
        const RowState s = state(row);
        if (s != RowState::Equal && s != RowState::Skipped && !changes.push(static_cast<u32>(rows.size())))
            return false;
        return rows.push(row);
    };
    // The rows that are only in the old file, up to the next one that is in both.
    const auto add_old = [&](u32 row) {
        for (; row < a.rows; row++) {
            const OldRow s = comparison.old_state(row);
            if (s == OldRow::Matched)
                break;
            if (s != OldRow::Blank && !add(row | kOldRow))
                return false;
        }
        return true;
    };
    if (!add_old(a.first))
        return Status::NoMemory;
    for (u32 row = b.first; row < b.rows; row++) {
        const NewRow s = comparison.state(row);
        if (s == NewRow::Blank)
            continue;
        if (!add(row) || ((s == NewRow::Equal || s == NewRow::Changed) && !add_old(comparison.old_row(row) + 1)))
            return Status::NoMemory;
    }
    return Status::Ok;
}

Status Document::list_columns()
{
    if (!shown.init(columns.pairs.size() + columns.added.size() + columns.removed.size()))
        return Status::NoMemory;
    key_columns = 0;
    // The columns of the new file in their order, with the key before the others.
    for (const bool keys : { true, false }) {
        u32 added = 0;
        for (u32 i = 0; i <= columns.pairs.size(); i++) {
            const u32 next = i < columns.pairs.size() ? columns.pairs[i].new_column : kNone;
            for (; !keys && added < columns.added.size() && columns.added[added] < next; added++) {
                if (!shown.push({ kNone, columns.added[added], kNone, false, 0, true }))
                    return Status::NoMemory;
            }
            if (next == kNone || columns.pairs[i].is_key != keys)
                continue;
            key_columns += keys;
            if (!shown.push({ columns.pairs[i].old_column, next, i, keys, 0, keys }))
                return Status::NoMemory;
        }
    }
    for (const u32 column : columns.removed) {
        if (!shown.push({ column, kNone, kNone, false, 0, true }))
            return Status::NoMemory;
    }
    return Status::Ok;
}

Status Document::count_changes(const Job& job)
{
    RowReader reader;
    if (!reader.init(*this))
        return Status::NoMemory;
    for (u32 i = 0; i < changes.size(); i++) {
        if (!(i & 1023) && job.stop())
            return Status::Cancelled;
        const u32 row = rows[changes[i]];
        if (state(row) != RowState::Changed)
            continue;
        reader.read(row);
        for (ShownColumn& column : shown) {
            Value a, b;
            if (column.pair == kNone || column.is_key)
                continue;
            if (!reader.values(column, &a, &b))
                return Status::NoMemory;
            column.changed += reader.differs(column, a, b);
        }
    }
    // The first one after the key is usually a name.
    main_columns = 0;
    changed_cells = 0;
    for (u32 i = 0; i < shown.size(); i++) {
        changed_cells += shown[i].changed;
        shown[i].is_main |= shown[i].changed || i == key_columns;
        main_columns += shown[i].is_main;
    }
    return Status::Ok;
}

bool filter_rows(const Document& document, Filter filter, Array<u32>* out)
{
    if (filter == Filter::Skipped) {
        if (!out->init(document.skipped()))
            return false;
        for (u32 i = 0; i < document.rows.size() && out->size() < document.skipped(); i++) {
            if (document.state(document.rows[i]) == RowState::Skipped && !out->push(i))
                return false;
        }
        return true;
    }
    if (!out->init(document.changes.size()))
        return false;
    const RowState wanted = filter == Filter::Changed ? RowState::Changed
                            : filter == Filter::Added ? RowState::Added
                                                      : RowState::Removed;
    for (const u32 at : document.changes) {
        if ((filter == Filter::Changes || document.state(document.rows[at]) == wanted) && !out->push(at))
            return false;
    }
    return true;
}

bool RowReader::init(const Document& document)
{
    document_ = &document;
    const size_t old_size = document.old_side.table.columns.size(), new_size = document.new_side.table.columns.size();
    return old_cells_.init(old_size) && old_cells_.resize(old_size) && new_cells_.init(new_size) &&
           new_cells_.resize(new_size) && old_scratch_.init(document.old_side.table.text.size() + kPad) &&
           new_scratch_.init(document.new_side.table.text.size() + kPad);
}

static void read_cells(const Table& table, u32 row, Array<Cell>* cells)
{
    if (row != kNone)
        return read_row(table, row, cells);
    for (Cell& cell : *cells)
        cell = {};
}

void RowReader::read(u32 row)
{
    const RowState state = document_->state(row);
    const bool in_both = state == RowState::Equal || state == RowState::Changed;
    read_cells(document_->old_side.table,
               row & kOldRow ? row & ~kOldRow
               : in_both     ? document_->comparison.old_row(row)
                             : kNone,
               &old_cells_);
    read_cells(document_->new_side.table, row & kOldRow ? kNone : row, &new_cells_);
}

bool RowReader::values(const ShownColumn& column, Value* old_value, Value* new_value)
{
    return (column.old_column == kNone || cell_value(old_cells_[column.old_column], &old_scratch_, old_value)) &&
           (column.new_column == kNone || cell_value(new_cells_[column.new_column], &new_scratch_, new_value));
}

bool RowReader::differs(const ShownColumn& column, const Value& old_value, const Value& new_value) const
{
    if (column.pair == kNone || column.is_key)
        return false;
    const Pair& pair = document_->columns.pairs[column.pair];
    const CellDiff found = compare_values(old_value, new_value, pair.old_format, pair.new_format);
    return found != CellDiff::Same && found != CellDiff::SameValue;
}

} // namespace ldd
