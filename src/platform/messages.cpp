#include "messages.h"

namespace ldd {

Message& Message::operator<<(std::string_view s)
{
    const size_t from = text_.size();
    if (ready_ && text_.append(s.data(), s.size()))
        remove_controls(from);
    return *this;
}

Message& Message::operator<<(const wchar_t* s)
{
    const size_t from = text_.size();
    if (ready_ && to_utf8(s, &text_))
        remove_controls(from);
    return *this;
}

Message& Message::operator<<(u64 v)
{
    char d[20];
    size_t at = sizeof(d);
    do {
        d[--at] = static_cast<char>('0' + v % 10);
        v /= 10;
    } while (v);
    return *this << std::string_view(d + at, sizeof(d) - at);
}

// The names of a file could move the cursor of the console or change its colors.
void Message::remove_controls(size_t from)
{
    for (size_t i = from; i < text_.size(); i++) {
        const u8 c = static_cast<u8>(text_[i]);
        if ((c < 0x20 && c != '\r' && c != '\n') || c == 0x7F)
            text_[i] = '?';
        else if (c >= 0x80 && c < 0xA0 && i > from && text_[i - 1] == '\xC2')
            text_[i] = '\xBF';
    }
}

std::string_view no_memory_text()
{
    return tr("No hay memoria suficiente.", "There is not enough memory.");
}

static std::string_view explain_workbook(const Side& side, Message* out)
{
    const std::string_view sheet(side.table.sheet.data(), side.table.sheet.size());
    Message& m = *out;
    switch (side.status) {
    case Status::Empty:
        if (side.size)
            m << tr("la hoja ", "the sheet ") << sheet << tr(" está vacía.", " is empty.");
        else
            m << tr("está vacío.", "is empty.");
        return "empty_file";
    case Status::FileTooBig:
        m << tr("pesa ", "is ") << side.size / 1000000 << tr(" MB; el máximo es ", " MB; the limit is ")
          << kMaxXlsxSize / 1000000 << " MB.";
        return "too_big";
    case Status::ContentTooBig:
        m << tr("ocupa demasiado al descomprimirlo. El máximo es ", "is too large once decompressed. The limit is ")
          << kMaxSheetSize / 1000000 << tr(" MB por hoja y ", " MB for each sheet and ") << kMaxPartSize / 1000000
          << tr(" MB de textos compartidos.", " MB of shared strings.");
        return "too_big";
    case Status::TextTooBig:
        m << tr("la hoja ", "the sheet ") << sheet
          << tr(" tiene demasiado texto en sus celdas. El máximo es ", " has too much text in its cells. The limit is ")
          << kFreeText / 1000000 << tr(" MB, o ", " MB, or ") << u64(kMostGrowth) << tr(" veces su XML.", " times its XML.");
        return "too_big";
    case Status::TooManyFiles:
        m << tr("tiene más de ", "has more than ") << u64(kMaxZipEntries) << tr(" archivos u hojas.", " files or sheets.");
        return "too_big";
    case Status::TooManyLevels:
        m << tr("su XML tiene más de ", "its XML has more than ") << u64(kMaxXmlLevels) << tr(" niveles.", " levels.");
        return "too_big";
    case Status::TooManyRows:
        m << tr("la hoja ", "the sheet ") << sheet << tr(" supera el máximo de ", " has more than ") << u64(kMaxSheetRows)
          << tr(" filas.", " rows.");
        return "too_big";
    case Status::TooManyColumns:
        m << tr("la hoja ", "the sheet ") << sheet << tr(" supera el máximo de ", " has more than ") << u64(kMaxColumns)
          << tr(" columnas.", " columns.");
        return "too_big";
    case Status::Damaged:
        m << tr("está dañado o no es un libro de Excel.", "is damaged, or it is not an Excel workbook.");
        return "damaged";
    case Status::BadXmlEncoding:
        m << tr("su XML no está en UTF-8. Guárdalo de nuevo en Excel.", "its XML is not UTF-8. Save it again in Excel.");
        return "not_supported";
    case Status::BinaryWorkbook:
        m << tr("tiene formato binario (.xlsb). Guárdalo como .xlsx en Excel.",
                "is a binary workbook (.xlsb). Save it as .xlsx in Excel.");
        return "not_supported";
    case Status::NoSheet:
        m << tr("no tiene hojas con celdas.", "has no sheets with cells.");
        return "no_sheet";
    case Status::SheetNotFound: {
        m << tr("no tiene la hoja \"", "has no sheet \"") << side.sheet << tr("\". Tiene: ", "\". It has: ");
        const size_t n = side.sheets.sheets.size();
        for (size_t i = 0; i < n && i < 30; i++)
            m << (i ? ", " : "") << side.sheets.name(i);
        m << (n > 30 ? "..." : ".");
        return "sheet_not_found";
    }
    default:
        return {};
    }
}

std::string_view explain(const Side& side, Message* out)
{
    Message& m = *out;
    switch (side.error) {
    case LoadError::CannotOpen:
        if (side.system_error == ERROR_FILE_NOT_FOUND || side.system_error == ERROR_PATH_NOT_FOUND) {
            m << tr("no existe.", "does not exist.");
            return "file_not_found";
        }
        m << tr("no se pudo abrir (error ", "could not be opened (error ") << u64(side.system_error) << ").";
        return "cannot_open";
    case LoadError::OldWorkbook:
        m << tr("tiene el formato antiguo de Excel (.xls). Guárdalo como .xlsx en Excel.",
                "has the old Excel format (.xls). Save it as .xlsx in Excel.");
        return "not_supported";
    case LoadError::Protected:
        m << tr("está protegido con contraseña. Guarda una copia sin contraseña.",
                "is protected with a password. Save a copy without it.");
        return "protected";
    case LoadError::WebPage:
        m << tr("es una página web o un XML, no un libro. Ábrelo en Excel y guárdalo como .xlsx.",
                "is a web page or an XML, not a workbook. Open it in Excel and save it as .xlsx.");
        return "not_supported";
    case LoadError::KeepsChanging:
        m << tr("otro programa lo está modificando.", "is being changed by another program.");
        return "file_changed";
    case LoadError::None:
    case LoadError::Reader:
        break;
    }
    if (side.is_workbook) {
        const std::string_view code = explain_workbook(side, out);
        if (!code.empty())
            return code;
    }
    switch (side.status) {
    case Status::Empty:
        m << tr("está vacío.", "is empty.");
        return "empty_file";
    case Status::FileTooBig:
        m << tr("pesa ", "is ") << side.size / 1000000 << " MB"
          << (side.size <= kMaxCsvSize ? tr(" y crece al convertirlo a UTF-8", " and grows when converted to UTF-8") : "")
          << tr("; el máximo es ", "; the limit is ") << kMaxCsvSize / 1000000 << " MB.";
        return "too_big";
    case Status::TooManyRows:
        m << tr("supera el máximo de ", "has more than ") << u64(kMaxRows) << tr(" filas.", " rows.");
        return "too_big";
    case Status::TooManyColumns:
        m << tr("la fila ", "row ") << u64(side.table.starts.size()) << tr(" supera el máximo de ", " has more than ")
          << u64(kMaxColumns) << tr(" columnas.", " columns.");
        return "too_big";
    case Status::NoHeaderRow:
        m << tr("no tiene la fila de encabezado indicada.", "does not have that header row.");
        return "no_header_row";
    case Status::ReadFailed:
        m << tr("no se pudo leer completo (error ", "could not be read to its end (error ") << u64(side.system_error) << ").";
        return "read_failed";
    case Status::NoMemory:
        m << no_memory_text();
        return "no_memory";
    default:
        m << tr("no se pudo leer.", "could not be read.");
        return "internal";
    }
}

} // namespace ldd
