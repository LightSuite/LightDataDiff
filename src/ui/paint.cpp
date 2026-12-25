#include <cmath>

#include "window.h"

namespace ldd {

// ---- What each thing says ----

bool Window::is_chosen(int action) const
{
    if (action == kPanelToggle)
        return for_all_;
    if (action == kMainColumns || action == kAllColumns)
        return table_.all_columns() == (action == kAllColumns);
    return action >= kFilter && action < kMainColumns && !notes_open_ && static_cast<int>(table_.filter()) == action - kFilter;
}

static u64 filter_count(const Document& d, Filter filter)
{
    switch (filter) {
    case Filter::Changes: return d.changes.size();
    case Filter::Changed: return d.comparison.changed;
    case Filter::Added: return d.comparison.added;
    case Filter::Removed: return d.comparison.removed;
    case Filter::All: return d.rows.size();
    default: return d.skipped();
    }
}

static std::string_view filter_name(Filter filter, u64 count)
{
    const bool one = count == 1;
    switch (filter) {
    case Filter::Changes: return one ? tr("cambio", "change") : tr("cambios", "changes");
    case Filter::Changed: return one ? tr("cambiada", "changed") : tr("cambiadas", "changed");
    case Filter::Added: return one ? tr("agregada", "added") : tr("agregadas", "added");
    case Filter::Removed: return one ? tr("eliminada", "removed") : tr("eliminadas", "removed");
    case Filter::All: return one ? tr("fila en total", "row in total") : tr("filas en total", "rows in total");
    default: return tr("sin comparar", "not compared");
    }
}

static void put_file_detail(const Document& d, int which, Text* out)
{
    const Side& side = which ? d.new_side : d.old_side;
    if (side.table.is_sheet)
        *out << tr("hoja ", "sheet ") << std::string_view(side.table.sheet.data(), side.table.sheet.size()).substr(0, 60) << ", ";
    out->count(which ? d.comparison.new_rows : d.comparison.old_rows, tr("fila", "row"), tr("filas", "rows"));
    if (side.table.header == kNone)
        *out << tr(", sin encabezado", ", without header");
    else if (side.table.header)
        *out << tr(", encabezado en la fila ", ", header in row ") << u64(side.table.header) + 1;
}

static void put_keys(const Document& d, Text* out)
{
    for (u32 i = 0; i < d.key_columns; i++)
        *out << (i ? " + " : "") << d.name(d.shown[i]);
}

static void put_warnings(const Notes& notes, Text* out)
{
    if (notes.warnings() > 1)
        *out << u64(notes.warnings()) << tr(" advertencias: ", " warnings: ");
    for (u32 i = 0; i < notes.warnings(); i++)
        *out << (i ? "; " : "") << notes[i];
}

void Window::label(int action, Text* out) const
{
    Text& t = *out;
    const bool ready = screen_ == Screen::Ready;
    if (action >= kNoteText && action < kNoteText + static_cast<int>(notes_.size())) {
        t << notes_[static_cast<u32>(action - kNoteText)];
    } else if (action >= kFilter && action < kMainColumns) {
        const Filter filter = static_cast<Filter>(action - kFilter);
        const u64 count = ready ? filter_count(*document_, filter) : 0;
        t << count << " " << filter_name(filter, count);
    } else if (action >= kStrip && action < kStripClose) {
        Strip s;
        if (strip(&s) && static_cast<u32>(action - kStrip) < s.count)
            t << s.buttons[action - kStrip].name;
    } else if (action >= kPanel && action < kPanelToggle) {
        t << panel_names_[action - kPanel];
    } else if (action == kTitleText || action == kDetailText) {
        Message title, detail;
        panel_texts(&title, &detail);
        t << std::string_view(action == kTitleText ? title : detail);
    } else {
        switch (action) {
        case kOldFile:
        case kNewFile: {
            const int which = action == kNewFile;
            t << (which ? tr("Archivo nuevo", "New file") : tr("Archivo anterior", "Old file"));
            if (!names_[which].empty())
                t << ": " << file_name(which);
            else
                t << tr(": elegir", ": choose");
            if (ready) {
                t << ", ";
                put_file_detail(*document_, which, out);
            }
            break;
        }
        case kSwap: t << tr("Intercambiar los archivos", "Swap the files"); break;
        case kKey:
            t << tr("Clave: ", "Key: ");
            if (ready)
                put_keys(*document_, out);
            break;
        case kMainColumns:
            t << tr("con cambios ", "with changes ") << (ready ? u64(document_->main_columns) : 0);
            break;
        case kAllColumns: t << tr("todas ", "all ") << (ready ? u64(document_->shown.size()) : 0); break;
        case kSearch: t << tr("Buscar", "Search"); break;
        case kExport: t << tr("Exportar", "Export"); break;
        case kOptions: t << tr("Opciones", "Options"); break;
        case kFindBack: t << tr("Anterior", "Previous"); break;
        case kFindNext: t << tr("Siguiente", "Next"); break;
        case kFindAll: t << tr("Buscar en todo el archivo", "Search in the whole file"); break;
        case kFindClose: t << tr("Cerrar la búsqueda", "Close the search"); break;
        case kStripClose: t << tr("Cerrar el aviso", "Close the notice"); break;
        case kStripText: {
            Strip s;
            if (strip(&s))
                t << s.text;
            break;
        }
        case kPanelToggle:
            t.count(others_, tr("columna más tiene la misma duda: usar esta respuesta también en ella",
                                "more column has the same question: use this answer for it too"),
                    tr("columnas más tienen la misma duda: usar esta respuesta en todas", "more columns have the same question: use this answer for all"));
            break;
        case kMap: t << tr("Mapa de los cambios en todo el archivo", "Map of the changes in the whole file"); break;
        case kNotes:
            if (notes_open_)
                t << tr("Volver a la tabla", "Back to the table");
            else if (notes_.warnings())
                put_warnings(notes_, out);
            else
                t.count(notes_.size(), tr("aviso", "notice"), tr("avisos", "notices"));
            break;
        case kFindText: {
            if (searching_) {
                t << tr("Buscando…", "Searching…");
                break;
            }
            if (!search_)
                break;
            const Array<u32>& found = search_->found;
            u32 at = 0;
            for (u32 size = static_cast<u32>(found.size()); size;) { // how many are before the current row
                const u32 half = size / 2;
                if (found[at + half] < table_.row()) {
                    at += half + 1;
                    size -= half + 1;
                } else {
                    size = half;
                }
            }
            if (found.empty())
                t << (can_search_more() ? tr("No está en esta vista", "It is not in this view")
                                        : tr("No está en los archivos", "It is not in the files"));
            else if (at < found.size() && found[at] == table_.row())
                (t << u64(at) + 1 << tr(" de ", " of ")).count(found.size(), tr("fila", "row"), tr("filas", "rows"));
            else
                t.count(found.size(), tr("fila", "row"), tr("filas", "rows"));
            break;
        }
        case kFootText: {
            if (!ready)
                break;
            const Comparison& c = document_->comparison;
            t.count(u64(c.equal) + c.changed, tr("clave en ambos archivos, comparada en ", "key in both files, compared in "),
                    tr("claves en ambos archivos, comparadas en ", "keys in both files, compared in "));
            const u64 hundredths = static_cast<u64>(took_ / 10 + 0.5);
            const char sign[] = { '0', decimal_sign(), 0 };
            if (hundredths)
                t << hundredths / 100 << std::string_view(sign + 1, 1) << (hundredths % 100 < 10 ? "0" : "") << hundredths % 100 << " s";
            else
                t << tr("menos de 0,01 s", "less than 0.01 s");
            break;
        }
        }
    }
}

bool Window::can_search_more() const
{
    return table_.filter() != Filter::All || (!table_.all_columns() && document_->main_columns != document_->shown.size());
}

// The names of the columns that are only in one of the files.
static void put_columns(const Array<u32>& list, const Table& table, std::string_view label, Message* out)
{
    if (list.empty())
        return;
    *out << label;
    for (u32 i = 0; i < list.size() && i < 12; i++)
        *out << (i ? ", " : "") << table.name(list[i]).substr(0, 60);
    *out << (list.size() > 12 ? "…\n" : "\n");
}

void Window::panel_texts(Message* title, Message* detail) const
{
    if (screen_ == Screen::Problem || screen_ == Screen::Question) {
        *title << std::string_view(title_);
        *detail << std::string_view(detail_);
        return;
    }
    if (screen_ != Screen::Ready) {
        if (percent_ && percent_ < 100)
            *title << tr("Leyendo los archivos: ", "Reading the files: ") << u64(percent_) << " %";
        else
            *title << tr("Comparando…", "Comparing…");
        *detail << tr("Los archivos se abren solo para leer.", "The files are only read, never changed.");
        return;
    }
    const Document& d = *document_;
    const Filter filter = table_.filter();
    if (filter == Filter::All) {
        *title << tr("Los archivos no tienen filas", "The files have no rows");
        return;
    }
    if (filter != Filter::Changes) {
        *title << tr("No hay filas ", "There are no rows ")
               << (filter == Filter::Changed   ? tr("cambiadas", "changed")
                   : filter == Filter::Added   ? tr("agregadas", "added")
                   : filter == Filter::Removed ? tr("eliminadas", "removed")
                                               : tr("sin comparar", "that could not be compared"));
        return;
    }
    const Outcome found = outcome(d.old_side.table, d.new_side.table, d.columns, d.comparison);
    if (found == Outcome::Equal) {
        *title << tr("Sin cambios", "No changes");
        *detail << tr("Las filas de los dos archivos tienen los mismos datos.", "The rows of both files have the same data.");
        return;
    }
    if (found != Outcome::Different)
        *title << tr("No se encontraron cambios, pero no se comparó todo", "No changes were found, but not everything was compared");
    else if (notes_.warnings())
        *title << tr("Cambiaron las columnas, y no se comparó todo", "The columns changed, and not everything was compared");
    else
        *title << tr("Las filas son iguales; las columnas no", "The rows are equal; the columns are not");
    for (u32 i = 0; i < notes_.warnings(); i++)
        *detail << notes_[i] << "\n";
    put_columns(d.columns.added, d.new_side.table, tr("+ Agregadas: ", "+ Added: "), detail);
    put_columns(d.columns.removed, d.old_side.table, tr("− Eliminadas: ", "− Removed: "), detail);
}

// What has to be known before trusting the result. One at a time, the most important first.
bool Window::strip(Strip* out) const
{
    Strip& s = *out;
    if (screen_ != Screen::Ready)
        return false;
    const auto add = [&](std::string_view name, int does) { s.buttons[s.count++] = { name, does }; };
    const auto shown = [&](u32 kind) {
        s.kind = kind;
        return !(dismissed_ & kind);
    };
    const Document& d = *document_;
    const Comparison& c = d.comparison;
    if (export_) {
        s.text << tr("Guardando el libro…", "Saving the workbook…");
        add(tr("Cancelar", "Cancel"), kStopExport);
        return true;
    }
    if (said_.size && shown(kSaid)) {
        s.text << said_;
        if (can_open_)
            add(tr("Abrir", "Open"), kOpenExport);
        return true;
    }
    if (c.few_matches && shown(kFewMatches)) {
        const u32 now = c.equal + c.changed;
        s.text << tr("Casi ninguna clave está en ambos archivos: ", "Almost no key is in both files: ") << u64(now) << tr(" de ", " of ")
               << u64(c.new_rows) << ".";
        if (c.match_without_zeros > now) {
            s.text << tr(" Sin los ceros iniciales coincidirían ", " Without leading zeros they would be ") << u64(c.match_without_zeros) << ".";
            add(tr("Ignorar los ceros", "Ignore zeros"), kIgnoreZeros);
        }
        if (c.match_without_spaces > now) {
            s.text << tr(" Sin los espacios de los extremos, ", " Without spaces at the ends, ") << u64(c.match_without_spaces) << ".";
            add(tr("Ignorar los espacios", "Ignore spaces"), kIgnoreSpaces);
        }
        add(tr("Elegir otra clave", "Choose another key"), kKey);
        return true;
    }
    if (d.key_not_found && shown(kOtherKey)) {
        s.text << tr("La clave pedida no está en los dos archivos. Se usa ", "That key is not in both files. Now it is ");
        put_keys(d, &s.text);
        s.text << ".";
        add(tr("Elegir la clave", "Choose the key"), kKey);
        return true;
    }
    if (d.skipped() && shown(kSkippedRows)) {
        s.text.count(d.skipped(), tr("fila sin comparar", "row not compared"), tr("filas sin comparar", "rows not compared"))
            << tr(": su clave se repite o está vacía.", ": the key is repeated or empty.");
        if (d.no_good_key)
            s.text << tr(" Ninguna columna sola sirve mejor.", " No single column does better.");
        if (table_.filter() != Filter::Skipped)
            add(tr("Verlas", "Show them"), kShowSkipped);
        if (d.key_columns < d.columns.pairs.size())
            add(tr("Sumar una columna a la clave", "Add a column to the key"), kAddToKey);
        return true;
    }
    if (d.same_file && shown(kSameFile)) {
        s.text << tr("Los dos lados son el mismo archivo.", "Both sides are the same file.");
        return true;
    }
    return false;
}

// ---- Drawing ----

void Window::paint(HDC to)
{
    if (client_.right <= 0 || client_.bottom <= 0)
        return;
    const bool other_size = drawn_.cx != client_.right || drawn_.cy != client_.bottom;
    if (!canvas_.resize(client_.right, client_.bottom)) {
        drawn_ = {};
        return;
    }
    drawn_ = { client_.right, client_.bottom };
    if (other_size || (chrome_dirty_ && !waiting_)) {
        chrome_dirty_ = false;
        area_count_ = 0;
        canvas_.clip(0, client_.bottom);
        canvas_.fill(client_, theme_.chrome);
        if (screen_ == Screen::Start) {
            paint_start();
        } else if (screen_ != Screen::Ready) {
            paint_files();
            if (!waiting_)
                paint_panel(px(64), client_.bottom);
        } else {
            const int foot = client_.bottom - px(36);
            paint_files();
            paint_answer();
            if (search_open_)
                paint_find();
            paint_strip();
            if (notes_open_)
                paint_notes(panel_top_, foot);
            else if (!table_.count())
                paint_panel(panel_top_, foot);
            paint_foot();
        }
        for (u32 i = 0; i < area_count_ && show_focus_ && GetFocus() == window_; i++) {
            if (areas_[i].action == focus_)
                canvas_.frame(areas_[i].r, px(2), theme_.accent);
        }
    }
    if (screen_ == Screen::Ready)
        paint_map();
    BitBlt(to, 0, 0, client_.right, client_.bottom, canvas_.dc(), 0, 0, SRCCOPY);
}

void Window::add_area(const RECT& r, int action)
{
    if (area_count_ < sizeof(areas_) / sizeof(areas_[0]))
        areas_[area_count_++] = { r, action };
}

bool Window::button(const RECT& r, int action)
{
    if (work_ && (action < kPanel || action > kPanelToggle)) // it does nothing until the comparison ends
        return false;
    add_area(r, action);
    if (hot_ != action)
        return false;
    canvas_.fill(r, theme_.field);
    if (theme_.high_contrast)
        canvas_.frame(r, px(1), theme_.accent);
    return true;
}

int Window::button_width(std::string_view name, std::string_view key) const
{
    return text_width(Font::Body, name) + px(24) + (key.empty() ? 0 : text_width(Font::Small, key) + px(8));
}

// With its name, and the keys that do the same. Returns its width.
int Window::text_button(int x, int middle, int action, std::string_view name, std::string_view key, bool framed)
{
    const RECT r = { x, middle - px(16), x + button_width(name, key), middle + px(16) };
    if (!button(r, action) && framed)
        canvas_.fill(r, theme_.surface);
    if (framed)
        canvas_.frame(r, px(1), theme_.strong_line);
    const int used = canvas_.text(Font::Body, x + px(12), middle + text_drop(Font::Body), name, theme_.ink);
    canvas_.text(Font::Small, x + px(20) + used, middle + text_drop(Font::Small), key, theme_.muted);
    return r.right - r.left;
}

void Window::close_button(int right, int middle, int action)
{
    const RECT r = { right - px(32), middle - px(16), right, middle + px(16) };
    const bool over = button(r, action);
    canvas_.text(Font::Body, r.left + (px(32) - text_width(Font::Body, "×")) / 2, middle + text_drop(Font::Body), "×",
                 over ? theme_.ink : theme_.muted);
}

// What is under a field: something to choose from.
void Window::arrow_down(int x, int y)
{
    for (int i = 0; i < px(4); i++)
        canvas_.fill(x + i, y + i, 2 * (px(4) - i), 1, theme_.muted);
}

// The part of `s` that goes in the next line, which is taken out of it.
static std::string_view next_line(Font font, int width, std::string_view* s)
{
    size_t end = s->find('\n');
    end = end == std::string_view::npos ? s->size() : end;
    size_t fits = end;
    if (text_width(font, s->substr(0, end), width + 1) > width) {
        fits = 0;
        for (size_t at = 0; at < end;) {
            size_t next = s->find(' ', at + 1);
            next = next == std::string_view::npos || next > end ? end : next;
            if (fits && text_width(font, s->substr(0, next), width + 1) > width)
                break;
            fits = at = next; // the first word goes even if it has to be cut
            if (text_width(font, s->substr(0, next), width + 1) > width)
                break;
        }
    }
    const std::string_view line = s->substr(0, fits);
    *s = s->substr(fits < s->size() ? fits + 1 : fits);
    return line;
}

int Window::paragraph(Font font, int x, int y, int width, std::string_view s, COLORREF color, bool draw)
{
    const int height = px(font == Font::Title ? 32 : 22);
    int used = 0;
    for (int i = 0; !s.empty() && i < 12; i++) {
        const std::string_view line = next_line(font, width, &s);
        used += height;
        if (draw)
            canvas_.text(font, x + (width - text_width(font, line, width)) / 2, y + used - height / 2 + text_drop(font), line, color, width);
    }
    return used;
}

void Window::paint_start()
{
    // Two sheets, one in front of the other: where each file goes.
    const int width = client_.right, sheet = px(320), height = px(196), gap = px(56);
    const int left = (width - 2 * sheet - gap) / 2, top = (client_.bottom - height) / 2 - px(24);
    const std::string_view title = tr("Suelta aquí los dos archivos", "Drop the two files here");
    canvas_.text(Font::Title, (width - text_width(Font::Title, title)) / 2, top - px(36), title, theme_.ink);
    for (int i = 0; i < 2; i++) {
        const int x = left + i * (sheet + gap), action = i ? kNewFile : kOldFile;
        const RECT r = { x, top, x + sheet, top + height };
        add_area(r, action);
        canvas_.fill(r, theme_.surface);
        canvas_.frame(r, px(1), hot_ == action ? theme_.accent : theme_.strong_line);
        canvas_.text(Font::Strong, x + px(20), top + px(34), i ? tr("Archivo nuevo", "New file") : tr("Archivo anterior", "Old file"), theme_.ink);
        const bool chosen = !names_[i].empty();
        canvas_.text(Font::Body, x + px(20), top + px(58), chosen ? file_name(i) : tr("Elegir un CSV o Excel…", "Choose a CSV or Excel…"),
                     chosen ? theme_.ink : theme_.accent, sheet - px(40));
        // Some rows of a table, and in the new one what changed.
        for (int row = 0; row < 4; row++) {
            const int y = top + px(86) + row * px(24);
            for (int column = 0; column < 3; column++) {
                const RECT cell = { x + px(20) + column * px(96), y, x + px(20) + column * px(96) + px(84), y + px(12) };
                const bool changed = i && row == 1 && column == 2, added = i && row == 3, removed = !i && row == 2;
                canvas_.fill(cell, changed ? theme_.changed_tint : added ? theme_.added_tint : removed ? theme_.removed_tint : theme_.chrome);
                if (theme_.high_contrast)
                    canvas_.frame(cell, px(1), theme_.ink);
            }
        }
    }
    const int arrow = left + sheet + (gap - text_width(Font::Title, "→")) / 2;
    canvas_.text(Font::Title, arrow, top + height / 2 + px(8), "→", theme_.muted);
    const std::string_view notes[] = {
        tr("Si sueltas dos a la vez, el más antiguo queda como anterior.", "If you drop two at once, the older one is taken as the old file."),
        tr("Se abren solo para leer. Nada sale de este equipo.", "They are only read. Nothing leaves this computer."),
    };
    for (int i = 0; i < 2; i++)
        canvas_.text(Font::Body, (width - text_width(Font::Body, notes[i])) / 2, top + height + px(40) + i * px(24), notes[i], theme_.muted);
    Text options;
    label(kOptions, &options);
    text_button(width - px(8) - button_width(options, {}), px(26), kOptions, options, {}, false);
}

void Window::paint_files()
{
    const bool ready = screen_ == Screen::Ready;
    const int height = px(64), arrow = px(44);
    Text options;
    label(kOptions, &options);
    const int key = ready ? px(230) : button_width(options, {});
    canvas_.clip(0, height);
    int field = (client_.right - px(16) - arrow - key) / 2;
    field = field > px(430) ? px(430) : field;
    const auto draw = [&](int x, int width, int action, std::string_view label, std::string_view detail, std::string_view value) {
        button({ x, px(6), x + width, height - px(4) }, action);
        const int used = canvas_.text(Font::Small, x + px(12), px(24), label, theme_.muted);
        canvas_.text(Font::Small, x + px(12) + used + px(8), px(24), detail, theme_.muted, width - used - px(32));
        const int value_width = canvas_.text(Font::Strong, x + px(12), px(46), value, theme_.ink, width - px(40));
        arrow_down(x + px(12) + value_width + px(8), px(39));
    };
    int x = px(8);
    for (int i = 0; i < 2; i++) {
        Text detail;
        if (ready)
            put_file_detail(*document_, i, &detail);
        draw(x, field, i ? kNewFile : kOldFile, i ? tr("Nuevo", "New") : tr("Anterior", "Old"), detail, file_name(i));
        x += field;
        if (!i) {
            const bool over = button({ x + px(2), px(14), x + arrow - px(2), height - px(12) }, kSwap);
            const std::string_view sign = over ? "⇄" : "→";
            canvas_.text(Font::Title, x + (arrow - text_width(Font::Title, sign)) / 2, px(41), sign, over ? theme_.ink : theme_.muted);
            x += arrow;
        }
    }
    if (ready) {
        Text keys, options_used;
        put_keys(*document_, &keys);
        const KeyOptions& ignored = document_->choice.key;
        options_used << (ignored.ignore_zeros && ignored.ignore_spaces ? tr("sin ceros ni espacios", "ignoring zeros and spaces")
                         : ignored.ignore_zeros                        ? tr("sin los ceros iniciales", "ignoring leading zeros")
                         : ignored.ignore_spaces                       ? tr("sin los espacios de los extremos", "ignoring spaces at the ends")
                                                                       : tr("une las filas de ambos", "matches the rows of both"));
        draw(client_.right - key - px(8), key, kKey, tr("Clave", "Key"), options_used, keys);
    } else {
        text_button(client_.right - key - px(8), height / 2, kOptions, options, {}, false);
    }
}

void Window::paint_answer()
{
    const Document& d = *document_;
    const int top = px(64), height = px(76), middle = top + px(39);
    canvas_.clip(top, top + height);
    static constexpr struct {
        Filter filter;
        std::string_view sign;
        COLORREF Theme::*color;
    } kItems[] = {
        { Filter::Changes, "", &Theme::ink },       { Filter::Changed, "~", &Theme::changed }, { Filter::Added, "+", &Theme::added },
        { Filter::Removed, "−", &Theme::removed }, { Filter::All, "", &Theme::ink },          { Filter::Skipped, "?", &Theme::changed },
    };
    Text names[3];
    label(kSearch, &names[0]);
    label(kExport, &names[1]);
    label(kOptions, &names[2]);
    const std::string_view keys[] = { "Ctrl+F", "Ctrl+E", "" };
    const auto buttons_width = [&](bool with_keys) {
        int sum = px(8);
        for (int i = 0; i < 3; i++)
            sum += button_width(names[i], with_keys ? keys[i] : std::string_view()) + px(4);
        return sum;
    };
    // If they do not fit next to the buttons, everything is smaller.
    Font font = Font::Big;
    int margin = px(14), least = px(104);
    const auto sign_width = [&](std::string_view sign) { return sign.empty() ? 0 : text_width(Font::SmallStrong, sign) + px(5); };
    const auto filter_width = [&](const auto& item, u64 number) {
        char digits[32];
        const int wide = text_width(font, count_text(number, digits));
        const int under = sign_width(item.sign) + text_width(Font::Small, filter_name(item.filter, number));
        const int width = (wide > under ? wide : under) + 2 * margin;
        return width > least ? width : least;
    };
    int all = px(20);
    for (const auto& item : kItems) {
        const u64 number = filter_count(d, item.filter);
        if (item.filter != Filter::Skipped || number)
            all += filter_width(item, number) + px(2);
    }
    if (all > client_.right - buttons_width(false)) {
        font = Font::Strong;
        margin = px(9);
        least = 0;
    }

    int x = px(8);
    for (const auto& item : kItems) {
        const u64 number = filter_count(d, item.filter);
        if (item.filter == Filter::Skipped && !number)
            continue;
        char digits[32];
        const RECT r = { x, top + px(4), x + filter_width(item, number), top + height };
        const int action = kFilter + static_cast<int>(item.filter);
        button(r, action);
        const COLORREF own = theme_.*item.color, color = number ? own : theme_.muted;
        if (is_chosen(action)) { // joined to the table
            canvas_.fill(r, theme_.surface);
            canvas_.fill(r.left, r.top, r.right - r.left, px(3), own);
        }
        canvas_.text(font, x + margin, top + px(40), count_text(number, digits), color);
        canvas_.text(Font::SmallStrong, x + margin, top + px(61), item.sign, color);
        canvas_.text(Font::Small, x + margin + sign_width(item.sign), top + px(61), filter_name(item.filter, number), theme_.muted);
        x = r.right + px(2);
    }

    // From the left to the right, which is also their order with the keyboard. In a narrow window the keys
    // are not told, and then neither is which columns are shown.
    Text columns[2];
    label(kMainColumns, &columns[0]);
    label(kAllColumns, &columns[1]);
    const std::string_view title = tr("Columnas", "Columns");
    const bool choose = d.main_columns != d.shown.size();
    const int chips[] = { text_width(Font::Body, columns[0]) + px(20), text_width(Font::Body, columns[1]) + px(20) };
    const int title_width = text_width(Font::Small, title) + px(10);
    const int chips_width = choose ? chips[0] + chips[1] + px(20) : 0, room = client_.right - x - px(12);
    const bool with_keys = room >= buttons_width(true) + chips_width + (choose ? title_width : 0);
    const int used = buttons_width(with_keys);
    if (choose && room >= used + chips_width) {
        x = client_.right - used - chips_width;
        if (room >= used + chips_width + title_width)
            canvas_.text(Font::Small, x - title_width, middle + text_drop(Font::Small), title, theme_.muted);
        for (int i = 0; i < 2; i++) {
            const RECT r = { x, middle - px(15), x + chips[i], middle + px(15) };
            const int action = i ? kAllColumns : kMainColumns;
            button(r, action);
            if (is_chosen(action)) {
                canvas_.fill(r, theme_.surface);
                canvas_.frame(r, px(1), theme_.strong_line);
            }
            canvas_.text(Font::Body, x + px(10), middle + text_drop(Font::Body), columns[i], is_chosen(action) ? theme_.ink : theme_.muted);
            x += chips[i];
        }
    }
    x = client_.right - used;
    for (int i = 0; i < 3; i++)
        x += text_button(x, middle, kSearch + i, names[i], with_keys ? keys[i] : std::string_view(), false) + px(4);
}

void Window::paint_find()
{
    const int top = px(140), middle = top + px(22), base = middle + text_drop(Font::Body);
    canvas_.clip(top, top + px(44));
    canvas_.fill(0, top, client_.right, px(1), theme_.line);
    canvas_.text(Font::Small, px(20), middle + text_drop(Font::Small), tr("Buscar", "Search"), theme_.muted);
    const RECT box = { px(80), middle - px(15), px(324), middle + px(15) };
    canvas_.fill(box, theme_.surface);
    canvas_.frame(box, px(GetFocus() == edit_ ? 2 : 1), GetFocus() == edit_ ? theme_.accent : theme_.strong_line);
    int x = box.right + px(8);
    for (const int action : { kFindBack, kFindNext }) {
        Text name;
        label(action, &name);
        x += text_button(x, middle, action, name, action == kFindNext ? "F3" : "", false) + px(4);
    }
    const int right = client_.right - px(8);
    Text told, all;
    label(kFindText, &told);
    label(kFindAll, &all);
    const bool more = search_ && !searching_ && search_->found.empty() && can_search_more();
    const int all_width = more ? button_width(all, {}) + px(12) : 0;
    const int room = right - px(40) - all_width - x - px(12);
    if (room > 0) {
        const int width = canvas_.text(Font::Body, x + px(12), base, told, theme_.ink, room);
        add_area({ x + px(12), top, x + px(12) + width, top + px(44) }, kFindText);
        x += px(12) + width;
        if (more)
            text_button(x + px(12), middle, kFindAll, all, {}, true);
    }
    close_button(right, middle, kFindClose);
}

void Window::paint_strip()
{
    Strip s;
    if (!strip(&s))
        return;
    const int top = panel_top_ - px(44), middle = top + px(22);
    canvas_.clip(top, top + px(44));
    canvas_.fill(0, top, client_.right, px(1), theme_.line);
    int buttons = 0;
    for (u32 i = 0; i < s.count; i++)
        buttons += button_width(s.buttons[i].name, {}) + px(8);
    const int right = client_.right - px(8), room = right - px(40) - buttons - px(32);
    int x = px(20);
    const int width = canvas_.text(Font::Body, x, middle + text_drop(Font::Body), s.text, theme_.ink, room > px(40) ? room : px(40));
    add_area({ x, top, x + width, top + px(44) }, kStripText);
    x += width + px(12);
    for (u32 i = 0; i < s.count; i++) {
        strip_does_[i] = s.buttons[i].does;
        x += text_button(x, middle, kStrip + static_cast<int>(i), s.buttons[i].name, {}, true) + px(8);
    }
    if (s.kind)
        close_button(right, middle, kStripClose);
}

void Window::paint_panel(int top, int bottom)
{
    Message title, detail;
    panel_texts(&title, &detail);
    const u32 count = screen_ == Screen::Ready ? 0 : panel_count_;
    const int width = client_.right - px(80) < px(760) ? client_.right - px(80) : px(760), left = (client_.right - width) / 2;
    const int step = px(42);
    int wide = 0;
    for (u32 i = 0; i < count; i++) {
        const int own = button_width(panel_names_[i], {});
        wide = own > wide ? own : wide;
    }
    wide = wide < width ? wide : width;
    const bool toggle = screen_ == Screen::Question && others_;
    const int height = paragraph(Font::Title, left, 0, width, title, 0, false) + px(8) +
                       paragraph(Font::Body, left, 0, width, detail, 0, false) + (count ? px(20) + static_cast<int>(count) * step : 0) +
                       (toggle ? px(44) : 0);
    int y = top + (bottom - top - height) * 2 / 5;
    y = y > top + px(16) ? y : top + px(16);
    canvas_.clip(top, bottom);
    int used = paragraph(Font::Title, left, y, width, title, theme_.ink, true);
    add_area({ left, y, left + width, y + used }, kTitleText);
    y += used + px(8);
    used = paragraph(Font::Body, left, y, width, detail, theme_.muted, true);
    if (used)
        add_area({ left, y, left + width, y + used }, kDetailText);
    y += used + px(20);
    for (u32 i = 0; i < count; i++) {
        const RECT r = { (client_.right - wide) / 2, y, (client_.right + wide) / 2, y + step - px(8) };
        if (!button(r, kPanel + static_cast<int>(i)))
            canvas_.fill(r, theme_.surface);
        canvas_.frame(r, px(1), theme_.strong_line);
        const int name = text_width(Font::Body, panel_names_[i], wide - px(24));
        // One under the other they are easier to compare.
        const int x = screen_ == Screen::Question ? r.left + px(12) : (client_.right - name) / 2;
        canvas_.text(Font::Body, x, (r.top + r.bottom) / 2 + text_drop(Font::Body), panel_names_[i], theme_.ink, wide - px(24));
        y += step;
    }
    if (toggle) {
        Text text;
        label(kPanelToggle, &text);
        const int box = px(16), name = text_width(Font::Body, text, width - px(48));
        const int x = (client_.right - name - box - px(10)) / 2, middle = y + px(22);
        button({ x - px(8), middle - px(16), x + box + px(18) + name, middle + px(16) }, kPanelToggle);
        const RECT mark = { x, middle - box / 2, x + box, middle + box / 2 };
        canvas_.fill(mark, theme_.surface);
        canvas_.frame(mark, px(1), theme_.ink);
        if (for_all_)
            canvas_.fill(x + px(4), mark.top + px(4), box - px(8), box - px(8), theme_.accent);
        canvas_.text(Font::Body, x + box + px(10), middle + text_drop(Font::Body), text, theme_.ink, width - px(48));
    }
}

void Window::paint_notes(int top, int bottom)
{
    canvas_.clip(top, bottom);
    canvas_.fill(0, top, client_.right, bottom - top, theme_.surface);
    const int left = px(20), width = client_.right - px(56) - left, line = px(28);
    const std::string_view title = tr("Qué hay que saber de esta comparación", "What to know about this comparison");
    int y = top + px(40);
    canvas_.text(Font::Title, left, y, title, theme_.ink, width);
    y += px(36);
    for (u32 i = 0; i < notes_.size(); i++, y += line) {
        if (y + line > bottom && i + 1 < notes_.size()) {
            Text more;
            canvas_.text(Font::Body, left, y, more << tr("y ", "and ") << u64(notes_.size() - i) << tr(" más", " more"), theme_.muted);
            break;
        }
        const bool warning = i < notes_.warnings();
        canvas_.text(Font::Strong, left, y, warning ? "!" : "·", warning ? theme_.changed : theme_.muted);
        const int used = canvas_.text(Font::Body, left + px(16), y, notes_[i], warning ? theme_.ink : theme_.muted, width);
        add_area({ left, y - px(18), left + px(16) + used, y + px(10) }, kNoteText + static_cast<int>(i));
    }
}

void Window::paint_foot()
{
    const Document& d = *document_;
    const int top = client_.bottom - px(36), middle = top + px(18), base = middle + text_drop(Font::Small);
    canvas_.clip(top, client_.bottom);
    canvas_.fill(0, top, client_.right, px(1), theme_.strong_line);
    int right = client_.right - px(12);
    // The warnings first: they always fit.
    Text told, left;
    if (notes_.size()) {
        const bool warning = notes_.warnings() && !notes_open_;
        const Font font = warning ? Font::SmallStrong : Font::Small;
        label(kNotes, &told);
        const int sign = warning ? px(14) : 0, most = right - px(12);
        const int wanted = text_width(font, told) + px(34) + sign, width = wanted < most ? wanted : most;
        const RECT r = { right - width, top + px(5), right, top + px(31) };
        const bool over = button(r, kNotes);
        if (warning)
            canvas_.fill(r, theme_.changed_tint);
        if (warning ? over || theme_.high_contrast : !over)
            canvas_.frame(r, px(1), warning ? theme_.changed : theme_.strong_line);
        if (warning)
            canvas_.text(Font::Strong, r.left + px(14), middle + text_drop(Font::Strong), "!", theme_.changed);
        canvas_.text(font, r.left + px(14) + sign, base, told, theme_.ink, width - px(26) - sign);
        right = r.left;
    } else {
        const std::string_view none = tr("Sin advertencias", "No warnings");
        right -= text_width(Font::Small, none);
        canvas_.text(Font::Small, right, base, none, theme_.muted);
    }
    label(kFootText, &left);
    int x = px(20);
    const int width = canvas_.text(Font::Small, x, base, left, theme_.muted, right - x - px(20) > 0 ? right - x - px(20) : 0);
    add_area({ x, top, x + width, client_.bottom }, kFootText);
    x += width + px(24);
    const auto columns = [&](const Array<u32>& list, const Table& table, std::string_view one, std::string_view many, COLORREF color) {
        if (list.empty() || x > right - px(120))
            return;
        Text text;
        text << (list.size() == 1 ? one : many);
        for (u32 i = 0; i < list.size() && i < 8; i++)
            text << (i ? ", " : "") << table.name(list[i]).substr(0, 60);
        x += canvas_.text(Font::Small, x, base, text, color, right - x - px(20)) + px(24);
    };
    columns(d.columns.added, d.new_side.table, tr("+ Columna nueva: ", "+ New column: "), tr("+ Columnas nuevas: ", "+ New columns: "), theme_.added);
    columns(d.columns.removed, d.old_side.table, tr("− Columna eliminada: ", "− Removed column: "),
            tr("− Columnas eliminadas: ", "− Removed columns: "), theme_.removed);
}

// Each line of the map stands for some rows. Its bar is wider the more changes they have, so that it also
// guides when there are changes everywhere.
void Window::find_marks(int height)
{
    const Document& d = *document_;
    const int least = px(2), lane = px(9);
    const u64 rows = d.rows.size() ? d.rows.size() : 1;
    marks_height_ = height;
    memset(marks_, 0, sizeof(marks_));
    Array<u32> counts;
    const size_t lines = static_cast<size_t>(height);
    const bool counted = counts.init(lines * 3) && counts.resize(lines * 3);
    u32 most = 1;
    const auto each = [&](auto act) {
        for (const u32 at : d.changes)
            act(static_cast<size_t>(d.state(d.rows[at])) - static_cast<size_t>(RowState::Changed), static_cast<size_t>(u64(at) * lines / rows));
    };
    if (counted)
        each([&](size_t kind, size_t y) {
            const u32 n = ++counts[kind * lines + y];
            most = n > most ? n : most;
        });
    const auto mark = [&](size_t kind, size_t y, int width) {
        size_t from = y;
        if (from + static_cast<size_t>(least) > lines)
            from = lines > static_cast<size_t>(least) ? lines - static_cast<size_t>(least) : 0;
        for (size_t k = from; k < from + static_cast<size_t>(least) && k < lines; k++)
            marks_[kind][k] = marks_[kind][k] < width ? static_cast<u8>(width) : marks_[kind][k];
    };
    if (!counted) { // without memory, at least where they are
        each([&](size_t kind, size_t y) { mark(kind, y, lane); });
        return;
    }
    for (size_t kind = 0; kind < 3; kind++) {
        for (size_t y = 0; y < lines; y++) {
            const u32 n = counts[kind * lines + y];
            if (n)
                mark(kind, y, px(3) + static_cast<int>((lane - px(3)) * sqrt(static_cast<double>(n) / most) + 0.5));
        }
    }
}

void Window::paint_map()
{
    const Document& d = *document_;
    const int height = map_.bottom - map_.top, lane = px(9), gap = px(3), left = map_.left + px(9);
    if (height <= 0)
        return;
    const int header = map_.top - table_.header_height();
    canvas_.clip(header, map_.bottom);
    canvas_.fill({ map_.left, header, map_.right, map_.bottom }, notes_open_ ? theme_.surface : theme_.chrome);
    static constexpr std::string_view kSigns[] = { "~", "+", "−" };
    const COLORREF colors[] = { theme_.changed, theme_.added, theme_.removed };
    if (marks_height_ != height) // the changes can be millions: only once
        find_marks(height);
    for (int i = 0; i < 3; i++) {
        const int x = left + i * (lane + gap);
        canvas_.text(Font::SmallStrong, x + (lane - text_width(Font::SmallStrong, kSigns[i])) / 2,
                     (header + map_.top) / 2 + text_drop(Font::SmallStrong), kSigns[i], colors[i]);
        canvas_.fill(x, map_.top, lane, height, theme_.field);
        for (int y = 0; y < height;) {
            const int from = y, width = marks_[i][y];
            while (y < height && marks_[i][y] == width)
                y++;
            if (width)
                canvas_.fill(x, map_.top + from, width, y - from, colors[i]);
        }
        if (theme_.high_contrast)
            canvas_.frame({ x - 1, map_.top, x + lane + 1, map_.bottom }, 1, theme_.ink);
    }
    // What the table shows now.
    if (table_shown()) {
        const u64 rows = d.rows.size() ? d.rows.size() : 1;
        u32 first, last;
        table_.visible(&first, &last);
        int y = static_cast<int>(u64(first) * static_cast<u64>(height) / rows);
        int end = static_cast<int>(u64(last) * static_cast<u64>(height) / rows) + 1;
        if (end - y < px(8)) {
            y = y > px(4) ? y - px(4) : 0;
            end = y + px(8);
        }
        if (end > height) {
            y -= end - height;
            end = height;
        }
        canvas_.frame({ left - px(4), map_.top + y, left + 3 * lane + 2 * gap + px(4), map_.top + end }, px(1), theme_.ink);
    }
    if (!area_count_ || areas_[area_count_ - 1].action != kMap)
        add_area(map_, kMap);
}

} // namespace ldd
