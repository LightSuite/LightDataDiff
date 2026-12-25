#include "automatic.h"

#include "arguments.h"

namespace ldd {

static constexpr int kError = 2;

bool wants_automatic(int count, wchar_t** arguments)
{
    for (int i = 1; i < count; i++) {
        if (!wcscmp(arguments[i], L"--json"))
            return true;
    }
    return false;
}

// To the console that started the program, or to where its errors are redirected.
static void print_error(std::string_view text)
{
    HANDLE out = GetStdHandle(STD_ERROR_HANDLE);
    HANDLE console = INVALID_HANDLE_VALUE;
    if (!out || out == INVALID_HANDLE_VALUE || GetFileType(out) == FILE_TYPE_UNKNOWN) {
        if (!AttachConsole(ATTACH_PARENT_PROCESS))
            return;
        console = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (console == INVALID_HANDLE_VALUE)
            return;
        out = console;
    }
    DWORD mode, done;
    if (GetConsoleMode(out, &mode)) {
        wchar_t wide[2048];
        const int n = MultiByteToWideChar(CP_UTF8, 0, text.data(),
                                          static_cast<int>(text.size() < 2048 ? text.size() : 2047),
                                          wide, 2047);
        wide[n] = L'\n';
        WriteConsoleW(out, wide, static_cast<DWORD>(n + 1), &done, nullptr);
    } else {
        WriteFile(out, text.data(), static_cast<DWORD>(text.size()), &done, nullptr);
        WriteFile(out, "\r\n", 2, &done, nullptr);
    }
    if (console != INVALID_HANDLE_VALUE)
        CloseHandle(console);
}

namespace {

class Automatic {
public:
    int run(int count, wchar_t** values)
    {
        if (!parse(count, values))
            return kError;
        Side* const sides[2] = { &old_, &new_ };
        for (int i = 0; i < 2; i++) {
            sides[i]->path = arguments_.files[i];
            sides[i]->options.header = arguments_.header[i];
            if (!arguments_.sheet[i])
                continue;
            if (!sheets_[i].init(1 << 20) || !to_utf8(arguments_.sheet[i], &sheets_[i]))
                return fail_memory();
            sides[i]->sheet = { sheets_[i].data(), sheets_[i].size() };
        }
        load_both(&old_, &new_, job_);
        for (const Side* side : sides) {
            Message message;
            message << side->path << ": ";
            if (side->error != LoadError::None) {
                const std::string_view code = explain(*side, &message);
                return fail(code, message);
            }
            if (!side->sheet.empty() && !side->is_workbook)
                return fail("usage", message << tr("no es un libro de Excel, así que no tiene hojas que elegir.",
                                                   "is not an Excel workbook, so it has no sheets to choose."));
        }

        Status status = match_columns(old_.table, new_.table, job_, &columns_);
        if (status == Status::NoCommonColumn) {
            Message message;
            message << tr("Los archivos no tienen columnas en común.", "The files have no columns in common.");
            list_both(&message);
            return fail("no_common_columns", message);
        }
        if (status != Status::Ok)
            return fail_status(status);
        const int code = choose_key();
        if (code)
            return code;
        Message problem;
        if (!read_formats(arguments_, new_.table, columns_, &given_, &problem))
            return fail_parsing(problem);

        CompareOptions options;
        options.key = arguments_.key;
        options.given = given_.data();
        status = compare(old_.table, new_.table, &columns_, options, job_, &comparison_);
        if (status == Status::NeedsAnswer)
            return fail_question();
        if (status != Status::Ok)
            return fail_status(status);

        Array<char> old_path, new_path;
        if (!old_path.init(1 << 20) || !new_path.init(1 << 20) || !to_utf8(old_.path, &old_path) ||
            !to_utf8(new_.path, &new_path))
            return fail_memory();
        Report report;
        report.old_path = { old_path.data(), old_path.size() };
        report.new_path = { new_path.data(), new_path.size() };
        report.old_table = &old_.table;
        report.new_table = &new_.table;
        report.columns = &columns_;
        report.key = &arguments_.key;
        report.comparison = &comparison_;
        report.same_file = same_file(old_.path, new_.path);
        OutputFile file;
        if (!file.create(arguments_.json))
            return fail_output();
        status = write_json(report, job_, file.sink());
        if (status == Status::WriteFailed)
            return fail_output();
        if (status != Status::Ok) {
            file.discard();
            return fail_status(status);
        }
        if (!file.commit())
            return fail_output();
        switch (outcome(old_.table, new_.table, columns_, comparison_)) {
        case Outcome::Equal: return 0;
        case Outcome::Different: return 1;
        case Outcome::Incomplete: return 3;
        }
        return kError;
    }

private:
    // Also leaves the error in the JSON file, so an old result is never read as the new one.
    int fail(std::string_view code, std::string_view message)
    {
        print_error(message);
        OutputFile file;
        if (arguments_.json && file.create(arguments_.json) &&
            write_json_error(code, message, file.sink()) == Status::Ok)
            file.commit();
        return kError;
    }

    int fail_memory() { return fail("no_memory", no_memory_text()); }

    int fail_usage(std::string_view problem)
    {
        Message message;
        message << problem << "\r\n" << usage_text();
        return fail("usage", message);
    }

    int fail_parsing(std::string_view problem) { return problem.empty() ? fail_memory() : fail("usage", problem); }

    bool parse(int count, wchar_t** values)
    {
        // First the output, so that any other mistake is also written there.
        for (int i = 1; i + 1 < count; i++) {
            if (!wcscmp(values[i], L"--json") && wcsncmp(values[i + 1], L"--", 2) != 0)
                arguments_.json = values[i + 1];
        }
        // Errors are written too, so this goes before finding any other mistake.
        for (int i = 1; arguments_.json && i < count; i++) {
            if (values[i] != arguments_.json && same_file(values[i], arguments_.json)) {
                arguments_.json = nullptr; // never touch an input file
                return fail("usage", tr("--json apunta a uno de los archivos que se comparan.",
                                        "--json is one of the files to compare.")),
                       false;
            }
        }
        Message problem;
        if (!parse_arguments(count, values, &arguments_, &problem))
            return std::string_view(problem).empty() ? fail_memory() : fail_usage(problem), false;
        if (!arguments_.json)
            return fail_usage(tr("Falta el valor de --json", "Missing the value of --json")), false;
        if (arguments_.file_count < 2)
            return fail_usage(tr("Faltan los dos archivos.", "The two files are missing.")), false;
        return true;
    }

    void list_both(Message* message)
    {
        *message << "\r\n";
        list_names(message, tr("Anterior", "Old"), old_.table);
        *message << "\r\n";
        list_names(message, tr("Nuevo", "New"), new_.table);
        *message << tr("\r\nSi el encabezado está en otra fila, usa --old-header-row o --new-header-row.",
                       "\r\nIf the header is in another row, use --old-header-row or --new-header-row.");
    }

    int choose_key()
    {
        if (arguments_.keys.empty()) {
            u32 pair, bad;
            const Status status = propose_key(old_.table, new_.table, columns_, &pair, &bad);
            if (status != Status::Ok)
                return fail_status(status);
            Message message;
            message << tr("Falta --key con la columna que identifica cada fila.",
                          "Missing --key with the column that identifies each row.");
            if (!bad)
                message << tr(" Sugerida: ", " Suggested: ") << new_.table.name(columns_.pairs[pair].new_column);
            return fail("key_missing", message);
        }
        for (const wchar_t* key : arguments_.keys) {
            Array<char> name;
            if (!name.init(1 << 20) || !to_utf8(key, &name))
                return fail_memory();
            const u32 pair = find_pair(new_.table, columns_, { name.data(), name.size() }, 0);
            if (pair == kNone) {
                Message message;
                message << tr("La columna clave \"", "The key column \"") << key
                        << tr("\" no está en ambos archivos.", "\" is not in both files.");
                list_both(&message);
                return fail("key_not_found", message);
            }
            columns_.pairs[pair].is_key = true;
        }
        return 0;
    }

    void list_questions(Message* message, bool about_dates, std::string_view first, std::string_view last)
    {
        bool any = false;
        for (const Question& q : comparison_.ask) {
            if (q.about_dates != about_dates)
                continue;
            *message << (any ? ", " : first) << new_.table.name(columns_.pairs[q.pair].new_column);
            any = true;
        }
        if (any)
            *message << last;
    }

    int fail_question()
    {
        Message message;
        list_questions(&message, false,
                       tr("No se sabe si el punto o la coma son decimales en: ",
                          "It is not clear if the dot or the comma is the decimal sign in: "),
                       tr(".\r\nIndica --decimal columna=. o --decimal columna=, para cada una.",
                          ".\r\nUse --decimal column=. or --decimal column=, for each one."));
        const bool numbers = !std::string_view(message).empty();
        if (numbers && comparison_.ask.size() > 1)
            message << "\r\n";
        list_questions(&message, true,
                       tr("No se sabe si va primero el día o el mes en: ", "It is not clear if the day or the month goes first in: "),
                       tr(".\r\nIndica --date columna=dmy, columna=mdy o columna=ymd para cada una.",
                          ".\r\nUse --date column=dmy, column=mdy or column=ymd for each one."));
        return fail(numbers ? "ambiguous_number" : "ambiguous_date", message);
    }

    int fail_output()
    {
        const u64 error = GetLastError();
        Message message;
        message << tr("No se pudo escribir ", "Could not write ") << arguments_.json << " (error " << error << ").";
        arguments_.json = nullptr;
        return fail("write_failed", message);
    }

    int fail_status(Status status)
    {
        return status == Status::NoMemory
                   ? fail_memory()
                   : fail("internal", tr("No se pudo completar la comparación.", "The comparison could not be completed."));
    }

    Arguments arguments_;
    Array<char> sheets_[2]; // names asked for
    Job job_;
    Side old_, new_;
    Columns columns_;
    Comparison comparison_;
    Array<Format> given_; // what --decimal and --date say of each pair
};

} // namespace

int run_automatic(int count, wchar_t** arguments)
{
    use_system_language();
    return Automatic().run(count, arguments);
}

} // namespace ldd
