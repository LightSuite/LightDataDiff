#include "export.h"

namespace ldd {

u64 rows_needed(const Document& document)
{
    u64 most = document.changed_cells;
    most = document.comparison.added > most ? document.comparison.added : most;
    most = document.comparison.removed > most ? document.comparison.removed : most;
    return most + 1;
}

void Export::run()
{
    const Document& d = *document;
    const Comparison& c = d.comparison;
    const ExportText text = {
        tr("Resumen", "Summary"), tr("Cambios", "Changes"), tr("Agregadas", "Added"), tr("Eliminadas", "Removed"),
        tr("Fila anterior", "Old row"), tr("Fila nueva", "New row"), tr("Columna", "Column"), tr("Valor anterior", "Old value"),
        tr("Valor nuevo", "New value"), tr("Variación", "Change"), tr("Fila", "Row"),
    };
    Array<char> names[2], keys, columns[2];
    status = Status::NoMemory;
    for (int i = 0; i < 2; i++) {
        const wchar_t* const file = (i ? d.new_path : d.old_path).data();
        const wchar_t* const slash = wcsrchr(file, L'\\');
        if (!names[i].init(1 << 20) || !to_utf8(slash ? slash + 1 : file, &names[i]))
            return;
    }
    // Names of columns, with commas.
    static constexpr size_t kMost = kMostCellText;
    const auto add_name = [](Array<char>* out, std::string_view name) {
        if (out->size() > kMost)
            return true;
        return (out->empty() || out->append(", ", 2)) && out->append(name.data(), name.size());
    };
    if (!keys.init(size_t(1) << 32) || !columns[0].init(size_t(1) << 32) || !columns[1].init(size_t(1) << 32))
        return;
    for (u32 i = 0; i < d.key_columns; i++) {
        if (!add_name(&keys, d.name(d.shown[i])))
            return;
    }
    for (const u32 column : d.columns.added) {
        if (!add_name(&columns[0], d.new_side.table.name(column)))
            return;
    }
    for (const u32 column : d.columns.removed) {
        if (!add_name(&columns[1], d.old_side.table.name(column)))
            return;
    }

    ExportLine lines[70];
    u32 count = 0;
    const auto line = [&](std::string_view label, std::string_view value) { lines[count++] = { label, value }; };
    const auto number = [&](std::string_view label, u64 value) { lines[count++] = { label, {}, value, true }; };
    const auto view = [](const Array<char>& s) { return std::string_view(s.data(), s.size()); };
    const Outcome found = outcome(d.old_side.table, d.new_side.table, d.columns, c);
    line(tr("Archivo anterior", "Old file"), view(names[0]));
    if (d.old_side.table.is_sheet)
        line(tr("Hoja", "Sheet"), view(d.old_side.table.sheet));
    number(tr("Filas", "Rows"), c.old_rows);
    line(tr("Archivo nuevo", "New file"), view(names[1]));
    if (d.new_side.table.is_sheet)
        line(tr("Hoja", "Sheet"), view(d.new_side.table.sheet));
    number(tr("Filas", "Rows"), c.new_rows);
    line(tr("Clave", "Key"), view(keys));
    line(tr("Resultado", "Result"), found == Outcome::Equal       ? tr("Sin cambios", "No changes")
                                    : found == Outcome::Different ? tr("Hay diferencias", "There are differences")
                                                                  : tr("Sin cambios, pero no se comparó todo", "No changes, but not everything was compared"));
    number(tr("Claves en ambos archivos", "Keys in both files"), u64(c.equal) + c.changed);
    number(tr("Filas iguales", "Equal rows"), c.equal);
    number(tr("Filas cambiadas", "Changed rows"), c.changed);
    number(tr("Celdas cambiadas", "Changed cells"), d.changed_cells);
    number(tr("Filas agregadas", "Added rows"), c.added);
    number(tr("Filas eliminadas", "Removed rows"), c.removed);
    number(tr("Filas sin comparar", "Rows not compared"), d.skipped());
    if (!columns[0].empty())
        line(tr("Columnas agregadas", "Added columns"), view(columns[0]));
    if (!columns[1].empty())
        line(tr("Columnas eliminadas", "Removed columns"), view(columns[1]));
    if (rows_needed(d) > kMaxSheetRows)
        line(tr("Advertencia", "Warning"), tr("hay más filas de las que admite una hoja de Excel: faltan las últimas",
                                              "there are more rows than an Excel sheet allows: the last ones are missing"));
    for (u32 i = 0; i < notes->size(); i++)
        line(i < notes->warnings() ? tr("Advertencia", "Warning") : tr("Aviso", "Notice"), (*notes)[i]);

    Report report = { {}, {}, &d.old_side.table, &d.new_side.table, &d.columns, &d.choice.key, &c, d.same_file };
    const Job job = { [](void* context) { return static_cast<Export*>(context)->stopped != 0; }, this };
    OutputFile file;
    status = Status::WriteFailed;
    if (file.create(path.data())) {
        status = write_xlsx(report, text, lines, count, job, file.sink(), &result);
        if (status == Status::Ok && !file.commit())
            status = Status::WriteFailed;
    }
    error = GetLastError();
}

} // namespace ldd
