#include "summary.h"

namespace ldd {

void Notes::add(const Text& text)
{
    if (!text.size)
        return;
    ok_ = ok_ && count_ < sizeof(ends_) / sizeof(ends_[0]) && text_.append(text.data, text.size);
    if (ok_)
        ends_[count_++] = static_cast<u32>(text_.size());
}

// "AB12"
static void put_place(const SheetCells& cells, Text* out)
{
    char where[16];
    size_t at = sizeof(where);
    for (u32 v = cells.row; v; v /= 10)
        where[--at] = static_cast<char>('0' + v % 10);
    for (u32 v = cells.column; v; v = (v - 1) / 26)
        where[--at] = static_cast<char>('A' + (v - 1) % 26);
    *out << std::string_view(where + at, sizeof(where) - at);
}

bool Notes::make(const Document& d)
{
    const Comparison& c = d.comparison;
    count_ = warnings_ = 0;
    ok_ = text_.init(1 << 16);
    const auto where = [](bool is_new) { return is_new ? tr(" en el nuevo", " in the new file") : tr(" en el anterior", " in the old file"); };
    if (d.skipped()) {
        const bool repeated = c.old_duplicates + c.new_duplicates != 0, empty = c.old_without_key + c.new_without_key != 0;
        Text t;
        t.count(d.skipped(), tr("fila sin comparar: ", "row not compared: "), tr("filas sin comparar: ", "rows not compared: "))
            << (repeated && empty ? tr("clave repetida o vacía", "repeated or empty key")
                : repeated        ? tr("clave repetida", "repeated key")
                                  : tr("clave vacía", "empty key"));
        add(t);
    }
    if (c.above_differs) {
        Text t;
        add(t << tr("texto distinto sobre el encabezado", "other text above the header"));
    }
    for (const bool is_new : { false, true }) {
        const Table& table = is_new ? d.new_side.table : d.old_side.table;
        if (table.open_quote != kNone) {
            Text t;
            add(t << tr("comilla sin cerrar en la fila ", "unclosed quote in row ") << u64(table.open_quote) + 1 << where(is_new));
        }
        if (table.bad_text) {
            Text t;
            add(t.count(table.bad_text, tr("carácter dañado", "damaged character"), tr("caracteres dañados", "damaged characters"))
                << where(is_new));
        }
        const auto cells = [&](const SheetCells& found, std::string_view one, std::string_view many) {
            Text t;
            if (!found.count)
                return;
            t.count(found.count, one, many) << where(is_new) << (found.count == 1 ? tr(", en ", ", at ") : tr(", la primera en ", ", the first at "));
            put_place(found, &t);
            add(t);
        };
        cells(table.without_value, tr("fórmula sin valor guardado", "formula without a saved value"),
              tr("fórmulas sin valor guardado", "formulas without a saved value"));
        cells(table.maybe_old, tr("fórmula que puede tener un valor antiguo", "formula that may have an old value"),
              tr("fórmulas que pueden tener un valor antiguo", "formulas that may have old values"));
        cells(table.kept_apart, tr("celda con una imagen o un error, sin comparar", "cell with a picture or an error, not compared"),
              tr("celdas con una imagen o un error, sin comparar", "cells with a picture or an error, not compared"));
    }
    warnings_ = count_;

    if (d.same_file) {
        Text t;
        add(t << tr("los dos lados son el mismo archivo", "both sides are the same file"));
    }
    if (c.format_only) {
        Text t;
        add(t.count(c.format_only, tr("celda con otro formato y el mismo valor", "cell with another format and the same value"),
                    tr("celdas con otro formato y el mismo valor", "cells with another format and the same value")));
    }
    if (d.columns.reordered) {
        Text t;
        add(t << tr("las columnas están en otro orden", "the columns are in another order"));
    }
    if (c.above && !c.above_differs) {
        Text t;
        add(t << tr("hay texto sobre el encabezado, igual en ambos", "there is text above the header, the same in both"));
    }
    if (d.columns.repeated) {
        Text t;
        add(t.count(d.columns.repeated, tr("nombre de columna repetido", "repeated column name"),
                    tr("nombres de columna repetidos", "repeated column names")));
    }
    if (d.columns.ignored) {
        Text t;
        add(t.count(d.columns.ignored, tr("columna sin nombre ni datos, ignorada", "column without name or data, ignored"),
                    tr("columnas sin nombre ni datos, ignoradas", "columns without name or data, ignored")));
    }
    for (const bool is_new : { false, true }) {
        const Table& table = is_new ? d.new_side.table : d.old_side.table;
        const auto some = [&](u32 n, std::string_view one, std::string_view many) {
            Text t;
            if (n)
                add(t.count(n, one, many) << where(is_new));
        };
        some(is_new ? c.new_blank : c.old_blank, tr("línea vacía omitida", "blank line skipped"),
             tr("líneas vacías omitidas", "blank lines skipped"));
        some(table.short_rows, tr("fila con celdas de menos", "row with fewer cells"), tr("filas con celdas de menos", "rows with fewer cells"));
        some(table.long_rows, tr("fila con celdas de más", "row with more cells"), tr("filas con celdas de más", "rows with more cells"));
        some(table.hidden_rows, tr("fila oculta, comparada", "hidden row, compared"), tr("filas ocultas, comparadas", "hidden rows, compared"));
        some(table.hidden_columns, tr("columna oculta, comparada", "hidden column, compared"),
             tr("columnas ocultas, comparadas", "hidden columns, compared"));
        some(table.other_sheets, tr("hoja más, sin comparar,", "more sheet, not compared,"), tr("hojas más, sin comparar,", "more sheets, not compared,"));
    }
    return ok_;
}

} // namespace ldd
