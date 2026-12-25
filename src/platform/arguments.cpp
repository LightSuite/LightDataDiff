#include "arguments.h"

namespace ldd {

static bool equal(const wchar_t* a, const wchar_t* b) { return wcscmp(a, b) == 0; }

std::string_view usage_text()
{
    return tr("Uso: LightDataDiff.exe anterior.xlsx nuevo.csv --key columna --json salida.json\r\n"
              "Opciones: --key (se repite), --old-sheet hoja, --new-sheet hoja, --old-header-row n,\r\n"
              "--new-header-row n, --decimal columna=. o columna=, --date columna=dmy, mdy o ymd,\r\n"
              "y --key-ignore zeros o spaces",
              "Usage: LightDataDiff.exe old.xlsx new.csv --key column --json output.json\r\n"
              "Options: --key (can be repeated), --old-sheet sheet, --new-sheet sheet, --old-header-row n,\r\n"
              "--new-header-row n, --decimal column=. or column=, --date column=dmy, mdy or ymd,\r\n"
              "and --key-ignore zeros or spaces");
}

// Zero if it does not end in =dmy, =mdy or =ymd, after some name.
static u8 order_of(const wchar_t* value)
{
    const size_t size = wcslen(value);
    const wchar_t* const end = size < 5 ? L"" : value + size - 4;
    return equal(end, L"=dmy")   ? kDayFirst
           : equal(end, L"=mdy") ? kMonthFirst
           : equal(end, L"=ymd") ? kYearFirst
                                 : 0;
}

bool parse_arguments(int count, wchar_t** values, Arguments* out, Message* problem)
{
    const size_t most = static_cast<size_t>(count);
    if (!out->keys.init(most) || !out->decimals.init(most) || !out->dates.init(most))
        return false;
    const auto wrong = [&](std::string_view what, const wchar_t* value) {
        *problem << what << value;
        return false;
    };
    const auto no_value = [&](const wchar_t* name) { return wrong(tr("Falta el valor de ", "Missing the value of "), name); };
    for (const wchar_t* const* v = values + 1; v < values + count; v++) {
        const wchar_t* const name = *v;
        if (name[0] != L'-' || name[1] != L'-') {
            if (out->file_count == 2)
                return wrong(tr("Sobra un archivo: ", "One file too many: "), name);
            out->files[out->file_count++] = name;
            continue;
        }
        const wchar_t* const value = v + 1 < values + count ? *++v : nullptr;
        if (!value)
            return no_value(name);
        if (equal(name, L"--json")) {
            continue;
        } else if (equal(name, L"--key")) {
            if (!out->keys.push(value))
                return false;
        } else if (equal(name, L"--decimal")) {
            const size_t size = wcslen(value);
            if (size < 3 || value[size - 2] != L'=' || (value[size - 1] != L'.' && value[size - 1] != L','))
                return wrong(tr("--decimal espera columna=. o columna=, y no ", "--decimal needs column=. or column=, and not "),
                             value);
            if (!out->decimals.push(value))
                return false;
        } else if (equal(name, L"--date")) {
            if (!order_of(value))
                return wrong(tr("--date espera columna=dmy, mdy o ymd, y no ", "--date needs column=dmy, mdy or ymd, and not "),
                             value);
            if (!out->dates.push(value))
                return false;
        } else if (equal(name, L"--old-sheet") || equal(name, L"--new-sheet")) {
            if (!*value)
                return no_value(name);
            out->sheet[name[2] == L'n'] = value;
        } else if (equal(name, L"--old-header-row") || equal(name, L"--new-header-row")) {
            int row = 0;
            for (const wchar_t* c = value; *c; c++) {
                if (*c < L'0' || *c > L'9' || row > 99999999)
                    return wrong(tr("No es un número de fila: ", "It is not the number of a row: "), value);
                row = row * 10 + (*c - L'0');
            }
            if (!*value)
                return no_value(name);
            out->header[name[2] == L'n'] = row;
        } else if (equal(name, L"--key-ignore")) {
            if (equal(value, L"zeros"))
                out->key.ignore_zeros = true;
            else if (equal(value, L"spaces"))
                out->key.ignore_spaces = true;
            else
                return wrong(tr("--key-ignore espera zeros o spaces, y no ", "--key-ignore needs zeros or spaces, and not "),
                             value);
        } else {
            return wrong(tr("Opción desconocida: ", "Unknown option: "), name);
        }
    }
    return true;
}

u32 find_pair(const Table& new_table, const Columns& columns, std::string_view name, u32 from)
{
    name = trim(name);
    for (u32 i = from; i < columns.pairs.size(); i++) {
        if (new_table.name(columns.pairs[i].new_column) == name)
            return i;
    }
    return kNone;
}

bool read_formats(const Arguments& arguments, const Table& new_table, const Columns& columns, Array<Format>* out,
                  Message* problem)
{
    if (!out->init(columns.pairs.size()) || !out->resize(columns.pairs.size()))
        return false;
    for (Format& format : *out)
        format = Format();
    for (const bool dates : { false, true }) {
        for (const wchar_t* value : dates ? arguments.dates : arguments.decimals) {
            // The name of a column and some characters more.
            const size_t suffix = dates ? 4 : 2;
            Array<char> text;
            if (!text.init(1 << 20) || !to_utf8(value, &text))
                return false;
            const std::string_view name(text.data(), text.size() - suffix);
            u32 pair = find_pair(new_table, columns, name, 0);
            if (pair == kNone) {
                *problem << (dates ? "--date" : "--decimal")
                         << tr(" nombra una columna que no está en ambos archivos: ", " names a column that is not in both files: ")
                         << value;
                return false;
            }
            for (; pair != kNone; pair = find_pair(new_table, columns, name, pair + 1)) { // a name can be repeated
                if (dates)
                    (*out)[pair].orders = order_of(value);
                else
                    (*out)[pair].point = value[wcslen(value) - 1] == L'.' ? Point::Dot : Point::Comma;
            }
        }
    }
    return true;
}

void list_names(Message* message, std::string_view which, const Table& table)
{
    Message& m = *message;
    m << which << " (";
    if (table.header == kNone)
        m << tr("sin encabezado", "without header");
    else
        m << tr("encabezado en la fila ", "header in row ") << u64(table.header) + 1;
    if (table.is_sheet)
        m << tr(", hoja ", ", sheet ") << std::string_view(table.sheet.data(), table.sheet.size());
    else
        m << tr(", separador ", ", separator ")
          << (table.delimiter == '\t' ? tr("tabulación", "tab") : std::string_view(&table.delimiter, 1));
    m << "): ";
    const size_t n = table.columns.size();
    for (u32 i = 0; i < n && i < 30; i++)
        m << (i ? ", " : "") << table.name(i);
    if (n > 30)
        m << "...";
}

} // namespace ldd
