#include "xlsx.h"

#include <algorithm>

namespace ldd {

namespace {

// A text inside of an Array that can still grow.
struct Span {
    u32 from, size;
};

enum class PartType : u8 { Other, Workbook, Worksheet, Strings, Styles };

// What the XML files use to name each other.
struct Relation {
    Span id;
    Span target;
    PartType type;
};

struct Relations {
    Array<Relation> list;
    Array<char> text;

    std::string_view get(Span s) const { return { text.data() + s.from, s.size }; }

    const Relation* find(std::string_view id) const
    {
        for (const Relation& r : list) {
            if (get(r.id) == id)
                return &r;
        }
        return nullptr;
    }

    const Relation* find(PartType type) const
    {
        for (const Relation& r : list) {
            if (r.type == type)
                return &r;
        }
        return nullptr;
    }
};

// Name of a part inside of the ZIP.
struct PartName {
    char text[1024];
    size_t size = 0;

    operator std::string_view() const { return { text, size }; }

    // `target` as it is seen from the part `base`: "worksheets/sheet1.xml", "/xl/styles.xml"...
    bool resolve(std::string_view base, std::string_view target)
    {
        size = 0;
        const size_t folder = base.rfind('/');
        if (!target.empty() && target[0] == '/')
            target.remove_prefix(1);
        else if (folder != std::string_view::npos && !add(base.substr(0, folder)))
            return false;
        while (!target.empty()) {
            const size_t end = target.find('/');
            const std::string_view step = target.substr(0, end);
            if (step == "..") {
                const size_t up = std::string_view(*this).rfind('/');
                size = up == std::string_view::npos ? 0 : up;
            } else if (!step.empty() && step != "." && !add(step)) {
                return false;
            }
            target = end == std::string_view::npos ? std::string_view() : target.substr(end + 1);
        }
        return true;
    }

    bool add(std::string_view s) // with a / before it
    {
        if (size + s.size() + 1 > sizeof(text))
            return false;
        if (size)
            text[size++] = '/';
        memcpy(text + size, s.data(), s.size());
        size += s.size();
        return true;
    }
};

// Without prefix: r:id is id.
std::string_view local(std::string_view name)
{
    const size_t colon = name.rfind(':');
    return colon == std::string_view::npos ? name : name.substr(colon + 1);
}

bool ends_with(std::string_view s, std::string_view end)
{
    return s.size() >= end.size() && s.substr(s.size() - end.size()) == end;
}

bool is_true(std::string_view s) { return s == "1" || s == "true"; }

// A number that is not one, or that is too large, is kNone.
u32 to_u32(std::string_view s)
{
    u32 v = 0;
    if (s.empty() || s.size() > 9)
        return kNone;
    for (const char c : s) {
        if (c < '0' || c > '9')
            return kNone;
        v = v * 10 + static_cast<u32>(c - '0');
    }
    return v;
}

// Column of a cell such as AB12, from 1. Zero if it is not one, or if it is of another row.
u32 to_column(std::string_view cell, u32 row)
{
    u32 column = 0;
    size_t i = 0;
    for (; i < cell.size() && i < 5 && cell[i] >= 'A' && cell[i] <= 'Z'; i++)
        column = column * 26 + static_cast<u32>(cell[i] - 'A' + 1);
    return to_u32(cell.substr(i)) == row ? column : 0;
}

bool same_name(std::string_view a, std::string_view b) // Excel does not mind upper and lower case
{
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); i++) {
        const char x = a[i], y = b[i];
        if (x != y && ((x ^ y) != 32 || (x | 32) < 'a' || (x | 32) > 'z'))
            return false;
    }
    return true;
}

class XlsxLoader {
public:
    XlsxLoader(const XlsxOptions& options, const Job& job, Table* table, SheetList* list)
        : options_(options), job_(job), table_(*table), list_(*list)
    {
    }

    Status run(const Source& source)
    {
        Status status = read_file(source);
        if (status == Status::Ok)
            status = zip_.open(file_);
        if (status == Status::Ok)
            status = read_workbook();
        if (status == Status::Ok)
            status = read_styles();
        if (status == Status::Ok)
            status = read_strings();
        if (status == Status::Ok)
            status = read_sheet();
        return status;
    }

private:
    Status read_file(const Source& source)
    {
        if (!source.size)
            return Status::Empty;
        if (source.size > kMaxXlsxSize)
            return Status::FileTooBig;
        const size_t size = static_cast<size_t>(source.size);
        if (!file_.init(size + kPad) || !file_.resize(size + kPad))
            return Status::NoMemory;
        for (size_t at = 0; at < size;) {
            if (job_.stop())
                return Status::Cancelled;
            const long long n = source.read(source.context, file_.data() + at, size - at);
            if (n <= 0)
                return Status::ReadFailed;
            at += static_cast<size_t>(n);
        }
        return Status::Ok;
    }

    // `size` receives how many bytes of XML it has.
    Status open(XmlReader* xml, std::string_view part, u64 max_size, size_t* size)
    {
        const Zip::Entry* const entry = zip_.find(part);
        if (!entry)
            return Status::Damaged;
        *size = static_cast<size_t>(entry->size);
        return xml->open(zip_, *entry, max_size, job_);
    }

    // Goes inside of the main element.
    static Status root(XmlReader* xml, std::string_view name)
    {
        bool found;
        const Status status = xml->child(0, &found);
        return status != Status::Ok ? status : found && xml->name() == name ? Status::Ok : Status::Damaged;
    }

    // Adds the value of an attribute. The Array has room for a whole part.
    static bool keep(std::string_view value, Array<char>* text, Span* out)
    {
        const size_t from = text->size();
        u64 bad = 0;
        if (!append_xml(value, false, text, &bad))
            return false;
        *out = { static_cast<u32>(from), static_cast<u32>(text->size() - from) };
        return true;
    }

    // Of the part `base`. Without that file, there are none.
    Status read_relations(std::string_view base, Relations* out)
    {
        PartName name;
        const size_t slash = base.rfind('/');
        const size_t folder = slash == std::string_view::npos ? 0 : slash + 1;
        if (base.size() + 16 > sizeof(name.text))
            return Status::Damaged;
        for (const std::string_view s : { base.substr(0, folder), std::string_view("_rels/"),
                                          base.substr(folder), std::string_view(".rels") }) {
            memcpy(name.text + name.size, s.data(), s.size());
            name.size += s.size();
        }
        if (!out->list.init(0) || !out->text.init(0))
            return Status::NoMemory;
        if (!zip_.find(name))
            return Status::Ok;
        XmlReader xml;
        size_t size = 0;
        Status status = open(&xml, name, kMaxPartSize, &size);
        if (status == Status::Ok)
            status = root(&xml, "Relationships");
        if (status != Status::Ok)
            return status;
        if (!out->list.init(kMaxZipEntries) || !out->text.init(size + kPad))
            return Status::NoMemory;
        for (;;) {
            bool found;
            status = xml.child(1, &found);
            if (status != Status::Ok)
                return status;
            if (!found)
                break;
            Relation r = {};
            bool external = false;
            std::string_view key, value;
            while (xml.attribute(&key, &value)) {
                if (key == "Id" || key == "Target") {
                    if (!keep(value, &out->text, key == "Id" ? &r.id : &r.target))
                        return Status::NoMemory;
                } else if (key == "Type") {
                    r.type = ends_with(value, "/officeDocument")  ? PartType::Workbook
                             : ends_with(value, "/worksheet")     ? PartType::Worksheet
                             : ends_with(value, "/sharedStrings") ? PartType::Strings
                             : ends_with(value, "/styles")        ? PartType::Styles
                                                                  : PartType::Other;
                } else if (key == "TargetMode") {
                    external = value == "External";
                }
            }
            if (out->list.size() == kMaxZipEntries)
                return Status::TooManyFiles;
            if (!external && !out->list.push(r))
                return Status::NoMemory;
        }
        return xml.finish();
    }

    Status read_workbook()
    {
        Relations package;
        Status status = read_relations("", &package);
        if (status != Status::Ok)
            return status;
        const Relation* const main = package.find(PartType::Workbook);
        if (!book_name_.resolve("", main ? package.get(main->target) : "xl/workbook.xml"))
            return Status::Damaged;
        if (ends_with(book_name_, ".bin"))
            return Status::BinaryWorkbook;
        XmlReader xml;
        size_t size = 0;
        status = open(&xml, book_name_, kMaxPartSize, &size);
        if (status == Status::Ok)
            status = read_relations(book_name_, &relations_);
        if (status == Status::Ok)
            status = root(&xml, "workbook");
        if (status != Status::Ok)
            return status;
        if (!list_.sheets.init(kMaxZipEntries) || !list_.names.init(size + kPad) ||
            !sheets_.init(kMaxZipEntries))
            return Status::NoMemory;
        for (;;) {
            bool found;
            status = xml.child(1, &found);
            if (status != Status::Ok)
                return status;
            if (!found)
                break;
            std::string_view key, value;
            if (xml.name() == "workbookPr") {
                while (xml.attribute(&key, &value))
                    from_1904_ |= key == "date1904" && is_true(value);
            } else if (xml.name() == "calcPr") {
                while (xml.attribute(&key, &value))
                    calculate_ |= (key == "fullCalcOnLoad" && is_true(value)) ||
                                  (key == "calcCompleted" && !is_true(value));
            } else if (xml.name() == "sheets") {
                status = read_sheet_names(&xml);
                if (status != Status::Ok)
                    return status;
            }
        }
        status = xml.finish();
        return status == Status::Ok ? choose_sheet() : status;
    }

    Status read_sheet_names(XmlReader* xml)
    {
        Array<char> id;
        if (!id.init(kMaxTag))
            return Status::NoMemory;
        for (;;) {
            bool found;
            const Status status = xml->child(2, &found);
            if (status != Status::Ok || !found)
                return status;
            if (sheet_elements_++ == kMaxZipEntries) // each one is looked for among all the relations
                return Status::TooManyFiles;
            Span name = {}, id_span = {};
            bool hidden = false;
            std::string_view key, value;
            id.clear();
            while (xml->attribute(&key, &value)) {
                if (key == "name") {
                    if (!keep(value, &list_.names, &name))
                        return Status::NoMemory;
                } else if (key == "state") {
                    hidden = value != "visible";
                } else if (key != "id" && local(key) == "id") { // r:id
                    id.clear();
                    if (!keep(value, &id, &id_span))
                        return Status::NoMemory;
                }
            }
            const Relation* const r = relations_.find({ id.data(), id.size() });
            if (!r)
                return Status::Damaged;
            if (r->type != PartType::Worksheet) // a chart
                continue;
            if (list_.sheets.size() == kMaxZipEntries)
                return Status::TooManyFiles;
            if (!list_.sheets.push({ name.from, name.size, hidden }) || !sheets_.push(r->target))
                return Status::NoMemory;
        }
    }

    Status choose_sheet()
    {
        const size_t n = list_.sheets.size();
        if (!n)
            return Status::NoSheet;
        size_t chosen = n;
        for (size_t i = 0; i < n && chosen == n; i++) {
            if (options_.sheet.empty() ? !list_.sheets[i].hidden : list_.name(i) == options_.sheet)
                chosen = i;
        }
        for (size_t i = 0; i < n && chosen == n; i++) {
            if (options_.sheet.empty() || same_name(list_.name(i), options_.sheet))
                chosen = i;
        }
        if (chosen == n)
            return Status::SheetNotFound;
        const std::string_view name = list_.name(chosen);
        if (!table_.sheet.init(name.size() + 1) || !table_.sheet.append(name.data(), name.size()))
            return Status::NoMemory;
        table_.other_sheets = static_cast<u32>(n - 1);
        return sheet_name_.resolve(book_name_, relations_.get(sheets_[chosen])) ? Status::Ok
                                                                                : Status::Damaged;
    }

    Status read_styles()
    {
        if (!styles_.init(0))
            return Status::NoMemory;
        const Relation* const r = relations_.find(PartType::Styles);
        PartName name;
        if (!r)
            return Status::Ok;
        XmlReader xml;
        size_t size = 0;
        Status status = name.resolve(book_name_, relations_.get(r->target)) ? Status::Ok : Status::Damaged;
        if (status == Status::Ok)
            status = open(&xml, name, kMaxPartSize, &size);
        if (status == Status::Ok)
            status = root(&xml, "styleSheet");
        if (status != Status::Ok)
            return status;

        Array<u64> formats; // id and DateStyle
        Array<char> code;
        bool has_formats = false;
        if (!formats.init(kMaxFormats) ||
            !styles_.init(size / 4 + 1) ||
            !code.init(kMaxTag))
            return Status::NoMemory;
        for (;;) {
            bool found;
            status = xml.child(1, &found);
            if (status != Status::Ok)
                return status;
            if (!found)
                break;
            const bool is_formats = xml.name() == "numFmts";
            if (!is_formats && xml.name() != "cellXfs")
                continue;
            if (is_formats && has_formats) // it would sort them all again for each one
                return Status::Damaged;
            has_formats |= is_formats;
            for (;;) {
                status = xml.child(2, &found);
                if (status != Status::Ok)
                    return status;
                if (!found)
                    break;
                if (is_formats && formats.size() == kMaxFormats)
                    return Status::Damaged;
                u32 id = 0;
                Span span;
                std::string_view key, value;
                code.clear();
                while (xml.attribute(&key, &value)) {
                    if (key == "numFmtId")
                        id = to_u32(value);
                    else if (key == "formatCode" && !keep(value, &code, &span))
                        return Status::NoMemory;
                }
                if (is_formats) {
                    const DateStyle style = date_style({ code.data(), code.size() });
                    if (!formats.push(u64(id) << 32 | static_cast<u32>(style)))
                        return Status::NoMemory;
                    continue;
                }
                const u64* const f = std::lower_bound(formats.begin(), formats.end(), u64(id) << 32);
                if (!styles_.push(f != formats.end() && *f >> 32 == id
                                      ? static_cast<DateStyle>(*f & 0xFF)
                                      : date_style(id)))
                    return Status::NoMemory;
            }
            if (is_formats) // always before the styles
                std::sort(formats.begin(), formats.end());
        }
        return xml.finish();
    }

    // A text of several pieces, each with its own format. The phonetic guide is left out.
    static Status read_rich_text(XmlReader* xml, u32 depth, Array<char>* out)
    {
        for (;;) {
            bool found;
            Status status = xml->child(depth, &found);
            if (status != Status::Ok || !found)
                return status;
            if (xml->name() == "t") {
                status = xml->content(depth + 1, out);
            } else if (xml->name() == "r") {
                for (;;) {
                    status = xml->child(depth + 1, &found);
                    if (status != Status::Ok || !found)
                        break;
                    if (xml->name() == "t")
                        status = xml->content(depth + 2, out);
                    if (status != Status::Ok)
                        break;
                }
            }
            if (status != Status::Ok)
                return status;
        }
    }

    // Resolves the last text added to `out`.
    bool escapes(Array<char>* out, size_t from)
    {
        return out->resize(from + resolve_escapes(out->data() + from, out->size() - from, &table_.bad_text));
    }

    Status read_strings()
    {
        if (!strings_.init(0) || !string_starts_.init(1) || !string_starts_.push(0))
            return Status::NoMemory;
        const Relation* const r = relations_.find(PartType::Strings);
        PartName name;
        if (!r)
            return Status::Ok;
        XmlReader xml;
        size_t size = 0;
        Status status = name.resolve(book_name_, relations_.get(r->target)) ? Status::Ok : Status::Damaged;
        if (status == Status::Ok)
            status = open(&xml, name, kMaxPartSize, &size);
        if (status == Status::Ok)
            status = root(&xml, "sst");
        if (status != Status::Ok)
            return status;
        if (!strings_.init(size + kPad) || !string_starts_.init(size / 4 + 2) || !string_starts_.push(0))
            return Status::NoMemory;
        for (;;) {
            bool found;
            status = xml.child(1, &found);
            if (status != Status::Ok)
                return status;
            if (!found)
                break;
            const size_t from = strings_.size();
            status = read_rich_text(&xml, 2, &strings_);
            if (status != Status::Ok)
                return status;
            if (!escapes(&strings_, from) || !string_starts_.push(static_cast<u32>(strings_.size())))
                return Status::NoMemory;
        }
        status = xml.finish();
        table_.bad_text += xml.bad_text();
        return status;
    }

    Status read_sheet()
    {
        table_.is_sheet = true;
        table_.delimiter = kSheetDelimiter;
        XmlReader xml;
        size_t size = 0;
        Status status = open(&xml, sheet_name_, kMaxSheetSize, &size);
        if (status == Status::Ok)
            status = root(&xml, "worksheet");
        if (status != Status::Ok)
            return status;
        if (!table_.text.init(kMaxText + kPad) || !table_.starts.init(size_t(kMaxSheetRows) + 1) ||
            !table_.starts.push(0) || !hidden_.init(kMaxColumns) ||
            !value_.init(size + kPad))
            return Status::NoMemory;
        // A few KB can ask for GBs: a long text in every cell, or only the last cell of each row.
        const u64 most = u64(size) * kMostGrowth;
        max_text_ = static_cast<size_t>(most < kFreeText ? kFreeText : most < kMaxText ? most : kMaxText);
        for (;;) {
            bool found;
            status = xml.child(1, &found);
            if (status != Status::Ok)
                return status;
            if (!found)
                break;
            if (xml.name() == "cols")
                status = read_columns(&xml);
            else if (xml.name() == "sheetData")
                status = read_rows(&xml);
            else
                continue;
            if (status != Status::Ok)
                return status;
            if (table_.rows) // nothing else is needed
                break;
        }
        status = xml.finish();
        if (status != Status::Ok)
            return status;
        table_.bad_text += xml.bad_text();
        // Apache POI can leave a 0.0 in every formula, to be calculated by whoever opens the file.
        // Excel writes a zero as 0.
        if (calculate_ || zeros_ == formulas_.count)
            table_.maybe_old = formulas_;
        if (!table_.rows)
            return Status::Empty;
        const size_t end = table_.text.size();
        if (!table_.text.resize(end + kPad))
            return Status::NoMemory;
        memset(table_.text.data() + end, 0, kPad);
        for (const Range& r : hidden_) {
            const u32 to = r.to < widest_ ? r.to : widest_;
            table_.hidden_columns += to >= r.from ? to - r.from + 1 : 0;
        }
        return name_columns(&table_, options_.header, widest_);
    }

    Status read_columns(XmlReader* xml)
    {
        for (;;) {
            bool found;
            const Status status = xml->child(2, &found);
            if (status != Status::Ok || !found)
                return status;
            Range r = { 0, 0 };
            bool is_hidden = false;
            std::string_view key, value;
            while (xml->attribute(&key, &value)) {
                if (key == "min")
                    r.from = to_u32(value);
                else if (key == "max")
                    r.to = to_u32(value);
                else if (key == "hidden")
                    is_hidden = is_true(value);
            }
            if (r.from < next_range_ || r.to < r.from || r.to > kMaxColumns)
                continue; // it is only for a notice
            next_range_ = r.to + 1;
            if (is_hidden && !hidden_.push(r))
                return Status::NoMemory;
        }
    }

    Status read_rows(XmlReader* xml)
    {
        Array<u32>& starts = table_.starts;
        for (;;) {
            bool found;
            Status status = xml->child(2, &found);
            if (status != Status::Ok)
                return status;
            if (!found)
                break;
            if (xml->name() != "row")
                continue;
            u32 row = static_cast<u32>(starts.size()); // from 1
            bool is_hidden = false;
            std::string_view key, value;
            while (xml->attribute(&key, &value)) {
                if (key == "r")
                    row = to_u32(value);
                else if (key == "hidden")
                    is_hidden = is_true(value);
            }
            if (row < starts.size())
                return Status::Damaged;
            if (row > kMaxSheetRows)
                return Status::TooManyRows;
            const size_t from = table_.text.size();
            while (starts.size() < row) { // the ones without cells are not in the file
                if (!starts.push(static_cast<u32>(from)))
                    return Status::NoMemory;
            }
            status = read_cells(xml, row);
            if (status != Status::Ok)
                return status;
            const size_t end = table_.text.size();
            if (!starts.push(static_cast<u32>(end)))
                return Status::NoMemory;
            if (end != from) {
                table_.rows = row;
                table_.hidden_rows += is_hidden;
            }
        }
        // Without the last rows, if they only have formats.
        return starts.resize(size_t(table_.rows) + 1) ? Status::Ok : Status::NoMemory;
    }

    Status read_cells(XmlReader* xml, u32 row)
    {
        u32 column = 0; // of the last cell, from 1
        u32 written = 1; // column where the text of the row is
        for (;;) {
            bool found;
            Status status = xml->child(3, &found);
            if (status != Status::Ok || !found)
                return status;
            if (xml->name() != "c")
                continue;
            u32 at = column + 1, style = 0;
            std::string_view key, value;
            Type type = Type::Number;
            bool is_error = false, has_more = false;
            while (xml->attribute(&key, &value)) {
                if (key == "r")
                    at = to_column(value, row);
                else if (key == "s")
                    style = to_u32(value);
                else if (key == "t")
                    type = type_of(value), is_error = value == "e";
                else if (key == "vm")
                    has_more = true;
            }
            if (at <= column)
                return Status::Damaged;
            if (at > kMaxColumns)
                return Status::TooManyColumns;
            column = at;

            bool has_value = false, is_formula = false;
            value_.clear();
            for (;;) {
                status = xml->child(4, &found);
                if (status != Status::Ok)
                    return status;
                if (!found)
                    break;
                const std::string_view name = xml->name();
                if (name == "v") {
                    has_value = true;
                    status = xml->content(5, &value_);
                } else if (name == "is") {
                    has_value = true;
                    status = read_rich_text(xml, 5, &value_);
                } else if (name == "f") {
                    is_formula = true;
                }
                if (status != Status::Ok)
                    return status;
            }
            if (is_formula) {
                // An empty text is a result; an empty number is not.
                if (!has_value || (value_.empty() && type != Type::Text))
                    note(&table_.without_value, row, column);
                else {
                    note(&formulas_, row, column);
                    zeros_ += type == Type::Number && std::string_view(value_.data(), value_.size()) == "0.0";
                }
            }
            if (is_error && has_more) // an image, or an error newer than the format: it is in other part
                note(&table_.kept_apart, row, column);
            if (value_.empty())
                continue;
            status = put(type, style, column, &written);
            if (status != Status::Ok)
                return status;
        }
    }

    static void note(SheetCells* cells, u32 row, u32 column)
    {
        if (!cells->count++) {
            cells->row = row;
            cells->column = column;
        }
    }

    enum class Type : u8 { Number, Shared, Text, Bool, Date };

    static Type type_of(std::string_view t)
    {
        return t == "s"   ? Type::Shared
               : t == "n" ? Type::Number
               : t == "b" ? Type::Bool
               : t == "d" ? Type::Date
                          : Type::Text; // str, inlineStr and e
    }

    // Adds what is in value_ to the row.
    Status put(Type type, u32 style, u32 column, u32* written)
    {
        std::string_view s(value_.data(), value_.size());
        Kind kind = Kind::Text;
        char made[kMaxValue];
        size_t n = 0;
        switch (type) {
        case Type::Shared: {
            const u32 i = to_u32(trim(s));
            if (i >= string_starts_.size() - 1)
                return Status::Damaged;
            s = { strings_.data() + string_starts_[i], string_starts_[i + 1] - string_starts_[i] };
            break;
        }
        case Type::Text:
            if (!escapes(&value_, 0))
                return Status::NoMemory;
            s = { value_.data(), value_.size() };
            break;
        case Type::Bool:
            s = trim(s);
            if (is_true(s) || s == "0" || s == "false") {
                kind = Kind::Bool;
                s = is_true(s) ? "TRUE" : "FALSE";
            }
            break;
        case Type::Date:
            n = read_date(s, kYearFirst, made);
            kind = Kind::Date;
            break;
        case Type::Number: {
            s = trim(s);
            const DateStyle shown = style < styles_.size() ? styles_[style] : DateStyle::None;
            if (shown != DateStyle::None) {
                n = date_text(s, shown, from_1904_, made);
                kind = Kind::Date;
            }
            if (!n) {
                n = number_text(s, made);
                kind = Kind::Number;
            }
            break;
        }
        }
        if (n)
            s = { made, n };
        else if (kind == Kind::Date || kind == Kind::Number)
            kind = Kind::Text; // it is not what it says
        if (s.empty())
            return Status::Ok;

        const size_t before = column - *written; // empty cells
        const size_t mark = kind != Kind::Text;
        const size_t from = table_.text.size();
        if (before + mark + s.size() > max_text_ - from)
            return Status::TextTooBig;
        if (!table_.text.resize(from + before + mark + s.size()))
            return Status::NoMemory;
        char* to = table_.text.data() + from;
        for (size_t i = 0; i < before; i++)
            *to++ = kSheetDelimiter;
        if (mark)
            *to++ = static_cast<char>(kSheetKind + static_cast<char>(kind));
        memcpy(to, s.data(), s.size());
        *written = column;
        widest_ = column > widest_ ? column : widest_;
        return Status::Ok;
    }

    struct Range {
        u32 from, to; // columns, from 1
    };

    static constexpr size_t kMaxText = kMaxCsvSize; // a row start has four bytes
    static constexpr size_t kMaxFormats = 1 << 20;
    static constexpr size_t kMaxTag = 1 << 20;      // more than what PartReader has at once

    const XlsxOptions& options_;
    const Job& job_;
    Table& table_;
    SheetList& list_;

    Array<char> file_;
    Zip zip_;
    PartName book_name_, sheet_name_;
    Relations relations_; // of the workbook
    Array<Span> sheets_;  // targets of the ones in list_
    u32 sheet_elements_ = 0; // also the ones that are not worksheets
    bool from_1904_ = false;
    bool calculate_ = false; // its formulas may have old values
    SheetCells formulas_;    // with a value
    u32 zeros_ = 0;          // how many of them have a 0.0
    Array<DateStyle> styles_;
    Array<char> strings_;
    Array<u32> string_starts_;
    Array<Range> hidden_;
    u32 next_range_ = 1; // of columns, from 1
    size_t max_text_ = 0;
    Array<char> value_; // of the cell being read
    u32 widest_ = 0;
};

} // namespace

Status load_xlsx(const Source& source, const XlsxOptions& options, const Job& job, Table* out,
                 SheetList* list)
{
    return XlsxLoader(options, job, out, list).run(source);
}

} // namespace ldd
