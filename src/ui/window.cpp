#include "window.h"

#include <new>

#include <commdlg.h>
#include <objbase.h>
#include <shellapi.h>
#include <windowsx.h>

#include "../app_version.h"
#include "access.h"

namespace ldd {

static constexpr UINT_PTR kSlowTimer = 1;
static constexpr u32 kMostCopied = 100000; // rows

double now_ms()
{
    static LARGE_INTEGER frequency;
    LARGE_INTEGER t;
    if (!frequency.QuadPart)
        QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart) * 1000 / static_cast<double>(frequency.QuadPart);
}

void wait_frame()
{
    using Flush = HRESULT(WINAPI*)();
    static const Flush flush = from_system<Flush>(L"dwmapi.dll", "DwmFlush");
    if (!flush || FAILED(flush()))
        Sleep(8);
}

static void show_box(HWND over, std::string_view text)
{
    Array<wchar_t> wide;
    if (!wide.init(text.size() + 1) || !wide.resize(text.size() + 1))
        return;
    const int size = static_cast<int>(text.size()), n = MultiByteToWideChar(CP_UTF8, 0, text.data(), size, wide.data(), size);
    wide[static_cast<size_t>(n)] = 0;
    MessageBoxW(over, wide.data(), L"LightDataDiff", MB_OK | MB_ICONWARNING);
}

// ---- Comparison ----

DWORD WINAPI Window::work(void* context)
{
    Work& w = *static_cast<Work*>(context);
    delete w.old_document;
    w.told = GetTickCount64();
    const Job job = { [](void* c) {
                         Work& w = *static_cast<Work*>(c);
                         const ULONGLONG now = GetTickCount64();
                         if (now - w.told > 100) {
                             w.told = now;
                             PostMessageW(w.window, kProgress, w.number, 0);
                         }
                         return w.reading.stopped();
                     },
                      &w };
    const double from = now_ms();
    w.status = w.load ? w.document->load(w.arguments, job, &w.reading, &w.problem) : w.document->compare_again(job);
    w.took = now_ms() - from;
    PostMessageW(w.window, kCompared, 0, reinterpret_cast<LPARAM>(&w));
    return 0;
}

bool Window::busy()
{
    if (export_)
        MessageBeep(MB_OK);
    return export_ != nullptr;
}

// The caller has checked busy().
void Window::begin(bool load)
{
    if (work_)
        work_->reading.stop(); // it deletes itself when it ends
    work_ = nullptr;
    stop_search();
    notes_open_ = false;
    dismissed_ = 0;
    said_ = Text();
    can_open_ = false;
    focus_ = kNothing;
    panel_since_ = GetTickCount64();

    table_.hold(); // most comparisons end before there is time to see anything else
    Work* const w = new (std::nothrow) Work;
    Document* next = document_;
    if (load) {
        next = new (std::nothrow) Document;
        if (next && !next->choice.copy(choice_)) {
            delete next;
            next = nullptr;
        }
    } else {
        next->choice.key = choice_.key;
    }
    HANDLE thread = nullptr;
    if (w && next) {
        w->window = window_;
        w->number = ++numbers_;
        w->document = next;
        w->old_document = load ? document_ : nullptr;
        w->load = load;
        w->arguments = load ? &arguments_ : nullptr;
        document_ = nullptr;
        percent_ = 0;
        panel_count_ = 0;
        panel_button(tr("Cancelar", "Cancel"), kCancel);
        work_ = w;
        thread = CreateThread(nullptr, 0, work, w, 0, nullptr);
    }
    if (!thread) { // the document of before may be half gone
        work_ = nullptr;
        if (w)
            delete w->old_document;
        delete w;
        delete next;
        document_ = nullptr;
        status_ = Status::NoMemory;
        show_problem();
        return;
    }
    CloseHandle(thread);
    screen_ = Screen::Working;
    waiting_ = true;
    SetTimer(window_, kSlowTimer, 150, nullptr);
}

void Window::cancel()
{
    if (!work_)
        return;
    work_->reading.stop();
    work_ = nullptr;
    KillTimer(window_, kSlowTimer);
    waiting_ = false;
    status_ = Status::Cancelled;
    show_problem();
}

void Window::finished(Work* w)
{
    if (w != work_) { // it was cancelled
        delete w->document;
        delete w;
        return;
    }
    KillTimer(window_, kSlowTimer);
    waiting_ = false;
    work_ = nullptr;
    document_ = w->document;
    took_ = w->took;
    status_ = w->status;
    problem_.clear();
    problem_ << std::string_view(w->problem);
    const bool loaded = w->load;
    delete w;
    if ((status_ == Status::Ok || status_ == Status::NeedsAnswer) && !document_->keep_answers(&choice_.answers))
        choice_.answers.clear(); // it will ask again
    if (status_ == Status::NeedsAnswer) {
        question_ = 0;
        for_all_ = true;
        ask();
        return;
    }
    if (status_ == Status::Ok && loaded)
        arguments_.decimals.clear(), arguments_.dates.clear(); // they were for the first files
    const Filter filter = loaded || table_.filter() == Filter::Skipped ? Filter::Changes : table_.filter();
    if (status_ == Status::Ok && (!notes_.make(*document_) || !fonts_.load_directwrite() || !table_.show(document_, filter)))
        status_ = Status::NoMemory;
    if (status_ != Status::Ok) {
        show_problem();
        return;
    }
    screen_ = Screen::Ready;
    table_.restyle(false);
    update_title();
    place();
    SetFocus(table_shown() ? table_.window() : window_);
    access_changed(this);
    if (search_open_)
        start_search();
    Message told; // only the last one that is announced is always heard
    Text text;
    label(kFilter + static_cast<int>(Filter::Changes), &text);
    told << text << ". ";
    if (!table_shown()) {
        Message detail;
        panel_texts(&told, &detail);
        told << ". " << detail;
    }
    if (notes_.warnings()) {
        label(kNotes, &text);
        told << text;
    }
    announce(told);
#ifdef LDD_MEASURE
    extra_ready();
#endif
}

void Window::panel_button(std::string_view name, int does)
{
    if (panel_count_ == sizeof(panel_does_) / sizeof(panel_does_[0]))
        return;
    panel_names_[panel_count_] = Text();
    panel_names_[panel_count_] << name;
    panel_does_[panel_count_++] = does;
}

void Window::show_problem()
{
    screen_ = Screen::Problem;
    focus_ = kNothing;
    title_.clear();
    detail_.clear();
    panel_count_ = 0;
    const auto retry = [&] { panel_button(tr("Reintentar", "Try again"), kRetry); };
    if (status_ == Status::Cancelled) {
        title_ << tr("Comparación cancelada", "Comparison cancelled");
        panel_button(tr("Comparar de nuevo", "Compare again"), kRetry);
        panel_button(tr("Elegir otros archivos", "Choose other files"), kRestart);
    } else if (status_ == Status::NoCommonColumn && document_) {
        title_ << tr("Los archivos no tienen columnas en común", "The files have no columns in common");
        list_names(&detail_, tr("Anterior", "Old"), document_->old_side.table);
        detail_ << "\n";
        list_names(&detail_, tr("Nuevo", "New"), document_->new_side.table);
        detail_ << tr("\n¿El encabezado está en otra fila?", "\nIs the header in another row?");
        panel_button(tr("Encabezado del anterior", "Header of the old file"), kOldHeader);
        panel_button(tr("Encabezado del nuevo", "Header of the new file"), kNewHeader);
    } else if (!std::string_view(problem_).empty()) {
        title_ << tr("La línea de comandos no sirve para estos archivos", "The command line does not fit these files");
        detail_ << std::string_view(problem_);
        panel_button(tr("Comparar sin esas opciones", "Compare without those options"), kRetry);
    } else {
        title_ << tr("No se pudieron comparar los archivos", "The files could not be compared");
        bool told = false;
        for (int i = 0; i < 2 && document_; i++) {
            const Side& side = i ? document_->new_side : document_->old_side;
            if (side.error == LoadError::None)
                continue;
            detail_ << (told ? "\n" : "") << file_name(i) << ": ";
            explain(side, &detail_);
            told = true;
            const bool sheet = side.status == Status::SheetNotFound || side.status == Status::Empty;
            if (sheet && side.sheets.sheets.size() > 1)
                panel_button(i ? tr("Elegir la hoja del nuevo", "Choose the sheet of the new file")
                               : tr("Elegir la hoja del anterior", "Choose the sheet of the old file"),
                             i ? kNewFile : kOldFile);
            else
                panel_button(i ? tr("Elegir otro archivo nuevo", "Choose another new file")
                               : tr("Elegir otro archivo anterior", "Choose another old file"),
                             i ? kOpenNew : kOpenOld);
        }
        if (!told)
            detail_ << no_memory_text();
        retry();
    }
    update_title();
    place();
    if (GetFocus() != edit_)
        SetFocus(window_);
    access_changed(this);
    Message told;
    told << title_ << ". " << detail_;
    announce(told);
}

// The next question about a column that can be read in two ways.
void Window::ask()
{
    const Question& q = document_->comparison.ask[question_];
    const u32 row = document_->examples[question_];
    screen_ = Screen::Question;
    focus_ = kNothing;
    panel_since_ = GetTickCount64();
    title_.clear();
    detail_.clear();
    panel_count_ = 0;
    others_ = 0;
    for (u32 i = question_ + 1; i < document_->comparison.ask.size(); i++)
        others_ += document_->comparison.ask[i].about_dates == q.about_dates;

    RowReader reader;
    Value a, b;
    const Pair& pair = document_->columns.pairs[q.pair];
    if (row == kNone || !reader.init(*document_)) {
        status_ = Status::NoMemory;
        show_problem();
        return;
    }
    reader.read(row);
    if (!reader.values({ pair.old_column, pair.new_column, q.pair, false, 0, false }, &a, &b)) {
        status_ = Status::NoMemory;
        show_problem();
        return;
    }
    const std::string_view name = document_->new_side.table.name(pair.new_column);
    // The one that can be read in two ways.
    const auto several = [](u8 orders) { return (orders & (orders - 1)) != 0; };
    const bool is_old = a.kind == Kind::Text && (q.about_dates ? several(date_orders(a.text)) : point_evidence(a.text) == Evidence::Ambiguous);
    const std::string_view text = trim(is_old ? a.text : b.text).substr(0, 60);
    title_ << tr("¿Cómo se lee ", "How do you read ") << text << tr(" en la columna ", " in the column ") << name << "?";
    detail_ << tr("Anterior: ", "Old: ") << a.text.substr(0, 60) << tr("     Nuevo: ", "     New: ") << b.text.substr(0, 60)
            << tr("     Fila ", "     Row ") << u64(row) + 1
            << tr("\nNingún otro valor de esa columna lo aclara, y la respuesta cambia el resultado.",
                  "\nNo other value of that column makes it clear, and the answer changes the result.");
    if (q.about_dates) {
        static constexpr u8 kOrders[] = { kDayFirst, kMonthFirst, kYearFirst };
        const std::string_view names[] = { tr("Día, mes y año: ", "Day, month and year: "), tr("Mes, día y año: ", "Month, day and year: "),
                                           tr("Año, mes y día: ", "Year, month and day: ") };
        const u8 possible = date_orders(text);
        for (int i = 0; i < 3; i++) {
            char date[kMaxValue];
            Text option;
            const size_t size = read_date(text, kOrders[i], date);
            if (!(possible & kOrders[i]) || !size)
                continue;
            option << names[i] << std::string_view(date, size);
            options_[panel_count_] = kOrders[i];
            panel_button(option, kAnswer);
        }
    } else {
        const bool dot = text.find('.') != std::string_view::npos;
        for (const bool decimal : { false, true }) {
            char number[64];
            size_t size = 0;
            for (const char c : text) {
                if ((c == '.' || c == ',') && decimal)
                    number[size++] = decimal_sign();
                else if (c != '.' && c != ',')
                    number[size++] = c;
            }
            Text option;
            option << (dot ? tr("El punto ", "The dot ") : tr("La coma ", "The comma "))
                   << (decimal ? tr("es el signo decimal: ", "is the decimal sign: ") : tr("separa los miles: ", "separates thousands: "))
                   << std::string_view(number, size);
            options_[panel_count_] = static_cast<u8>(dot == decimal ? Point::Dot : Point::Comma);
            panel_button(option, kAnswer);
        }
    }
    update_title();
    place();
    SetFocus(window_);
    access_changed(this);
    announce(title_);
}

void Window::answer(u32 option)
{
    const Array<Question>& ask_list = document_->comparison.ask;
    const bool about_dates = ask_list[question_].about_dates;
    const auto give = [&](u32 i) {
        Format& given = document_->given[ask_list[i].pair];
        if (about_dates)
            given.orders = options_[option];
        else
            given.point = static_cast<Point>(options_[option]);
    };
    give(question_);
    if (for_all_) {
        for (u32 i = question_ + 1; i < ask_list.size(); i++) {
            if (ask_list[i].about_dates == about_dates)
                give(i);
        }
    }
    // The next one without an answer.
    while (++question_ < ask_list.size()) {
        const Format& given = document_->given[ask_list[question_].pair];
        if (ask_list[question_].about_dates ? given.orders == kAnyOrder : given.point == Point::Unknown)
            return ask();
    }
    begin(false);
}

// ---- Files ----

static const wchar_t* name_of(const wchar_t* path)
{
    const wchar_t* name = path;
    for (const wchar_t* p = path; *p; p++) {
        if (*p == L'\\' || *p == L'/')
            name = p + 1;
    }
    return name;
}

void Window::set_file(int which, const wchar_t* path)
{
    const wchar_t* const name = name_of(path);
    const bool first = choice_.files[which].empty(); // the command line can have told how to read it
    if (!choice_.files[which].init(wcslen(path) + 1) || !choice_.files[which].append(path, wcslen(path) + 1) ||
        !names_[which].init(wcslen(name) * 3 + 1) || !to_utf8(name, &names_[which])) {
        choice_.files[which].clear();
        names_[which].clear();
        no_memory();
    }
    if (first)
        return;
    choice_.headers[which] = -1;
    choice_.sheets[which].clear();
    choice_.keys.clear();
    choice_.answers.clear();
    choice_.key = KeyOptions();
}

void Window::compare_if_both()
{
    if (!choice_.files[0].empty() && !choice_.files[1].empty()) {
        begin(true);
    } else {
        screen_ = Screen::Start;
        place();
    }
}

static FILETIME written(const wchar_t* path)
{
    WIN32_FILE_ATTRIBUTE_DATA data = {};
    GetFileAttributesExW(path, GetFileExInfoStandard, &data);
    return data.ftLastWriteTime;
}

void Window::dropped(HDROP drop)
{
    static wchar_t paths[2][32768];
    const UINT n = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
    POINT p;
    DragQueryPoint(drop, &p);
    for (UINT i = 0; i < 2 && i < n; i++)
        DragQueryFileW(drop, i, paths[i], 32768);
    DragFinish(drop);
    if (!n || busy())
        return;
    if (n >= 2) {
        const FILETIME a = written(paths[0]), b = written(paths[1]);
        const bool swap = CompareFileTime(&a, &b) > 0;
        set_file(0, paths[swap]);
        set_file(1, paths[!swap]);
    } else {
        set_file(p.x < client_.right / 2 ? 0 : 1, paths[0]);
    }
    SetForegroundWindow(window_);
    compare_if_both();
}

using FileDialog = BOOL(WINAPI*)(OPENFILENAMEW*);

// The dialogs and the programs that open a file need it.
static void start_com()
{
    using Start = HRESULT(WINAPI*)(void*, DWORD);
    static const Start start = from_system<Start>(L"ole32.dll", "CoInitializeEx");
    static bool started;
    if (start && !started)
        started = SUCCEEDED(start(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE));
}

void Window::choose_file(int which)
{
    static const FileDialog dialog = from_system<FileDialog>(L"comdlg32.dll", "GetOpenFileNameW");
    static wchar_t path[32768];
    if (!dialog)
        return;
    start_com();
    path[0] = 0;
    OPENFILENAMEW open = { sizeof(open) };
    open.hwndOwner = window_;
    open.lpstrFilter = g_language == Language::Spanish ? L"CSV y Excel\0*.csv;*.tsv;*.txt;*.xlsx;*.xlsm\0Todos los archivos\0*.*\0"
                                                       : L"CSV and Excel\0*.csv;*.tsv;*.txt;*.xlsx;*.xlsm\0All files\0*.*\0";
    open.lpstrFile = path;
    open.nMaxFile = 32768;
    open.lpstrTitle = g_language == Language::Spanish ? which ? L"Archivo nuevo" : L"Archivo anterior" : which ? L"New file" : L"Old file";
    open.Flags = OFN_FILEMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR | OFN_DONTADDTORECENT | OFN_EXPLORER;
    if (!dialog(&open) || busy())
        return;
    set_file(which, path);
    compare_if_both();
}

// ---- Menus ----

static void add_item(HMENU menu, UINT flags, UINT_PTR id, std::string_view text, const wchar_t* key = nullptr)
{
    wchar_t wide[320], escaped[700];
    const int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size() < 300 ? text.size() : 300), wide, 300);
    int size = 0;
    for (int i = 0; i < n && i < 100; i++) {
        if (wide[i] == L'&')
            escaped[size++] = L'&';
        escaped[size++] = wide[i] < 32 ? L' ' : wide[i];
    }
    if (n > 100)
        escaped[size++] = L'…';
    escaped[size] = 0;
    if (key) {
        escaped[size++] = L'\t';
        wcscpy_s(escaped + size, 40, key);
    }
    AppendMenuW(menu, MF_STRING | flags, id, escaped);
}

int Window::show_menu(HMENU menu, int from) const
{
    POINT p = { px(8), px(60) };
    bool right = false;
    for (u32 i = 0; i < area_count_; i++) {
        if (areas_[i].action != from)
            continue;
        right = from == kOptions;
        p = { right ? areas_[i].r.right : areas_[i].r.left, areas_[i].r.bottom };
        break;
    }
    ClientToScreen(window_, &p);
    const int chosen = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | (right ? TPM_RIGHTALIGN : TPM_LEFTALIGN), p.x, p.y, 0,
                                      window_, nullptr);
    DestroyMenu(menu);
    return chosen;
}

// "Fila 2: sku, nombre, precio"
static void describe_header(const Table& table, u32 row, Text* out)
{
    Cell cells[6];
    Array<char> scratch;
    const u32 n = split_row(table, row, cells, 6);
    *out << tr("Fila ", "Row ") << u64(row) + 1 << ": ";
    if (!scratch.init(table.text.size() + kPad))
        return;
    for (u32 i = 0; i < n; i++) {
        std::string_view text;
        if (cell_text(cells[i], &scratch, &text))
            *out << (i ? ", " : "") << text.substr(0, 24);
    }
    if (n == 6)
        *out << "…";
}

enum : UINT { kDetect = 1, kWithoutHeader, kChooseFile, kFirstHeader = 100, kFirstSheet = 1000 };

static HMENU header_items(const Side& side, int chosen)
{
    const HMENU menu = CreatePopupMenu();
    add_item(menu, chosen < 0 ? MF_CHECKED : 0u, kDetect, tr("Detectar", "Detect"));
    add_item(menu, !chosen || (chosen < 0 && side.table.header == kNone) ? MF_CHECKED : 0u, kWithoutHeader,
             tr("Sin encabezado: comparar por posición", "Without header: compare by position"));
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    for (u32 row = 0; row < side.table.rows && row < 12; row++) {
        Text text;
        describe_header(side.table, row, &text);
        add_item(menu, side.table.header == row ? MF_CHECKED : 0u, kFirstHeader + row, text);
    }
    return menu;
}

void Window::header_menu(int which, int from)
{
    if (!document_)
        return;
    const u32 before = numbers_;
    const Side& side = which ? document_->new_side : document_->old_side;
    const int chosen = show_menu(header_items(side, choice_.headers[which]), from);
    if (!chosen || before != numbers_ || busy())
        return;
    choice_.headers[which] = chosen == kDetect ? -1 : chosen == kWithoutHeader ? 0 : chosen - static_cast<int>(kFirstHeader) + 1;
    begin(true);
}

void Window::file_menu(int which, int from)
{
    if (!document_)
        return choose_file(which);
    const u32 before = numbers_;
    const Side& side = which ? document_->new_side : document_->old_side;
    const HMENU menu = CreatePopupMenu();
    add_item(menu, 0, kChooseFile, tr("Elegir otro archivo…", "Choose another file…"));
    if (side.table.rows && side.error == LoadError::None) {
        const HMENU header = header_items(side, choice_.headers[which]);
        add_item(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(header), tr("Fila del encabezado", "Header row"));
    }
    const size_t sheets = side.sheets.sheets.size();
    if (sheets > 1) {
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        add_item(menu, MF_GRAYED, 0, tr("Hoja", "Sheet"));
        const std::string_view current(side.table.sheet.data(), side.table.sheet.size());
        for (size_t i = 0; i < sheets && i < 500; i++) {
            Text text;
            text << side.sheets.name(i) << (side.sheets.sheets[i].hidden ? tr(" (oculta)", " (hidden)") : "");
            add_item(menu, side.sheets.name(i) == current ? MF_CHECKED : 0u, kFirstSheet + i, text);
        }
        if (sheets > 500) {
            Text text;
            text << u64(sheets - 500) << (which ? tr(" hojas más: usa --new-sheet", " more sheets: use --new-sheet")
                                                : tr(" hojas más: usa --old-sheet", " more sheets: use --old-sheet"));
            add_item(menu, MF_GRAYED, 0, text);
        }
    }
    const int chosen = show_menu(menu, from);
    if (!chosen || before != numbers_ || busy())
        return;
    if (chosen == kChooseFile)
        return choose_file(which);
    if (chosen >= static_cast<int>(kFirstSheet)) {
        const std::string_view name = side.sheets.name(static_cast<size_t>(chosen) - kFirstSheet);
        Array<char>& sheet = choice_.sheets[which];
        if (!sheet.init(name.size()) || !sheet.append(name.data(), name.size()))
            return no_memory();
        choice_.headers[which] = -1;
    } else {
        choice_.headers[which] = chosen == kDetect ? -1 : chosen == kWithoutHeader ? 0 : chosen - static_cast<int>(kFirstHeader) + 1;
    }
    begin(true);
}

// The columns that are in both files. When they are many they go in groups.
static void column_items(HMENU menu, const Document& d, u32 first_id, bool without_key)
{
    const Array<Pair>& pairs = d.columns.pairs;
    const u32 count = static_cast<u32>(pairs.size());
    u32 group = 32;
    while (count > group * 32)
        group *= 2;
    HMENU to = menu;
    for (u32 i = 0; i < count; i++) {
        if (count > 40 && i % group == 0) {
            Text text;
            text << d.new_side.table.name(pairs[i].new_column).substr(0, 60) << " … "
                 << d.new_side.table.name(pairs[(i + group < count ? i + group : count) - 1].new_column).substr(0, 60);
            to = CreatePopupMenu();
            add_item(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(to), text);
        }
        if (!without_key || !pairs[i].is_key)
            add_item(to, !without_key && pairs[i].is_key ? MF_CHECKED : 0u, first_id + i, d.new_side.table.name(pairs[i].new_column));
    }
}

void Window::key_menu(int from, bool only_more)
{
    if (!document_ || document_->columns.pairs.empty())
        return;
    enum : u32 { kZeros = 1, kSpaces = 2, kOnly = 100, kMore = 100 + kMaxColumns };
    const u32 before = numbers_;
    const HMENU menu = CreatePopupMenu();
    if (only_more) {
        column_items(menu, *document_, kMore, true);
    } else {
        column_items(menu, *document_, kOnly, false);
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        if (document_->key_columns < document_->columns.pairs.size()) {
            const HMENU more = CreatePopupMenu();
            column_items(more, *document_, kMore, true);
            add_item(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(more), tr("Sumar otra columna a la clave", "Add another column to the key"));
        }
        add_item(menu, choice_.key.ignore_zeros ? MF_CHECKED : 0u, kZeros, tr("Ignorar los ceros iniciales", "Ignore leading zeros"));
        add_item(menu, choice_.key.ignore_spaces ? MF_CHECKED : 0u, kSpaces, tr("Ignorar los espacios de los extremos", "Ignore spaces at the ends"));
    }
    const u32 chosen = static_cast<u32>(show_menu(menu, from));
    if (!chosen || before != numbers_ || busy())
        return;
    if (chosen == kZeros || chosen == kSpaces) {
        bool& option = chosen == kZeros ? choice_.key.ignore_zeros : choice_.key.ignore_spaces;
        option = !option;
        begin(false);
    } else {
        set_key(chosen >= kMore ? chosen - kMore : chosen - kOnly, chosen >= kMore);
    }
}

void Window::set_key(u32 pair, bool more)
{
    Array<Pair>& pairs = document_->columns.pairs;
    for (u32 i = 0; i < pairs.size(); i++)
        pairs[i].is_key = i == pair || (more && pairs[i].is_key);
    const Array<char>& names = document_->choice.keys;
    if (!document_->keep_keys() || !choice_.keys.init(names.size() + 1) || !choice_.keys.append(names.data(), names.size()))
        no_memory(); // only matters if the files are read again
    document_->key_not_found = document_->no_good_key = false;
    begin(false);
}

void Window::options_menu(int from)
{
    enum : UINT { kReload = 1, kNew, kAbout, kTheme = 10, kLanguage = 20 };
    const HMENU menu = CreatePopupMenu(), themes = CreatePopupMenu(), languages = CreatePopupMenu();
    const bool both = !choice_.files[0].empty() && !choice_.files[1].empty();
    add_item(menu, both ? 0u : MF_GRAYED, kReload, tr("Volver a leer los archivos", "Read the files again"), L"F5");
    add_item(menu, screen_ == Screen::Start ? MF_GRAYED : 0u, kNew, tr("Comparar otros archivos", "Compare other files"));
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    const std::string_view theme_names[] = { tr("Como en Windows", "Same as Windows"), tr("Claro", "Light"), tr("Oscuro", "Dark") };
    for (u32 i = 0; i < 3; i++)
        add_item(themes, static_cast<u32>(settings_.theme) == i ? MF_CHECKED : 0u, kTheme + i, theme_names[i]);
    const std::string_view language_names[] = { theme_names[0], "Español", "English" };
    for (u32 i = 0; i < 3; i++)
        add_item(languages, settings_.language + 1 == static_cast<int>(i) ? MF_CHECKED : 0u, kLanguage + i, language_names[i]);
    add_item(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(themes), tr("Tema", "Theme"));
    add_item(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(languages), tr("Idioma", "Language"));
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    add_item(menu, 0, kAbout, "LightDataDiff " LDD_VERSION_ANSI);
    const u32 before = numbers_;
    const int chosen = show_menu(menu, from);
    if (chosen >= static_cast<int>(kLanguage)) {
        if (busy()) // the file that is being written has texts too
            return;
        settings_.language = chosen - static_cast<int>(kLanguage) - 1;
        settings_.apply_language();
        set_texts();
    } else if (chosen >= static_cast<int>(kTheme)) {
        settings_.theme = static_cast<ThemeChoice>(chosen - static_cast<int>(kTheme));
        restyle(false);
    } else if (chosen == kAbout) {
        const wchar_t* const text = g_language == Language::Spanish
                                        ? L"LightDataDiff " LDD_VERSION_WIDE L"\n\nCompara dos archivos CSV o Excel.\n"
                                          L"Los abre solo para leer y no usa la red.\n\nLicencia MIT."
                                        : L"LightDataDiff " LDD_VERSION_WIDE L"\n\nCompares two CSV or Excel files.\n"
                                          L"It only reads them, and it does not use the network.\n\nMIT License.";
        MessageBoxW(window_, text, L"LightDataDiff", MB_OK);
    } else if (chosen && before == numbers_ && !busy()) {
        if (chosen == kReload)
            begin(true);
        else
            restart();
    }
}

void Window::restart()
{
    if (work_)
        cancel();
    stop_search();
    search_open_ = notes_open_ = false;
    table_.show(nullptr, Filter::Changes);
    delete document_;
    document_ = nullptr;
    for (int i = 0; i < 2; i++) {
        choice_.files[i].clear();
        choice_.sheets[i].clear();
        choice_.headers[i] = -1;
        names_[i].clear();
    }
    choice_.keys.clear();
    choice_.answers.clear();
    choice_.key = KeyOptions();
    dismissed_ = 0;
    said_ = Text();
    can_open_ = false;
    numbers_++;
    screen_ = Screen::Start;
    focus_ = kNothing;
    update_title();
    place();
    SetFocus(window_);
    access_changed(this);
}

void Window::cell_menu(int x, int y)
{
    if (!table_shown())
        return;
    if (x == -1 && y == -1) { // from the keyboard
        const RECT r = table_.cell_area(table_.row(), table_.current_column());
        POINT p = { r.left, r.bottom };
        ClientToScreen(table_.window(), &p);
        x = p.x;
        y = p.y;
    }
    enum : UINT { kCell = 1, kOldCell, kRows };
    const HMENU menu = CreatePopupMenu();
    const u64 rows = u64(table_.last_selected()) - table_.first_selected() + 1;
    const bool old = rows == 1 && table_.has_old_value();
    if (rows == 1)
        add_item(menu, 0, kCell, old ? tr("Copiar el valor nuevo", "Copy the new value") : tr("Copiar el valor", "Copy the value"), L"Ctrl+C");
    if (old)
        add_item(menu, 0, kOldCell, tr("Copiar el valor anterior", "Copy the old value"));
    Text text;
    if (rows == 1)
        text << tr("Copiar la fila con sus títulos", "Copy the row with its titles");
    else
        text << tr("Copiar ", "Copy ") << rows << tr(" filas con sus títulos", " rows with their titles");
    add_item(menu, 0, kRows, text, rows == 1 ? nullptr : L"Ctrl+C");
    const u32 before = table_.generation();
    const int chosen = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, x, y, 0, window_, nullptr);
    DestroyMenu(menu);
    if (chosen && before == table_.generation())
        copy(chosen == kCell ? TableView::Copy::Cell : chosen == kOldCell ? TableView::Copy::OldCell : TableView::Copy::Rows);
}

// ---- Actions ----

void Window::no_memory()
{
    say(no_memory_text());
}

void Window::say(std::string_view text)
{
    if (screen_ != Screen::Ready)
        return show_box(window_, text);
    said_ = Text();
    said_ << text;
    can_open_ = false;
    dismissed_ &= ~kSaid;
    place();
    announce(text);
}

void Window::announce(std::string_view text) const
{
    access_announce(const_cast<Window*>(this), text);
}

void Window::copy(TableView::Copy what)
{
    if (!table_shown())
        return;
    if (what == TableView::Copy::Rows && table_.last_selected() - table_.first_selected() >= kMostCopied)
        return say(tr("Son demasiadas filas para copiarlas. Exporta los cambios con Ctrl+E.",
                      "Those are too many rows to copy. Export the changes with Ctrl+E."));
    Array<char> text;
    if (!table_.copy(what, &text) || text.size() > size_t(512) << 20)
        return no_memory();
    const int size = static_cast<int>(text.size());
    const int wide = size ? MultiByteToWideChar(CP_UTF8, 0, text.data(), size, nullptr, 0) : 0;
    const HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, (static_cast<size_t>(wide) + 1) * sizeof(wchar_t));
    wchar_t* const to = memory ? static_cast<wchar_t*>(GlobalLock(memory)) : nullptr;
    if (!to)
        return no_memory();
    if (size)
        MultiByteToWideChar(CP_UTF8, 0, text.data(), size, to, wide);
    to[wide] = 0;
    GlobalUnlock(memory);
    bool done = false;
    if (OpenClipboard(window_)) {
        done = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, memory);
        CloseClipboard();
    }
    if (done)
        return announce(tr("Copiado", "Copied"));
    GlobalFree(memory);
    say(tr("Otro programa está usando el portapapeles. Intenta de nuevo.", "Another program is using the clipboard. Try again."));
}

void Window::export_file()
{
    if (screen_ != Screen::Ready || busy())
        return;
    if (rows_needed(*document_) > kMaxSheetRows) {
        const wchar_t* const text =
            g_language == Language::Spanish
                ? L"Hay más filas que las 1.048.576 que admite una hoja de Excel. En el libro faltarán las últimas.\n\n¿Guardarlo así?"
                : L"There are more rows than the 1,048,576 that an Excel sheet allows. The last ones will be missing.\n\nSave it anyway?";
        if (MessageBoxW(window_, text, L"LightDataDiff", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES)
            return;
    }
    static const FileDialog dialog = from_system<FileDialog>(L"comdlg32.dll", "GetSaveFileNameW");
    static wchar_t path[32768];
    if (!dialog)
        return;
    start_com();
    const u32 before = numbers_;
    wcscpy_s(path, g_language == Language::Spanish ? L"diferencias.xlsx" : L"differences.xlsx");
    OPENFILENAMEW save = { sizeof(save) };
    save.hwndOwner = window_;
    save.lpstrFilter = L"Excel (.xlsx)\0*.xlsx\0";
    save.lpstrFile = path;
    save.nMaxFile = 32768;
    save.lpstrDefExt = L"xlsx";
    save.Flags = OFN_OVERWRITEPROMPT | OFN_HIDEREADONLY | OFN_NOCHANGEDIR | OFN_DONTADDTORECENT | OFN_EXPLORER | OFN_PATHMUSTEXIST;
    if (!dialog(&save) || before != numbers_ || screen_ != Screen::Ready)
        return;
    export_to(path);
}

void Window::export_to(const wchar_t* path)
{
    const size_t size = wcslen(path);
    if (size < 5 || _wcsicmp(path + size - 5, L".xlsx"))
        return say(tr("El nombre tiene que terminar en .xlsx.", "The name has to end with .xlsx."));
    if (same_file(path, document_->old_path.data()) || same_file(path, document_->new_path.data()))
        return say(tr("Ese es uno de los archivos que se comparan. Elige otro nombre.", "That is one of the files to compare. Choose another name."));
    export_ = new (std::nothrow) Task<Export>;
    if (!export_ || !export_->path.init(size + 1) || !export_->path.append(path, size + 1) || !export_path_.init(size + 1) ||
        !export_path_.append(path, size + 1)) {
        delete export_;
        export_ = nullptr;
        return no_memory();
    }
    export_->document = document_;
    export_->notes = &notes_;
    if (!export_->start(window_, kExported, ++numbers_)) {
        delete export_;
        export_ = nullptr;
        return no_memory();
    }
    place();
}

void Window::exported()
{
    Text text;
    Array<char> name;
    if (name.init(1 << 17) && to_utf8(name_of(export_path_.data()), &name))
        name.resize(name.size() < 200 ? name.size() : 200);
    const std::string_view file(name.data(), name.size());
    const Status status = export_->status;
    if (status == Status::Ok) {
        text << tr("Guardado: ", "Saved: ") << file;
        if (export_->result.cut_cells)
            text << tr(". Con textos cortados a 32.767 caracteres, el máximo de Excel: ", ". Texts cut to 32,767 characters, the limit of Excel: ")
                 << u64(export_->result.cut_cells);
        if (export_->result.left_out)
            text << tr(". Filas que no caben: ", ". Rows that do not fit: ") << export_->result.left_out;
    } else if (status == Status::Cancelled) {
        text << tr("No se guardó el archivo: se canceló.", "The file was not saved: it was cancelled.");
    } else {
        text << tr("No se pudo guardar ", "Could not save ") << file;
        if (status == Status::NoMemory)
            text << ". " << no_memory_text();
        else if (status == Status::FileTooBig)
            text << tr(": tendría más de 4 GB.", ": it would have more than 4 GB.");
        else if (export_->error == ERROR_SHARING_VIOLATION || export_->error == ERROR_ACCESS_DENIED)
            text << tr(": está abierto en otro programa, o no tienes permiso en esa carpeta.",
                       ": it is open in another program, or you have no permission in that folder.");
        else if (export_->error == ERROR_DISK_FULL)
            text << tr(": el disco está lleno.", ": the disk is full.");
        else
            text << " (error " << u64(export_->error) << ").";
    }
    delete export_;
    export_ = nullptr;
    say(text);
    can_open_ = status == Status::Ok;
    place();
}

void Window::set_filter(Filter filter)
{
    stop_search(); // it reads the rows of the filter
    notes_open_ = false;
    if (!table_.set_filter(filter))
        no_memory();
    place();
    access_changed(this);
    if (search_open_)
        start_search();
}

void Window::set_all_columns(bool all)
{
    stop_search();
    if (!table_.set_all_columns(all))
        no_memory();
    redraw();
    access_changed(this);
    if (search_open_)
        start_search();
}

void Window::act(int action, int y)
{
    if (action >= kPanel && action < kPanelToggle && static_cast<u32>(action - kPanel) < panel_count_) {
        const u32 i = static_cast<u32>(action - kPanel);
        if (panel_does_[i] == kAnswer)
            answer(i);
        else
            act(panel_does_[i], y);
        return;
    }
    if (action >= kStrip && action < kStripClose)
        return act(strip_does_[action - kStrip], y);
    if (action == kCancel)
        return cancel();
    const bool about_result = (action >= kFilter && action <= kAllColumns) || (action >= kFindBack && action <= kNotes) ||
                              (action >= kIgnoreZeros && action <= kShowSkipped);
    if (work_ || (about_result && screen_ != Screen::Ready))
        return;
    if (action >= kFilter && action < kMainColumns) {
        set_filter(static_cast<Filter>(action - kFilter));
        return;
    }
    // From here on, the ones that change the document wait for the file that is being written.
    switch (action) {
    case kIgnoreZeros:
    case kIgnoreSpaces:
        if (!busy()) {
            (action == kIgnoreZeros ? choice_.key.ignore_zeros : choice_.key.ignore_spaces) = true;
            begin(false);
        }
        break;
    case kRetry:
        if (!busy() && !choice_.files[0].empty() && !choice_.files[1].empty()) {
            if (!std::string_view(problem_).empty())
                arguments_.decimals.clear(), arguments_.dates.clear();
            begin(true);
        }
        break;
    case kRestart:
        if (!busy())
            restart();
        break;
    case kSwap:
        if (!busy()) {
            std::swap(choice_.files[0], choice_.files[1]);
            std::swap(choice_.headers[0], choice_.headers[1]);
            std::swap(choice_.sheets[0], choice_.sheets[1]);
            std::swap(names_[0], names_[1]);
            compare_if_both();
        }
        break;
    case kOldFile: file_menu(0, kOldFile); break;
    case kNewFile: file_menu(1, kNewFile); break;
    case kOpenOld: choose_file(0); break;
    case kOpenNew: choose_file(1); break;
    case kOldHeader: header_menu(0, kPanel); break;
    case kNewHeader: header_menu(1, kPanel + 1); break;
    case kKey: key_menu(kKey, false); break;
    case kAddToKey: key_menu(kStrip, true); break;
    case kShowSkipped: set_filter(Filter::Skipped); break;
    case kStopExport:
        if (export_)
            InterlockedExchange(&export_->stopped, 1);
        break;
    case kOpenExport:
        start_com();
        ShellExecuteW(window_, L"open", export_path_.data(), nullptr, nullptr, SW_SHOWNORMAL);
        break;
    case kMainColumns:
    case kAllColumns: set_all_columns(action == kAllColumns); break;
    case kSearch: open_search(); break;
    case kExport: export_file(); break;
    case kOptions: options_menu(kOptions); break;
    case kFindBack: find(-1); break;
    case kFindNext: find(1); break;
    case kFindAll:
        stop_search(); // it reads the columns
        if (!table_.set_all_columns(true))
            no_memory();
        set_filter(Filter::All);
        break;
    case kFindClose: close_search(); break;
    case kNotes:
        notes_open_ = !notes_open_;
        place();
        break;
    case kStripClose: {
        Strip s;
        if (strip(&s))
            dismissed_ |= s.kind;
        place();
        break;
    }
    case kPanelToggle: for_all_ = !for_all_; redraw(); break;
    case kMap: {
        if (screen_ != Screen::Ready || document_->rows.empty())
            break;
        if (notes_open_ || !table_.count())
            set_filter(table_.count() ? table_.filter() : Filter::All);
        const int height = map_.bottom - map_.top;
        const int at = y < map_.top ? 0 : y >= map_.bottom ? height - 1 : y - map_.top;
        table_.go_near_change(static_cast<u32>(u64(at) * document_->rows.size() / static_cast<u64>(height)));
        break;
    }
    }
}

void Window::press(int action)
{
    const RECT* r = &client_;
    for (u32 i = 0; i < area_count_; i++) {
        if (areas_[i].action == action)
            r = &areas_[i].r;
    }
    act(action, r->top);
}

int Window::action_at(int x, int y) const
{
    for (u32 i = area_count_; i--;) {
        if (is_button(areas_[i].action) && PtInRect(&areas_[i].r, { x, y }))
            return areas_[i].action;
    }
    return kNothing;
}

// ---- Search ----

void Window::open_search()
{
    if (screen_ != Screen::Ready)
        return;
    const bool was_open = search_open_;
    search_open_ = true;
    notes_open_ = false;
    place();
    SetFocus(edit_);
    SendMessageW(edit_, EM_SETSEL, 0, -1);
    if (!was_open)
        start_search();
}

void Window::close_search()
{
    stop_search();
    search_open_ = false;
    focus_ = kNothing;
    SetFocus(table_shown() ? table_.window() : window_);
    place();
}

void Window::stop_search()
{
    delete search_; // it waits for its thread
    search_ = nullptr;
    searching_ = false;
}

void Window::start_search()
{
    stop_search();
    wchar_t wide[256];
    char text[256 * 3];
    const int n = GetWindowTextW(edit_, wide, 256);
    const int size = n ? WideCharToMultiByte(CP_UTF8, 0, wide, n, text, sizeof(text), nullptr, nullptr) : 0;
    Needle needle;
    if (screen_ == Screen::Ready && table_.document() && needle.set({ text, static_cast<size_t>(size) })) {
        search_ = new (std::nothrow) Task<Search>;
        if (!search_)
            return no_memory();
        search_->document = document_;
        search_->rows = table_.rows_of_filter();
        search_->columns = &table_.columns();
        search_->needle = needle;
        searching_ = search_->start(window_, kSearched, ++numbers_);
        if (!searching_) {
            stop_search();
            return no_memory();
        }
    }
    redraw();
}

void Window::searched()
{
    searching_ = false;
    if (!search_->ok) {
        stop_search();
        return no_memory();
    }
    find(0);
    Text text;
    label(kFindText, &text);
    announce(text);
}

// To the next cell with the text, or to the one before. Zero: the current one counts too.
void Window::find(int way)
{
    if (!search_ || searching_ || search_->found.empty()) {
        if (way)
            MessageBeep(MB_OK);
        return redraw();
    }
    if (notes_open_) {
        notes_open_ = false;
        place();
    }
    const Array<u32>& found = search_->found;
    const u32 row = table_.row(), column = table_.current_column(), columns = table_.column_count();
    u32 from = 0, to = static_cast<u32>(found.size());
    while (from < to) { // the first row that is not before this one
        const u32 middle = from + (to - from) / 2;
        if (found[middle] < row)
            from = middle + 1;
        else
            to = middle;
    }
    const bool here = from < found.size() && found[from] == row;
    if (here) {
        const u32 start = column + static_cast<u32>(way);
        u32 at = start < columns ? table_.find_in_row(search_->needle, row, start, way < 0 ? -1 : 1) : kNone;
        if (at == kNone && !way)
            at = table_.find_in_row(search_->needle, row, 0, 1);
        if (at != kNone) {
            table_.select(row, at);
            return redraw();
        }
    }
    u32 next = way < 0 ? from - 1 : from + here;
    if (next >= found.size()) { // from the other end
        next = way < 0 ? static_cast<u32>(found.size()) - 1 : 0;
        if (way)
            MessageBeep(MB_OK);
    }
    const u32 at = table_.find_in_row(search_->needle, found[next], way < 0 ? columns - 1 : 0, way < 0 ? -1 : 1);
    table_.select(found[next], at == kNone ? 0 : at);
    redraw();
}

// ---- Keyboard ----

void Window::set_focus_to(int action)
{
    focus_ = action;
    show_focus_ = true;
    if (GetFocus() != window_)
        SetFocus(window_);
    redraw();
    access_focus(this, false);
}

void Window::tab(bool back)
{
    constexpr int kTableStop = -1, kEditStop = -2;
    UpdateWindow(window_);
    int stops[sizeof(areas_) / sizeof(areas_[0]) + 2], count = 0, now = -1;
    const HWND focus = GetFocus();
    const int current = focus == table_.window() ? kTableStop : focus == edit_ ? kEditStop : focus_;
    const auto stop = [&](int action) {
        if (action == current)
            now = count;
        stops[count++] = action;
    };
    bool table = table_shown();
    for (u32 i = 0; i < area_count_; i++) {
        if (areas_[i].action == kFindBack)
            stop(kEditStop);
        if (table && (areas_[i].action == kNotes || areas_[i].action == kFootText)) { // the foot goes after it
            stop(kTableStop);
            table = false;
        }
        if (is_button(areas_[i].action) && areas_[i].action != kMap)
            stop(areas_[i].action);
    }
    if (!count)
        return;
    now = now < 0 ? (back ? count - 1 : 0) : (now + (back ? count - 1 : 1)) % count;
    if (stops[now] == kTableStop || stops[now] == kEditStop) {
        focus_ = kNothing;
        show_focus_ = true;
        SetFocus(stops[now] == kEditStop ? edit_ : table_.window());
        redraw();
    } else {
        set_focus_to(stops[now]);
    }
}

bool Window::handle_key(const MSG& m)
{
    if (m.message != WM_KEYDOWN || (m.hwnd != window_ && !IsChild(window_, m.hwnd)))
        return false;
    const bool shift = GetKeyState(VK_SHIFT) < 0, control = GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_MENU) >= 0;
    const bool in_edit = m.hwnd == edit_, ready = screen_ == Screen::Ready;
    switch (m.wParam) {
    case VK_TAB:
        if (control)
            return false;
        tab(shift);
        return true;
    case VK_ESCAPE: {
        Strip s;
        if (work_)
            cancel();
        else if (notes_open_)
            act(kNotes, 0);
        else if (search_open_)
            close_search();
        else if (ready && strip(&s))
            act(export_ ? kStopExport : kStripClose, 0);
        return true;
    }
    case VK_F5:
        act(kRetry, 0);
        return true;
    case VK_F8:
        if (table_shown() && !table_.next_change(shift ? -1 : 1))
            MessageBeep(MB_OK);
        return true;
    case VK_F3:
        if (ready && !search_open_)
            open_search();
        else if (ready)
            find(shift ? -1 : 1);
        return true;
    case 'F':
        if (control && ready)
            open_search();
        return control;
    case 'E':
        if (control)
            export_file();
        return control;
    case 'O':
        if (control && !busy())
            choose_file(choice_.files[0].empty() || !choice_.files[1].empty() ? 0 : 1);
        return control;
    case 'A':
        if (control && in_edit)
            SendMessageW(edit_, EM_SETSEL, 0, -1);
        else if (control && table_shown())
            table_.select_all();
        return control;
    case 'C':
        if (!control || in_edit)
            return false;
        copy(table_.first_selected() == table_.last_selected() ? TableView::Copy::Cell : TableView::Copy::Rows);
        return true;
    case VK_RETURN:
        if (in_edit) {
            find(shift ? -1 : 1);
            return true;
        }
        break;
    case VK_DOWN:
    case VK_UP:
        if (in_edit) {
            find(m.wParam == VK_UP ? -1 : 1);
            return true;
        }
        break;
    }
    if (m.hwnd != window_)
        return false;
    if (m.wParam == VK_RETURN || m.wParam == VK_SPACE) {
        show_focus_ = true;
        UpdateWindow(window_);
        bool there = false; // the button can be gone
        for (u32 i = 0; i < area_count_; i++)
            there |= areas_[i].action == focus_;
        if (!there)
            focus_ = kNothing;
        if (focus_ != kNothing)
            act(focus_, 0);
        else if (table_shown())
            SetFocus(table_.window());
        else if (screen_ != Screen::Ready && screen_ != Screen::Working)
            tab(false);
        return true;
    }
    if (m.wParam == VK_LEFT || m.wParam == VK_RIGHT || m.wParam == VK_UP || m.wParam == VK_DOWN) {
        tab(m.wParam == VK_LEFT || m.wParam == VK_UP);
        return true;
    }
    return false;
}

// ---- Window ----

void Window::update_title()
{
    Array<wchar_t> text;
    const wchar_t* const names[] = { choice_.files[0].empty() ? L"" : name_of(choice_.files[0].data()),
                                     choice_.files[1].empty() ? L"" : name_of(choice_.files[1].data()) };
    const auto add = [&](const wchar_t* s) { return text.append(s, wcslen(s)); };
    if (*names[0] && *names[1] && screen_ != Screen::Start && text.init(1 << 17) && add(names[0]) && add(L" → ") && add(names[1]) &&
        add(L" - LightDataDiff") && text.push(0))
        SetWindowTextW(window_, text.data());
    else
        SetWindowTextW(window_, L"LightDataDiff");
}

void Window::set_texts()
{
    SetWindowTextW(edit_label_, g_language == Language::Spanish ? L"Buscar" : L"Search");
    if (screen_ == Screen::Ready) {
        if (!notes_.make(*document_))
            no_memory();
        table_.restyle(true); // some widths depend on the texts
        said_ = Text();
        dismissed_ |= kSaid;
    } else if (screen_ == Screen::Problem) {
        show_problem();
    } else if (screen_ == Screen::Question) {
        ask();
    }
    place();
}

void Window::redraw()
{
    chrome_dirty_ = true;
    InvalidateRect(window_, nullptr, FALSE);
}

void Window::restyle(bool other_size)
{
    theme_ = load_theme(settings_.theme);
    style_window(window_, theme_);
    if (edit_brush_)
        DeleteObject(edit_brush_);
    edit_brush_ = CreateSolidBrush(theme_.surface);
    if (other_size || !edit_font_) {
        if (edit_font_)
            DeleteObject(edit_font_);
        edit_font_ = CreateFontW(-px(14), 0, 0, 0, 400, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_NATURAL_QUALITY, 0, L"Segoe UI");
        SendMessageW(edit_, WM_SETFONT, reinterpret_cast<WPARAM>(edit_font_), TRUE);
    }
    InvalidateRect(edit_, nullptr, TRUE);
    table_.restyle(other_size);
    place();
}

void Window::place()
{
    GetClientRect(window_, &client_);
    marks_height_ = 0;
    if (waiting_) // it is still showing what it had
        return;
    int top = screen_ == Screen::Start ? 0 : px(64);
    const int width = client_.right, foot = px(36), map = px(50);
    if (screen_ == Screen::Ready) {
        Strip s;
        top += px(76);
        if (search_open_) {
            const int height = px(20);
            MoveWindow(edit_, px(88), top + (px(44) - height) / 2, px(228), height, TRUE);
            top += px(44);
        }
        if (strip(&s))
            top += px(44);
    }
    const bool find_shown = screen_ == Screen::Ready && search_open_;
    if (!find_shown && GetFocus() == edit_)
        SetFocus(window_);
    ShowWindow(edit_, find_shown ? SW_SHOWNA : SW_HIDE);
    panel_top_ = top;
    const bool shown = table_shown();
    const int table_width = width - map > 0 ? width - map : 0, height = client_.bottom - top - foot > 0 ? client_.bottom - top - foot : 0;
    if (shown)
        MoveWindow(table_.window(), 0, top, table_width, height, TRUE);
    else if (GetFocus() == table_.window())
        SetFocus(window_);
    ShowWindow(table_.window(), shown ? SW_SHOWNA : SW_HIDE);
    if (shown && focus_ == kNothing && GetFocus() == window_)
        SetFocus(table_.window());
    map_ = { width - map, top + table_.header_height(), width, client_.bottom - foot };
    if (map_.bottom - map_.top > static_cast<int>(sizeof(marks_[0])))
        map_.bottom = map_.top + static_cast<int>(sizeof(marks_[0]));
    redraw();
}

void Window::save_settings()
{
    WINDOWPLACEMENT now = { sizeof(now) };
    if (GetWindowPlacement(window_, &now)) {
        settings_.window = now.rcNormalPosition;
        settings_.maximized = now.showCmd == SW_SHOWMAXIMIZED || (now.flags & WPF_RESTORETOMAXIMIZED) != 0;
    }
#ifndef LDD_MEASURE
    settings_.save();
#endif
}

LRESULT CALLBACK Window::procedure(HWND window, UINT message, WPARAM wide, LPARAM low)
{
    if (message == WM_NCCREATE) {
        const auto created = reinterpret_cast<const CREATESTRUCTW*>(low);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(created->lpCreateParams));
        static_cast<Window*>(created->lpCreateParams)->window_ = window;
    }
    Window* const self = reinterpret_cast<Window*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    return self ? self->handle_message(message, wide, low) : DefWindowProcW(window, message, wide, low);
}

LRESULT Window::handle_message(UINT message, WPARAM wide, LPARAM low)
{
    switch (message) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT paint_struct;
        const HDC dc = BeginPaint(window_, &paint_struct);
        paint(dc);
        EndPaint(window_, &paint_struct);
#ifdef LDD_MEASURE
        extra_painted();
#endif
        return 0;
    }
    case WM_SIZE:
        if (wide != SIZE_MINIMIZED)
            place();
        return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO& info = *reinterpret_cast<MINMAXINFO*>(low);
        info.ptMinTrackSize = { px(820), px(420) };
#ifdef LDD_MEASURE
        if (extra.dpi)
            info.ptMaxTrackSize = { 8000, 8000 }; // also larger than the screen, to measure
#endif
        return 0;
    }
    case WM_DPICHANGED: {
        const RECT& r = *reinterpret_cast<const RECT*>(low);
        const TableView::Place place = table_.where();
#ifdef LDD_MEASURE
        if (!extra.dpi)
#endif
            fonts_.set_dpi(HIWORD(wide));
        restyle(true);
        SetWindowPos(window_, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
        table_.put(place);
        return 0;
    }
    case WM_SETTINGCHANGE:
    case WM_SYSCOLORCHANGE:
    case WM_THEMECHANGED:
        restyle(false);
        return 0;
    case WM_ACTIVATE:
        if (LOWORD(wide) == WA_INACTIVE) {
            last_focus_ = GetFocus();
            return 0;
        }
        SetFocus(last_focus_ && IsChild(window_, last_focus_) && IsWindowVisible(last_focus_) ? last_focus_ : window_);
        return 0;
    case WM_SETFOCUS:
        if (focus_ == kNothing && table_shown())
            SetFocus(table_.window());
        else
            redraw();
        return 0;
    case WM_KILLFOCUS:
        redraw();
        return 0;
    case WM_COMMAND:
        if (reinterpret_cast<HWND>(low) == edit_ && HIWORD(wide) == EN_CHANGE && search_open_)
            start_search();
        if (reinterpret_cast<HWND>(low) == edit_ && (HIWORD(wide) == EN_SETFOCUS || HIWORD(wide) == EN_KILLFOCUS))
            redraw();
        return 0;
    case WM_CTLCOLOREDIT:
        SetTextColor(reinterpret_cast<HDC>(wide), theme_.ink);
        SetBkColor(reinterpret_cast<HDC>(wide), theme_.surface);
        return reinterpret_cast<LRESULT>(edit_brush_);
    case WM_DROPFILES:
        dropped(reinterpret_cast<HDROP>(wide));
        return 0;
    case WM_CONTEXTMENU:
        if (reinterpret_cast<HWND>(wide) == table_.window())
            cell_menu(GET_X_LPARAM(low), GET_Y_LPARAM(low));
        return 0;
    case WM_TIMER:
        KillTimer(window_, kSlowTimer);
        if (waiting_ && work_) {
            waiting_ = false;
            place();
            SetFocus(window_);
            announce(tr("Comparando", "Comparing"));
        }
        return 0;
    case kCompared:
        finished(reinterpret_cast<Work*>(low));
        return 0;
    case kProgress:
        if (work_ && work_->number == wide && work_->reading.percent() != percent_) {
            percent_ = work_->reading.percent();
            if (!waiting_)
                redraw();
        }
        return 0;
    case kSearched:
        if (search_ && search_->number == wide)
            searched();
        return 0;
    case kExported:
        if (export_ && export_->number == wide)
            exported();
        return 0;
    case kTableMoved:
        InvalidateRect(window_, &map_, FALSE);
        return 0;
    case kTableChosen:
        access_focus(this, true);
        if (search_ && !searching_)
            redraw(); // it tells which one it is
        return 0;
    case WM_GETOBJECT:
        return access_window(this, wide, low);
    case kTableObject:
        return access_table(this, wide, low);
    case kPress:
        press(static_cast<int>(wide));
        return 0;
    case WM_MOUSEMOVE: {
        const int action = GetCapture() == window_ ? hot_ : action_at(GET_X_LPARAM(low), GET_Y_LPARAM(low));
        if (action == kMap && (wide & MK_LBUTTON) && GetCapture() == window_)
            act(kMap, GET_Y_LPARAM(low));
        if (action != hot_) {
            hot_ = action;
            redraw();
            TRACKMOUSEEVENT track = { sizeof(track), TME_LEAVE, window_, 0 };
            TrackMouseEvent(&track);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        hot_ = kNothing;
        redraw();
        return 0;
    case WM_LBUTTONDOWN: {
        const int action = action_at(GET_X_LPARAM(low), GET_Y_LPARAM(low));
        focus_ = kNothing;
        show_focus_ = false;
        if (action == kMap) {
            hot_ = kMap;
            SetCapture(window_);
        }
        // The second click of two was for what the panel had before.
        if (action < kPanel || action >= kPanelToggle || GetTickCount64() - panel_since_ >= GetDoubleClickTime())
            act(action, GET_Y_LPARAM(low));
        return 0;
    }
    case WM_LBUTTONUP:
        if (GetCapture() == window_)
            ReleaseCapture();
        return 0;
    case WM_CLOSE:
        if (export_ && MessageBoxW(window_,
                                   g_language == Language::Spanish ? L"El libro todavía se está guardando.\n\n¿Cerrar sin guardarlo?"
                                                                   : L"The workbook is still being saved.\n\nClose without saving it?",
                                   L"LightDataDiff", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES)
            return 0;
        break;
    case WM_ENDSESSION: // Windows closes the program after this
        if (!wide)
            return 0;
        [[fallthrough]];
    case WM_DESTROY:
        save_settings();
        if (work_)
            work_->reading.stop(); // the program ends without waiting for it
        stop_search();
        delete export_; // it deletes what it has written
        export_ = nullptr;
        access_closed(this);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window_, message, wide, low);
}

int Window::loop()
{
    double last = now_ms();
    for (;;) {
        MSG m;
        if (!table_.moving()) {
            if (GetMessageW(&m, nullptr, 0, 0) <= 0)
                return 0;
            last = now_ms();
        } else if (!PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            const double t = now_ms();
            table_.step(t - last < 50 ? t - last : 50);
            last = t;
            UpdateWindow(table_.window());
            UpdateWindow(window_);
            wait_frame();
            continue;
        }
        if (m.message == WM_QUIT)
            return 0;
        if (handle_key(m))
            continue;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
}

static void fit_in_screen(RECT* r)
{
    MONITORINFO screen = { sizeof(screen) };
    GetMonitorInfoW(MonitorFromRect(r, MONITOR_DEFAULTTONEAREST), &screen);
    const RECT& all = screen.rcWork;
    const auto fit = [](LONG* from, LONG* to, LONG least, LONG most) {
        const LONG size = *to - *from < most - least ? *to - *from : most - least;
        *from = *from < least ? least : *from > most - size ? most - size : *from;
        *to = *from + size;
    };
    fit(&r->left, &r->right, all.left, all.right);
    fit(&r->top, &r->bottom, all.top, all.bottom);
}

int Window::run(HINSTANCE instance, int count, wchar_t** values)
{
    settings_.load();
    settings_.apply_language();
#ifdef LDD_MEASURE
    count = take_extra(count, values, &extra);
    settings_ = Settings();
    if (extra.theme >= 0)
        settings_.theme = extra.theme ? ThemeChoice::Dark : ThemeChoice::Light;
    settings_.language = extra.language;
    settings_.apply_language();
#endif
    Message problem;
    if (!parse_arguments(count, values, &arguments_, &problem)) {
        if (std::string_view(problem).empty())
            problem << no_memory_text();
        else
            problem << "\n\n" << usage_text();
        show_box(nullptr, problem);
        return 2;
    }

    theme_ = load_theme(settings_.theme);
    WNDCLASSEXW type = { sizeof(type) };
    type.lpfnWndProc = procedure;
    type.hInstance = instance;
    type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    type.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
    type.lpszClassName = L"LightDataDiff";
    if (!RegisterClassExW(&type) ||
        !CreateWindowExW(WS_EX_ACCEPTFILES, type.lpszClassName, L"LightDataDiff", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT,
                         CW_USEDEFAULT, 0, 0, nullptr, nullptr, instance, this))
        return 2;
    const u32 dpi = GetDpiForWindow(window_);
    fonts_.set_dpi(dpi);
#ifdef LDD_MEASURE
    if (extra.dpi)
        fonts_.set_dpi(extra.dpi);
#endif
    // The screen readers take the name of the box from the label that goes before it.
    edit_label_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, window_, nullptr, instance, nullptr);
    edit_ = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL | WS_TABSTOP, 0, 0, 0, 0, window_, nullptr, instance, nullptr);
    if (!edit_ || !table_.create(window_, instance, &fonts_, &theme_))
        return 2;
    SendMessageW(edit_, EM_SETLIMITTEXT, 200, 0);
    set_texts();
    restyle(true);

    const RECT& kept = settings_.window;
    if (kept.right - kept.left > 200 && kept.bottom - kept.top > 200) {
        RECT r = kept;
        // That screen may not be there anymore. The middle of the title bar has to be seen.
        if (!MonitorFromPoint({ kept.left + (kept.right - kept.left) / 2, kept.top + px(16) }, MONITOR_DEFAULTTONULL))
            fit_in_screen(&r);
        WINDOWPLACEMENT where = { sizeof(where) };
        where.showCmd = SW_HIDE;
        where.rcNormalPosition = r;
        SetWindowPlacement(window_, &where);
        SetWindowPlacement(window_, &where); // a screen with another scale changes the size the first time
    } else {
        RECT r = { 0, 0, px(1280), px(800) }, now;
#ifdef LDD_MEASURE
        if (extra.width) // in pixels
            r = { 0, 0, extra.width, extra.height };
#endif
        AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);
        GetWindowRect(window_, &now);
        OffsetRect(&r, now.left - r.left, now.top - r.top);
#ifdef LDD_MEASURE
        if (!extra.width)
#endif
            fit_in_screen(&r);
        SetWindowPos(window_, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
    }

    for (int i = 0; i < 2; i++) {
        if (arguments_.files[i])
            set_file(i, arguments_.files[i]);
    }
    bool ok = choice_.keys.init(1 << 20);
    for (int i = 0; i < 2; i++) {
        choice_.headers[i] = arguments_.header[i];
        if (arguments_.sheet[i])
            ok = ok && choice_.sheets[i].init(1 << 20) && to_utf8(arguments_.sheet[i], &choice_.sheets[i]);
    }
    for (const wchar_t* key : arguments_.keys)
        ok = ok && to_utf8(key, &choice_.keys) && end_name(&choice_.keys);
    choice_.key = arguments_.key;
    if (!ok)
        no_memory();
    if (arguments_.file_count == 2)
        begin(true);
    int show = settings_.maximized ? SW_SHOWMAXIMIZED : SW_SHOW;
#ifdef LDD_MEASURE
    show = extra.measure || extra.startup ? SW_SHOWNOACTIVATE : show;
#endif
    ShowWindow(window_, show);
    UpdateWindow(window_);
    return loop();
}

} // namespace ldd
