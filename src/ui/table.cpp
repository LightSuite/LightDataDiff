#include "table.h"

#include <windowsx.h>

namespace ldd {

static constexpr int kGap = 8, kPadding = 10, kLeastWidth = 56; // dips
static constexpr std::string_view kEllipsis = "…";

static std::string_view empty_text() { return tr("vacío", "empty"); }
static std::string_view spaces_text() { return tr("solo espacios", "only spaces"); }
static std::string_view invisible_text() { return tr("signos invisibles", "invisible characters"); }

static int smaller(int a, int b) { return a < b ? a : b; }
static int larger(int a, int b) { return a > b ? a : b; }

// "+8,3 %"
static std::string_view percent_text(double percent, char (&out)[32])
{
    const bool less = percent < 0;
    if (less)
        percent = -percent;
    if (percent >= 1000)
        return less ? "< −999 %" : "> 999 %";
    const u32 tenths = static_cast<u32>(percent * 10 + 0.5);
    if (!tenths)
        return less ? "−0 %" : "+0 %";
    char* at = out + sizeof(out);
    *--at = '%';
    *--at = ' ';
    if (tenths % 10) {
        *--at = static_cast<char>('0' + tenths % 10);
        *--at = decimal_sign();
    }
    for (u32 n = tenths / 10, first = 1; n || first; n /= 10, first = 0)
        *--at = static_cast<char>('0' + n % 10);
    if (less)
        memcpy(at -= 3, "\xE2\x88\x92", 3);
    else
        *--at = '+';
    return { at, static_cast<size_t>(out + sizeof(out) - at) };
}

enum class Blank : u8 { No, Space, Invisible };

// What kind of character starts at `i`, and its bytes if it has nothing to see.
static Blank blank_at(std::string_view s, size_t i, size_t* size)
{
    const auto at = [&](size_t k) { return i + k < s.size() ? static_cast<u8>(s[i + k]) : 0u; };
    const u32 c = at(0), two = c << 8 | at(1), three = two << 8 | at(2);
    *size = 1;
    if (i < s.size() && (c < 0x20 || c == 0x7F || c == ' '))
        return c == ' ' || c == '\t' ? Blank::Space : Blank::Invisible;
    *size = 2;
    if (two == 0xC2A0)
        return Blank::Space;
    if ((two >= 0xC280 && two < 0xC2A0) || two == 0xC2AD || two == 0xCD8F || two == 0xD89C)
        return Blank::Invisible;
    *size = 3;
    if ((three >= 0xE28080 && three <= 0xE2808A) || three == 0xE280AF || three == 0xE2819F || three == 0xE38080 ||
        three == 0xE19A80)
        return Blank::Space;
    if (three == 0xE1859F || three == 0xE185A0 || three == 0xE385A4 || three == 0xEFBEA0) // Korean letters that are empty
        return Blank::Invisible;
    if ((three >= 0xE2808B && three <= 0xE2808F) || (three >= 0xE280A8 && three <= 0xE280AE) ||
        (three >= 0xE281A0 && three <= 0xE281AF) || (three >= 0xEFB880 && three <= 0xEFB88F) || three == 0xEFBBBF)
        return Blank::Invisible;
    *size = 4;
    if (three == 0xF3A084 || three == 0xF3A085 || three == 0xF3A086 || (three == 0xF3A087 && at(3) < 0xB0)) // variants
        return Blank::Invisible;
    return Blank::No;
}

// Bytes that two texts have in common at their start, up to a whole character.
static size_t shared_start(std::string_view a, std::string_view b)
{
    const size_t most = a.size() < b.size() ? a.size() : b.size();
    size_t i = 0;
    while (most - i >= 256 && !memcmp(a.data() + i, b.data() + i, 256))
        i += 256;
    while (i < most && a[i] == b[i])
        i++;
    while (i && ((i < a.size() && (a[i] & 0xC0) == 0x80) || (i < b.size() && (b[i] & 0xC0) == 0x80)))
        i--;
    return i;
}

// Whether two texts are the same without their spaces, and without the signs that are not seen if `all`.
static bool same_without_blanks(std::string_view a, std::string_view b, bool all)
{
    const auto skip = [&](std::string_view s, size_t i) {
        for (;;) {
            size_t size;
            const Blank blank = blank_at(s, i, &size);
            if (blank == Blank::No || (blank == Blank::Invisible && !all))
                return i;
            i += size;
        }
    };
    size_t i = shared_start(a, b), k = skip(b, i);
    i = skip(a, i);
    while (i < a.size() && k < b.size() && a[i] == b[k]) {
        i = skip(a, i + 1);
        k = skip(b, k + 1);
    }
    return i == a.size() && k == b.size();
}

// What a changed cell says for a value without anything to see.
static std::string_view told(std::string_view s)
{
    if (s.empty())
        return empty_text();
    return same_without_blanks(s, {}, false) ? spaces_text() : same_without_blanks(s, {}, true) ? invisible_text() : s;
}

// An "é" can be a single character, or an "e" and an accent. Word by word.
static bool same_with_accents(std::string_view a, std::string_view b)
{
    constexpr int kMost = 400;
    if (a.size() > 10000 || b.size() > 10000)
        return false;
    const auto next_word = [](std::string_view* s) {
        const size_t space = s->find(' ');
        const std::string_view word = s->substr(0, space);
        s->remove_prefix(space == std::string_view::npos ? s->size() : space + 1);
        return word;
    };
    while (!a.empty() && !b.empty()) {
        const std::string_view words[] = { next_word(&a), next_word(&b) };
        if (words[0] == words[1])
            continue;
        wchar_t wide[kMost], folded[2][kMost * 2];
        int sizes[2];
        for (int i = 0; i < 2; i++) {
            if (words[i].empty() || words[i].size() > kMost)
                return false;
            const int n = MultiByteToWideChar(CP_UTF8, 0, words[i].data(), static_cast<int>(words[i].size()), wide, kMost);
            sizes[i] = FoldStringW(MAP_PRECOMPOSED, wide, n, folded[i], kMost * 2);
        }
        if (!sizes[0] || sizes[0] != sizes[1] || memcmp(folded[0], folded[1], static_cast<size_t>(sizes[0]) * sizeof(wchar_t)))
            return false;
    }
    return a.empty() && b.empty();
}

// The letters of Greek and Cyrillic, and the signs, that are drawn like another one: here before it.
static u32 looks_like(u32 c)
{
    static constexpr wchar_t kPairs[] =
        L"\x0391" L"A\x0410" L"A\x0392" L"B\x0412" L"B\x0421" L"C\x0395" L"E\x0415" L"E\x0397" L"H\x041D" L"H\x0399" L"I\x0406" L"I"
        L"\x0408" L"J\x039A" L"K\x041A" L"K\x039C" L"M\x041C" L"M\x039D" L"N\x039F" L"O\x041E" L"O\x03A1" L"P\x0420" L"P\x0405" L"S"
        L"\x03A4" L"T\x0422" L"T\x03A7" L"X\x0425" L"X\x03A5" L"Y\x04AE" L"Y\x0396" L"Z\x0430" L"a\x0441" L"c\x0501" L"d\x0435" L"e"
        L"\x04BB" L"h\x0456" L"i\x0458" L"j\x03BF" L"o\x043E" L"o\x0440" L"p\x0455" L"s\x0445" L"x\x0443" L"y\x03BC\x00B5"
        L"\x2010-\x2011-\x2212\x2013\x2215/\x2044/\x037E;";
    for (size_t i = 0; i + 1 < sizeof(kPairs) / sizeof(kPairs[0]) - 1; i += 2) {
        if (c == static_cast<u32>(kPairs[i]))
            return static_cast<u32>(kPairs[i + 1]);
    }
    return c;
}

static bool same_drawing(std::string_view a, std::string_view b)
{
    const size_t same = shared_start(a, b);
    const char *p = a.data() + same, *q = b.data() + same;
    const char *const end_a = a.data() + a.size(), *const end_b = b.data() + b.size();
    while (p < end_a && q < end_b) {
        if (looks_like(next_char(p, end_a)) != looks_like(next_char(q, end_b)))
            return false;
    }
    return p == end_a && q == end_b;
}

// "…" and the text from a few characters before `at`.
static std::string_view end_text(std::string_view s, size_t at, char (&out)[512])
{
    for (int n = 0; n < 5 && at; n++) {
        do
            at--;
        while (at && (s[at] & 0xC0) == 0x80);
    }
    if (!at)
        return s;
    memcpy(out, kEllipsis.data(), kEllipsis.size());
    size_t size = s.size() - at;
    if (size > sizeof(out) - kEllipsis.size()) {
        size = sizeof(out) - kEllipsis.size();
        while (size && (s[at + size] & 0xC0) == 0x80)
            size--;
    }
    memcpy(out + kEllipsis.size(), s.data() + at, size);
    return { out, kEllipsis.size() + size };
}

// Empty if the difference can be seen.
static std::string_view why_alike(const Value& a, const Value& b, const Pair& pair)
{
    constexpr size_t kMost = 100000; // more than what a cell of Excel can have
    if (a.text.empty() || b.text.empty() || a.text.size() > kMost || b.text.size() > kMost)
        return {};
    double percent;
    const Percent found = percent_change(a, b, pair.old_format, pair.new_format, &percent);
    if (a.text == b.text) // 1.234, in a file that writes 0.5 and in another one that writes 0,5, or both
        return found == Percent::Depends ? tr("signo decimal dudoso", "unclear decimal sign")
                                         : tr("otro signo decimal", "other decimal sign");
    if (found == Percent::Depends || (found == Percent::Known && percent != 0))
        return {};
    if (same_without_blanks(a.text, b.text, false))
        return spaces_text();
    if (same_without_blanks(a.text, b.text, true))
        return invisible_text();
    if (same_with_accents(a.text, b.text))
        return tr("otro código de acento", "other accent code");
    return same_drawing(a.text, b.text) ? tr("letras parecidas", "look-alike letters") : std::string_view();
}

// ---- Window ----

bool TableView::create(HWND parent, HINSTANCE instance, const Fonts* fonts, const Theme* theme)
{
    fonts_ = fonts;
    theme_ = theme;
    WNDCLASSEXW type = { sizeof(type) };
    type.style = CS_DBLCLKS;
    type.lpfnWndProc = procedure;
    type.hInstance = instance;
    type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    type.lpszClassName = L"LightDataDiffTable";
    return RegisterClassExW(&type) &&
           CreateWindowExW(0, type.lpszClassName, L"", WS_CHILD | WS_VSCROLL | WS_HSCROLL | WS_TABSTOP, 0, 0, 0, 0,
                           parent, nullptr, instance, this);
}

LRESULT CALLBACK TableView::procedure(HWND window, UINT message, WPARAM wide, LPARAM low)
{
    if (message == WM_NCCREATE) {
        const auto created = reinterpret_cast<const CREATESTRUCTW*>(low);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(created->lpCreateParams));
        static_cast<TableView*>(created->lpCreateParams)->window_ = window;
    }
    TableView* const self = reinterpret_cast<TableView*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    return self ? self->handle(message, wide, low) : DefWindowProcW(window, message, wide, low);
}

LRESULT TableView::handle(UINT message, WPARAM wide, LPARAM low)
{
    const int x = GET_X_LPARAM(low), y = GET_Y_LPARAM(low);
    switch (message) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT paint_struct;
        const HDC dc = BeginPaint(window_, &paint_struct);
        paint(dc);
        EndPaint(window_, &paint_struct);
        return 0;
    }
    case WM_NCPAINT: {
        const LRESULT result = DefWindowProcW(window_, message, wide, low);
        // The corner between the scroll bars does not follow the dark theme.
        RECT outer, inner;
        GetWindowRect(window_, &outer);
        GetClientRect(window_, &inner);
        const RECT corner = { inner.right, inner.bottom, outer.right - outer.left, outer.bottom - outer.top };
        const HDC dc = GetWindowDC(window_);
        SetBkColor(dc, theme_->dark ? RGB(0x17, 0x17, 0x17) : GetSysColor(COLOR_3DFACE));
        ExtTextOutW(dc, 0, 0, ETO_OPAQUE, &corner, nullptr, 0, nullptr);
        ReleaseDC(window_, dc);
        return result;
    }
    case WM_SIZE:
        set_scroll_bars();
        set_top(top_, false);
        set_left(left_);
        InvalidateRect(window_, nullptr, FALSE);
        return 0;
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        touch(row_);
        return 0;
    case WM_VSCROLL: {
        SCROLLINFO info = { sizeof(info), SIF_ALL, 0, 0, 0, 0, 0 };
        GetScrollInfo(window_, SB_VERT, &info);
        const double page = body_height() - row_height();
        switch (LOWORD(wide)) {
        case SB_LINEUP: set_top(target_ - row_height(), true); break;
        case SB_LINEDOWN: set_top(target_ + row_height(), true); break;
        case SB_PAGEUP: set_top(target_ - page, true); break;
        case SB_PAGEDOWN: set_top(target_ + page, true); break;
        case SB_THUMBTRACK: set_top(double(info.nTrackPos) * row_height(), false); break;
        }
        return 0;
    }
    case WM_HSCROLL: {
        SCROLLINFO info = { sizeof(info), SIF_ALL, 0, 0, 0, 0, 0 };
        GetScrollInfo(window_, SB_HORZ, &info);
        switch (LOWORD(wide)) {
        case SB_LINEUP: set_left(left_ - fonts_->px(48)); break;
        case SB_LINEDOWN: set_left(left_ + fonts_->px(48)); break;
        case SB_PAGEUP: set_left(left_ - static_cast<int>(info.nPage)); break;
        case SB_PAGEDOWN: set_left(left_ + static_cast<int>(info.nPage)); break;
        case SB_THUMBTRACK: set_left(info.nTrackPos); break;
        }
        return 0;
    }
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL: {
        const int turn = GET_WHEEL_DELTA_WPARAM(wide);
        UINT lines = 3;
        SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
        if (message == WM_MOUSEHWHEEL)
            set_left(left_ + turn);
        else if (GET_KEYSTATE_WPARAM(wide) & MK_SHIFT)
            set_left(left_ - turn);
        else
            set_top(target_ - double(turn) / WHEEL_DELTA *
                                  (lines == WHEEL_PAGESCROLL ? body_height() : double(lines) * row_height()),
                    true);
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(low) == HTCLIENT) {
            POINT p;
            GetCursorPos(&p);
            ScreenToClient(window_, &p);
            const bool sizing = sized_ != kNone || edge_at(p.x, p.y) != kNone;
            SetCursor(LoadCursorW(nullptr, sizing ? IDC_SIZEWE : IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_LBUTTONDBLCLK:
    case WM_LBUTTONDOWN: {
        SetFocus(window_);
        if (!document_)
            return 0;
        const u32 column = edge_at(x, y);
        if (column != kNone && message == WM_LBUTTONDBLCLK) {
            measure(column);
            place_columns();
            moved();
        } else if (column != kNone) {
            sized_ = column;
            sized_from_ = x - shapes_[column].width;
            SetCapture(window_);
        } else if (row_at(y) != kNone) {
            move_to(row_at(y), column_at_point(x), false, (wide & MK_SHIFT) != 0);
        }
        return 0;
    }
    case WM_RBUTTONDOWN: {
        SetFocus(window_);
        const u32 row = document_ ? row_at(y) : kNone;
        if (row != kNone && (row < first_selected() || row > last_selected() || first_selected() == last_selected()))
            move_to(row, column_at_point(x));
        break;
    }
    case WM_CONTEXTMENU:
        return SendMessageW(GetParent(window_), message, wide, low);
    case WM_GETOBJECT:
        return SendMessageW(GetParent(window_), kTableObject, wide, low);
    case WM_MOUSEMOVE:
        if (sized_ != kNone) {
            shapes_[sized_].width = larger(fonts_->px(kLeastWidth), x - sized_from_);
            place_columns();
            moved();
        }
        return 0;
    case WM_LBUTTONUP:
        if (GetCapture() == window_)
            ReleaseCapture();
        return 0;
    case WM_CAPTURECHANGED:
        sized_ = kNone;
        return 0;
    case WM_KEYDOWN: {
        const bool control = GetKeyState(VK_CONTROL) < 0;
        const u32 rows = count(), page = static_cast<u32>(larger(1, body_height() / row_height() - 1));
        if (!rows)
            break;
        const bool extend = GetKeyState(VK_SHIFT) < 0;
        const auto go = [&](u32 row, u32 at) { move_to(row, at, false, extend); };
        switch (wide) {
        case VK_UP: go(row_ ? row_ - 1 : 0, column_); return 0;
        case VK_DOWN: go(row_ + 1, column_); return 0;
        case VK_PRIOR: go(row_ > page ? row_ - page : 0, column_); return 0;
        case VK_NEXT: go(row_ + page, column_); return 0;
        case VK_LEFT: go(row_, column_ ? column_ - 1 : 0); return 0;
        case VK_RIGHT: go(row_, column_ + 1); return 0;
        case VK_HOME: go(control ? 0 : row_, control ? column_ : 0); return 0;
        case VK_END: go(control ? rows - 1 : row_, control ? column_ : kNone - 1); return 0;
        }
        break;
    }
    }
    return DefWindowProcW(window_, message, wide, low);
}

u32 TableView::edge_at(int x, int y) const
{
    const int reach = fonts_->px(4);
    for (u32 i = 0; document_ && y < header_height() && i < shapes_.size(); i++) {
        const bool key = i < document_->key_columns;
        const int right = shapes_[i].left + shapes_[i].width + (key ? gutter_ + number_width_ : fixed_ - left_);
        if (x > right - reach && x < right + reach && (key || right > fixed_))
            return i;
    }
    return kNone;
}

// ---- Position ----

int TableView::body_height() const
{
    RECT r;
    GetClientRect(window_, &r);
    return larger(0, r.bottom - header_height());
}

double TableView::most_top() const
{
    const double most = double(count()) * row_height() - body_height();
    return most > 0 ? most : 0;
}

int TableView::most_left() const
{
    RECT r;
    GetClientRect(window_, &r);
    return larger(0, moving_width_ + fixed_ - r.right);
}

void TableView::set_scroll_bars()
{
    RECT r;
    GetClientRect(window_, &r);
    SCROLLINFO info = { sizeof(info), SIF_RANGE | SIF_PAGE | SIF_POS, 0, 0, 0, 0, 0 };
    info.nMax = larger(0, static_cast<int>(count()) - 1);
    info.nPage = static_cast<UINT>(body_height() / row_height());
    info.nPos = static_cast<int>(top_ / row_height());
    SetScrollInfo(window_, SB_VERT, &info, TRUE);
    info.nMax = larger(0, moving_width_ - 1);
    info.nPage = static_cast<UINT>(larger(0, r.right - fixed_));
    info.nPos = left_;
    SetScrollInfo(window_, SB_HORZ, &info, TRUE);
}

void TableView::moved()
{
    set_scroll_bars();
    InvalidateRect(window_, nullptr, FALSE);
    SendMessageW(GetParent(window_), kTableMoved, 0, 0);
}

void TableView::set_top(double top, bool smooth)
{
    const double most = most_top();
    target_ = top < 0 ? 0 : top > most ? most : top;
    BOOL animate = TRUE;
    if (smooth)
        SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animate, 0);
    moving_ = smooth && animate && target_ != top_;
    if (moving_ || target_ == top_)
        return;
    top_ = target_;
    moved();
}

void TableView::set_left(int left)
{
    left = larger(0, smaller(left, most_left()));
    if (left == left_)
        return;
    left_ = left;
    moved();
}

void TableView::step(double ms)
{
    const double way = target_ - top_;
    if (way < 1 && way > -1) {
        top_ = target_;
        moving_ = false;
    } else {
        top_ += way * ms / (ms + 40); // fast at first
    }
    moved();
}

void TableView::scroll_by(double dy, int dx)
{
    if (dy != 0)
        set_top(top_ + dy, false);
    if (dx)
        set_left(left_ + dx);
}

void TableView::scroll_to_row(u32 row)
{
    set_top(double(row) * row_height(), false);
}

void TableView::visible(u32* first, u32* last) const
{
    const u32 n = count();
    *first = *last = 0;
    if (!n)
        return;
    const u32 a = static_cast<u32>(top_ / row_height());
    const u32 b = a + static_cast<u32>(body_height() / row_height());
    *first = position(a < n ? a : n - 1);
    *last = position(b < n ? b : n - 1);
}

void TableView::touch(u32 row)
{
    if (touched_[0] == kNone || touched_[0] == row)
        touched_[0] = row;
    else if (touched_[1] == kNone || touched_[1] == row)
        touched_[1] = row;
    else
        dirty_ = true;
    InvalidateRect(window_, nullptr, FALSE);
}

void TableView::move_to(u32 row, u32 column, bool in_the_middle, bool extend)
{
    const u32 rows = count(), columns = static_cast<u32>(shapes_.size());
    if (!rows || !columns)
        return;
    dirty_ |= extend || anchor_ != row_; // many rows can change
    touch(row_);
    row_ = row < rows ? row : rows - 1;
    column_ = column < columns ? column : columns - 1;
    if (!extend)
        anchor_ = row_;
    touch(row_);
    make_visible(row_, column_, in_the_middle);
    SendMessageW(GetParent(window_), kTableChosen, 0, 0);
}

void TableView::select_all()
{
    if (!count())
        return;
    anchor_ = 0;
    row_ = count() - 1;
    dirty_ = true;
    InvalidateRect(window_, nullptr, FALSE);
    SendMessageW(GetParent(window_), kTableChosen, 0, 0);
}

u32 TableView::row_at(int y) const
{
    const double row = (top_ + y - header_height()) / row_height();
    return document_ && y >= header_height() && row < count() ? static_cast<u32>(row) : kNone;
}

u32 TableView::column_at_point(int x) const
{
    if (x >= fixed_ && shapes_.size() > document_->key_columns)
        return column_at(x - fixed_ + left_);
    u32 at = 0;
    for (u32 i = 0; i < document_->key_columns; i++) {
        if (x >= gutter_ + number_width_ + shapes_[i].left)
            at = i;
    }
    return at;
}

u32 TableView::rows_in_view() const
{
    const u32 first = first_row(), rows = count(), n = static_cast<u32>(body_height() / row_height()) + 1;
    return first >= rows ? 0 : n < rows - first ? n : rows - first;
}

RECT TableView::header_area(u32 i) const
{
    const Shape& shape = shapes_[i];
    const int x = shape.left + (i < document_->key_columns ? gutter_ + number_width_ : fixed_ - left_);
    return { x, 0, x + shape.width, header_height() };
}

RECT TableView::cell_area(u32 row, u32 i) const
{
    RECT r = header_area(i);
    double y = double(row) * row_height() - top_;
    y = y < -1e6 ? -1e6 : y > 1e6 ? 1e6 : y;
    r.top = header_height() + static_cast<int>(y);
    r.bottom = r.top + row_height();
    return r;
}

void TableView::make_visible(u32 row, u32 column, bool in_the_middle)
{
    const double at = double(row) * row_height();
    const int body = body_height();
    if (at < top_ || at + row_height() > top_ + body)
        set_top(in_the_middle ? at - body / 3 : at < top_ ? at : at + row_height() - body, false);
    if (column >= document_->key_columns) {
        RECT r;
        GetClientRect(window_, &r);
        const Shape& shape = shapes_[column];
        const int room = r.right - fixed_;
        if (shape.left < left_ || shape.width > room)
            set_left(shape.left);
        else if (shape.left + shape.width > left_ + room)
            set_left(shape.left + shape.width - room);
    }
}

// Of `count` items in order, the one that is closest to `wanted`.
template <class F>
static u32 closest(u32 count, u32 wanted, F item)
{
    u32 from = 0, to = count;
    while (from < to) {
        const u32 middle = from + (to - from) / 2;
        if (item(middle) < wanted)
            from = middle + 1;
        else
            to = middle;
    }
    return from == count || (from && wanted - item(from - 1) < item(from) - wanted) ? from - 1 : from;
}

void TableView::go_near(u32 wanted)
{
    if (count())
        select(closest(count(), wanted, [&](u32 i) { return position(i); }), column_);
}

void TableView::go_near_change(u32 wanted)
{
    const Array<u32>& changes = document_->changes;
    if (!count())
        return;
    if (!changes.empty())
        wanted = changes[closest(static_cast<u32>(changes.size()), wanted, [&](u32 i) { return changes[i]; })];
    const u32 row = closest(count(), wanted, [&](u32 i) { return position(i); });
    select(row, changed_column(row));
}

u32 TableView::changed_column(u32 i)
{
    const u32 row = document_->rows[position(i)];
    if (document_->state(row) != RowState::Changed)
        return column_;
    reader_.read(row);
    const u32 first = changed_span(position(i)).first;
    return first == kNone ? column_ : first;
}

bool TableView::next_change(int way)
{
    const u32 rows = count(), columns = static_cast<u32>(shapes_.size());
    if (!rows)
        return false;
    // Inside a changed row, cell by cell. The other rows are a single stop.
    const auto stops = [&](u32 i, u32 column) {
        const RowState state = document_->state(document_->rows[position(i)]);
        if (state != RowState::Changed)
            return state != RowState::Equal && column == 0;
        return differs(column);
    };
    u32 row = row_, column = column_;
    const u32 start = position(row_);
    reader_.read(document_->rows[start]);
    for (;;) {
        for (;;) {
            if (way > 0 ? column + 1 >= columns : column == 0)
                break;
            column += static_cast<u32>(way);
            if (stops(row, column)) {
                select(row, column);
                return true;
            }
        }
        // To the closest row that is not equal.
        const Array<u32>& changes = document_->changes;
        if (filter_ == Filter::All) {
            u32 from = 0, to = static_cast<u32>(changes.size());
            while (from < to) {
                const u32 middle = from + (to - from) / 2;
                if (changes[middle] < row + (way > 0))
                    from = middle + 1;
                else
                    to = middle;
            }
            if (way > 0 ? from == changes.size() : !from)
                return false;
            row = changes[way > 0 ? from : from - 1];
        } else {
            if (way > 0 ? row + 1 >= rows : !row)
                return false;
            row += static_cast<u32>(way);
        }
        reader_.read(document_->rows[position(row)]);
        column = way > 0 ? 0 : columns;
        if (way > 0 && stops(row, 0)) {
            select(row, 0);
            return true;
        }
    }
}

// ---- Content ----

bool TableView::show(const Document* document, Filter filter)
{
    document_ = document;
    held_ = false;
    generation_++;
    top_ = target_ = 0;
    left_ = fixed_ = moving_width_ = 0;
    row_ = column_ = anchor_ = 0;
    sized_ = kNone;
    moving_ = false;
    dirty_ = true;
    if (!document)
        return true;
    filter_ = filter;
    if ((filter != Filter::All && !filter_rows(*document, filter, &shown_)) || !reader_.init(*document) ||
        !list_columns(all_columns_)) {
        document_ = nullptr;
        return false;
    }
    if (count())
        column_ = changed_column(0);
    moved();
    return true;
}

void TableView::hold()
{
    document_ = nullptr;
    held_ = true;
    moving_ = false;
    sized_ = kNone;
    generation_++;
}

bool TableView::list_columns(bool all)
{
    const Array<ShownColumn>& shown = document_->shown;
    Array<u32> columns;
    Array<Shape> shapes;
    if (!columns.init(shown.size()) || !shapes.init(shown.size()))
        return false;
    for (u32 i = 0; i < shown.size(); i++) {
        if ((all || shown[i].is_main) && !columns.push(i))
            return false;
    }
    if (!shapes.resize(columns.size()))
        return false;
    std::swap(columns_, columns);
    std::swap(shapes_, shapes);
    if (!measure(kNone)) {
        std::swap(columns_, columns);
        std::swap(shapes_, shapes);
        return false;
    }
    all_columns_ = all;
    generation_++;
    sized_ = kNone;
    for (Span& span : spans_)
        span.position = kNone;
    place_columns();
    return true;
}

bool TableView::set_all_columns(bool all)
{
    if (!document_ || all == all_columns_)
        return true;
    const u32 before = columns_[column_];
    if (!list_columns(all))
        return false;
    column_ = 0;
    while (column_ + 1 < columns_.size() && columns_[column_] < before)
        column_++;
    make_visible(row_, column_, false);
    moved();
    return true;
}

bool TableView::set_filter(Filter filter)
{
    Array<u32> shown;
    if (!document_ || (filter != Filter::All && !filter_rows(*document_, filter, &shown)))
        return false;
    const u32 before = count() ? position(row_) : 0;
    std::swap(shown_, shown);
    filter_ = filter;
    generation_++;
    top_ = target_ = 0;
    row_ = anchor_ = 0;
    moving_ = false;
    dirty_ = true;
    if (count())
        go_near(before);
    moved();
    return true;
}

void TableView::restyle(bool other_size)
{
    dirty_ = true;
    style_scroll_bars(window_, *theme_);
    if (document_ && other_size) {
        const Place now = where();
        measure(kNone); // without memory they keep their widths
        place_columns();
        put(now);
    }
    moved();
}

TableView::Place TableView::where() const
{
    Place place = { top_ / placed_row_, kNone, 0 };
    if (document_ && shapes_.size() > document_->key_columns) {
        place.column = column_at(left_);
        place.part = double(left_ - shapes_[place.column].left) / shapes_[place.column].width;
    }
    return place;
}

void TableView::put(const Place& place)
{
    const double top = place.row * row_height(), most = most_top();
    top_ = target_ = top < most ? top : most;
    moving_ = false;
    if (document_ && place.column < shapes_.size()) {
        const Shape& shape = shapes_[place.column];
        left_ = smaller(most_left(), shape.left + static_cast<int>(place.part * shape.width + 0.5));
    }
    dirty_ = true;
    moved();
}

// Finds the widths from some rows of the whole file, first the ones with changes.
bool TableView::measure(u32 only)
{
    const Document& d = *document_;
    const u32 columns = static_cast<u32>(shapes_.size());
    struct Widths {
        int same, before, after, percent;
        u32 texts, numbers;
    };
    Array<Widths> widths;
    if (!widths.init(columns) || !widths.resize(columns))
        return false;
    const int gap = fonts_->px(kGap), most = fonts_->px(320);
    const int usual = text_width(Font::Small, "\xE2\x88\x92" "99,9 %");
    const u32 samples = only != kNone ? 5000 : columns < 100 ? 300 : 10;
    // A 1 is narrower than the other digits, and the rows that are not looked at can have any of them.
    const auto width = [&](Font font, std::string_view s) {
        char digits[64];
        if (s.size() > sizeof(digits))
            return text_width(font, s, most);
        for (size_t i = 0; i < s.size(); i++)
            digits[i] = s[i] == '1' ? '0' : s[i];
        return text_width(font, { digits, s.size() }, most);
    };
    for (const Array<u32>* const list : { &d.changes, static_cast<const Array<u32>*>(nullptr) }) {
        const u32 size = static_cast<u32>(list ? list->size() : d.rows.size());
        const u32 n = size < samples ? size : samples;
        const ULONGLONG start = GetTickCount64(); // a text of another alphabet takes much longer
        for (u32 i = 0; i < n && GetTickCount64() - start < 100; i++) {
            const u32 at = static_cast<u32>(u64(i) * size / n);
            const u32 row = d.rows[list ? (*list)[at] : at];
            const RowState state = d.state(row);
            reader_.read(row);
            for (u32 c = 0; c < columns; c++) {
                if (only != kNone && c != only)
                    continue;
                Widths& w = widths[c];
                Value a, b;
                if (!reader_.values(column(c), &a, &b))
                    return false;
                const Value& v = (row & kOldRow) || column(c).new_column == kNone ? a : b;
                w.texts += !v.text.empty();
                w.numbers += v.kind == Kind::Number || (v.kind == Kind::Text && is_number(v.text));
                if (state == RowState::Changed && reader_.differs(column(c), a, b)) {
                    double percent;
                    char text[32];
                    const Pair& pair = d.columns.pairs[column(c).pair];
                    const std::string_view why = why_alike(a, b, pair);
                    if (!why.empty()) {
                        w.same = larger(w.same, width(Font::Strong, b.text) + gap + text_width(Font::Small, why));
                        continue;
                    }
                    w.before = larger(w.before, width(Font::Body, told(a.text)));
                    w.after = larger(w.after, width(Font::Strong, told(b.text)));
                    if (percent_change(a, b, pair.old_format, pair.new_format, &percent) == Percent::Known)
                        w.percent = larger(w.percent, larger(usual, text_width(Font::Small, percent_text(percent, text))));
                } else {
                    w.same = larger(w.same, width(Font::Body, v.text));
                }
            }
        }
    }
    for (u32 c = 0; c < columns; c++) {
        if (only != kNone && c != only)
            continue;
        const Widths& w = widths[c];
        const ShownColumn& shown = column(c);
        Shape& shape = shapes_[c];
        shape.is_number = !shown.is_key && w.texts && w.numbers >= w.texts - w.texts / 10;
        shape.new_width = larger(w.after, w.same);
        shape.percent_width = shape.is_number ? w.percent : 0;
        int content = shape.is_number ? shape.new_width : w.same;
        if (w.before)
            content = larger(content, w.before + gap + (shape.is_number ? shape.new_width : w.after));
        if (shape.percent_width)
            content += gap + shape.percent_width;
        char number[32];
        const std::string_view name = d.name(shown);
        const int title = text_width(Font::SmallStrong, name, most) +
                          (shown.changed ? gap + sign_width() + text_width(Font::Small, count_text(shown.changed, number))
                           : shown.pair == kNone ? sign_width()
                                                 : 0);
        shape.width = smaller(larger(larger(content, title), fonts_->px(kLeastWidth - 2 * kPadding)), fonts_->px(420)) + 2 * fonts_->px(kPadding);
    }
    return true;
}

void TableView::place_columns()
{
    char number[32];
    const u32 rows = document_->old_side.table.rows > document_->new_side.table.rows ? document_->old_side.table.rows
                                                                                    : document_->new_side.table.rows;
    gutter_ = fonts_->px(30);
    number_width_ = larger(text_width(Font::Small, count_text(rows, number)), text_width(Font::Small, tr("fila", "row"))) +
                    fonts_->px(kPadding);
    int at = 0;
    for (u32 i = 0; i < document_->key_columns; i++) {
        shapes_[i].left = at;
        at += shapes_[i].width;
    }
    fixed_ = gutter_ + number_width_ + at;
    at = 0;
    for (u32 i = document_->key_columns; i < shapes_.size(); i++) {
        shapes_[i].left = at;
        at += shapes_[i].width;
    }
    moving_width_ = at;
    placed_row_ = row_height();
    left_ = smaller(left_, most_left());
    dirty_ = true;
}

u32 TableView::column_at(int x) const
{
    u32 from = document_->key_columns, to = static_cast<u32>(shapes_.size());
    while (to - from > 1) {
        const u32 middle = from + (to - from) / 2;
        if (shapes_[middle].left <= x)
            from = middle;
        else
            to = middle;
    }
    return from;
}

// ---- As text ----

static std::string_view state_text(RowState state)
{
    switch (state) {
    case RowState::Changed: return tr("cambiada", "changed");
    case RowState::Added: return tr("agregada", "added");
    case RowState::Removed: return tr("eliminada", "removed");
    case RowState::Skipped: return tr("sin comparar", "not compared");
    default: return tr("igual", "equal");
    }
}

bool TableView::cell_values(u32 row, u32 i, Value* old_value, Value* new_value)
{
    reader_.read(document_->rows[position(row)]);
    return reader_.values(column(i), old_value, new_value);
}

u32 TableView::find_in_row(const Needle& needle, u32 row, u32 from, int way)
{
    const RowState state = this->state(row);
    reader_.read(document_->rows[position(row)]);
    for (u32 c = from; c < columns_.size(); c += static_cast<u32>(way)) {
        Value a, b;
        if (reader_.values(column(c), &a, &b) && cell_has(needle, state, column(c), a, b))
            return c;
    }
    return kNone;
}

bool TableView::has_old_value()
{
    Value a, b;
    return count() && state(row_) == RowState::Changed && cell_values(row_, column_, &a, &b) && reader_.differs(column(column_), a, b);
}

// The value to show of a cell that did not change.
static const Value& only_value(RowState state, const ShownColumn& column, const Value& a, const Value& b)
{
    return state == RowState::Removed || column.new_column == kNone || (state == RowState::Skipped && b.text.empty()) ? a : b;
}

void TableView::describe(u32 row, u32 i, Message* out)
{
    Value a, b;
    if (!cell_values(row, i, &a, &b)) {
        *out << no_memory_text();
        return;
    }
    if (state(row) != RowState::Changed || !reader_.differs(column(i), a, b)) {
        *out << only_value(state(row), column(i), a, b).text;
        return;
    }
    const Pair& pair = document_->columns.pairs[column(i).pair];
    *out << tr("antes ", "before ") << told(a.text) << tr(", ahora ", ", now ") << told(b.text);
    const std::string_view why = why_alike(a, b, pair);
    double percent;
    char text[32];
    if (!why.empty())
        *out << ", " << why;
    else if (percent_change(a, b, pair.old_format, pair.new_format, &percent) == Percent::Known)
        *out << ", " << percent_text(percent, text);
}

void TableView::describe_row(u32 row, Message* out) const
{
    char number[32];
    const u32 at = document_->rows[position(row)];
    *out << tr("Fila ", "Row ") << count_text(u64(at & ~kOldRow) + 1, number)
         << (at & kOldRow ? tr(" del anterior, ", " of the old file, ") : ", ") << state_text(document_->state(at));
}

// A cell for a program that reads rows with tabs, like Excel does.
static bool append_cell(std::string_view a, std::string_view arrow, std::string_view b, Array<char>* out)
{
    bool quoted = false;
    for (const std::string_view s : { a, b }) {
        for (const char c : s)
            quoted |= c == '\t' || c == '\n' || c == '\r' || c == '"';
    }
    const auto add = [&](std::string_view s) {
        size_t from = 0;
        for (size_t i = 0; quoted && i < s.size(); i++) {
            if (s[i] != '"')
                continue;
            if (!out->append(s.data() + from, i - from) || !out->push('"'))
                return false;
            from = i;
        }
        return out->append(s.data() + from, s.size() - from);
    };
    return (!quoted || out->push('"')) && add(a) && out->append(arrow.data(), arrow.size()) && add(b) &&
           (!quoted || out->push('"'));
}

bool TableView::copy(Copy what, Array<char>* out)
{
    const auto add = [&](std::string_view s) { return out->append(s.data(), s.size()); };
    Value a, b;
    if (!out->init(size_t(1) << 32))
        return false;
    if (what != Copy::Rows) {
        if (!cell_values(row_, column_, &a, &b))
            return false;
        return add(what == Copy::OldCell ? a.text : only_value(state(row_), column(column_), a, b).text);
    }
    const u32 columns = static_cast<u32>(columns_.size());
    if (!add(tr("Estado\tFila", "State\tRow")))
        return false;
    for (u32 c = 0; c < columns; c++) {
        if (!out->push('\t') || !append_cell(column_name(c), {}, {}, out))
            return false;
    }
    for (u32 row = first_selected(); row <= last_selected(); row++) {
        const u32 at = document_->rows[position(row)];
        const RowState state = document_->state(at);
        char digits[20];
        size_t from = sizeof(digits);
        for (u32 n = (at & ~kOldRow) + 1; n; n /= 10)
            digits[--from] = static_cast<char>('0' + n % 10);
        if (!add("\r\n") || !add(state_text(state)) || !out->push('\t') || !out->append(digits + from, sizeof(digits) - from))
            return false;
        reader_.read(at);
        for (u32 c = 0; c < columns; c++) {
            if (!reader_.values(column(c), &a, &b) || !out->push('\t'))
                return false;
            const bool changed = state == RowState::Changed && reader_.differs(column(c), a, b);
            const Value& v = only_value(state, column(c), a, b);
            if (!(changed ? append_cell(a.text, " → ", b.text, out) : append_cell(v.text, {}, {}, out)))
                return false;
        }
    }
    return add("\r\n");
}

// ---- Drawing ----

void TableView::paint(HDC to)
{
    RECT r;
    GetClientRect(window_, &r);
    if (r.right <= 0 || r.bottom <= 0)
        return;
    const int header = header_height(), row = row_height(), body = larger(0, r.bottom - header);
    if (held_ && drawn_width_ == r.right && drawn_height_ == r.bottom && canvas_.dc()) {
        BitBlt(to, 0, 0, r.right, header, canvas_.dc(), 0, 0, SRCCOPY);
        BitBlt(to, 0, header, r.right, body, canvas_.dc(), 0, header + row, SRCCOPY);
        return;
    }
    // Room for a row above and another one below, so that the ones at the edges are drawn whole.
    if (drawn_width_ != r.right || drawn_height_ != r.bottom || !canvas_.dc())
        dirty_ = true;
    if (!canvas_.resize(r.right, header + body + 2 * row)) {
        SetBkColor(to, theme_->surface);
        ExtTextOutW(to, 0, 0, ETO_OPAQUE, &r, nullptr, 0, nullptr);
        return;
    }
    update(r.right, body);
    drawn_width_ = r.right;
    drawn_height_ = r.bottom;
    BitBlt(to, 0, 0, r.right, header, canvas_.dc(), 0, 0, SRCCOPY);
    BitBlt(to, 0, header, r.right, body, canvas_.dc(), 0, header + row, SRCCOPY);
}

void TableView::update(int width, int height)
{
    const long long top = static_cast<long long>(top_);
    const int first = header_height() + row_height();
    if (!document_) {
        canvas_.fill(0, 0, width, first + height + row_height(), theme_->surface);
        return;
    }
    const long long way = top - drawn_top_;
    const bool all = dirty_ || left_ != drawn_left_ || way >= height || way <= -height;
    drawn_top_ = top;
    drawn_left_ = left_;
    if (all) {
        paint_header(width);
        paint_rows(0, height, width);
    } else {
        const int dy = static_cast<int>(way);
        if (dy > 0) {
            BitBlt(canvas_.dc(), 0, first, width, height - dy, canvas_.dc(), 0, first + dy, SRCCOPY);
            paint_rows(height - dy, height, width);
        } else if (dy < 0) {
            BitBlt(canvas_.dc(), 0, first - dy, width, height + dy, canvas_.dc(), 0, first, SRCCOPY);
            paint_rows(0, -dy, width);
        }
        for (const u32 row : touched_) {
            const long long y = static_cast<long long>(row) * row_height() - top;
            if (row < count() && y > -row_height() && y < height)
                paint_row(row, static_cast<int>(y) + first, width);
        }
    }
    dirty_ = false;
    touched_[0] = touched_[1] = kNone;
}

void TableView::paint_header(int width)
{
    const int height = header_height(), padding = fonts_->px(kPadding), gap = fonts_->px(kGap);
    const int y = height / 2 + text_drop(Font::SmallStrong);
    const Document& d = *document_;
    canvas_.clip(0, height);
    canvas_.fill(0, 0, width, height, theme_->surface);
    const auto title = [&](u32 c, int x) {
        const ShownColumn& column = this->column(c);
        const Shape& shape = shapes_[c];
        const bool added = column.old_column == kNone, removed = column.new_column == kNone;
        const std::string_view name = d.name(column);
        const COLORREF color = added ? theme_->added : removed ? theme_->removed : theme_->ink;
        const std::string_view sign = added ? "+" : removed ? "\xE2\x88\x92" : column.changed ? "~" : "";
        char number[32];
        std::string_view changed = column.changed ? count_text(column.changed, number) : std::string_view();
        int extra = changed.empty() ? sign.empty() ? 0 : sign_width() : gap + sign_width() + text_width(Font::Small, changed);
        int room = shape.width - 2 * padding - extra;
        if (!changed.empty() && room < text_width(Font::SmallStrong, name, fonts_->px(30))) { // the name matters more
            changed = {};
            extra = gap + sign_width();
            room = shape.width - 2 * padding - extra;
        }
        const int name_width = smaller(room, text_width(Font::SmallStrong, name, larger(room, 0)));
        int at = shape.is_number ? x + shape.width - padding - extra - name_width : x + padding;
        if (added || removed) {
            canvas_.text(Font::SmallStrong, at, y, sign, color);
            at += sign_width();
        }
        canvas_.text(Font::SmallStrong, at, y, name, color, room);
        if (column.changed) {
            at += name_width + gap;
            canvas_.text(Font::SmallStrong, at, y, sign, theme_->changed);
            canvas_.text(Font::Small, at + sign_width(), y, changed, theme_->changed);
        }
    };
    if (shapes_.size() > d.key_columns) {
        for (u32 c = column_at(left_); c < shapes_.size() && fixed_ + shapes_[c].left - left_ < width; c++)
            title(c, fixed_ + shapes_[c].left - left_);
    }
    canvas_.fill(0, 0, fixed_, height, theme_->surface);
    const std::string_view row_title = tr("fila", "row");
    canvas_.text(Font::Small, gutter_ + number_width_ - text_width(Font::Small, row_title), y, row_title, theme_->muted);
    for (u32 c = 0; c < d.key_columns; c++)
        title(c, gutter_ + number_width_ + shapes_[c].left);
    canvas_.fill(fixed_ - 1, 0, 1, height, theme_->strong_line);
    canvas_.fill(0, height - 1, width, 1, theme_->strong_line);
}

void TableView::paint_rows(int from, int to, int width)
{
    const int row = row_height(), first = header_height() + row;
    const long long top = drawn_top_;
    for (long long i = (top + from) / row; i * row - top < to; i++) {
        const int y = static_cast<int>(i * row - top) + first;
        if (i < count())
            paint_row(static_cast<u32>(i), y, width);
        else
            canvas_.fill(0, y, width, row, theme_->surface);
    }
}

void TableView::paint_row(u32 i, int y, int width)
{
    const Document& d = *document_;
    const int height = row_height();
    const u32 row = d.rows[position(i)];
    const RowState state = d.state(row);
    const COLORREF own = state == RowState::Added     ? theme_->added_tint
                         : state == RowState::Removed ? theme_->removed_tint
                                                      : theme_->surface;
    const bool chosen = first_selected() != last_selected() && i >= first_selected() && i <= last_selected();
    const COLORREF back = chosen ? theme_->selected : own;
    const u32 first = shapes_.size() > d.key_columns ? column_at(left_) : d.key_columns;
    reader_.read(row);
    // The changes outside the view leave a mark on their side.
    bool mark_left = false, mark_right = false;
    canvas_.clip(y, y + height);
    canvas_.fill(0, y, width, height, back);
    if (shapes_.size() > d.key_columns) {
        // The ones that are seen well enough.
        const u32 seen = shapes_[first].left + shapes_[first].width - left_ < fonts_->px(24) ? first + 1 : first;
        u32 last = first;
        for (u32 c = first; c < shapes_.size() && fixed_ + shapes_[c].left - left_ < width; c++) {
            const int x = fixed_ + shapes_[c].left - left_;
            paint_cell(c, state, x, y);
            if (x + fonts_->px(24) < width)
                last = c + 1;
        }
        if (state == RowState::Changed) {
            const Span& span = changed_span(position(i));
            mark_left = span.first < seen;
            mark_right = span.first != kNone && span.last >= last;
        }
        if (mark_right)
            canvas_.fill(width - fonts_->px(4), y, fonts_->px(4), height, theme_->changed);
    }

    canvas_.fill(0, y, fixed_, height, back);
    static constexpr std::string_view kSigns[] = { "", "~", "+", "\xE2\x88\x92", "?" };
    const COLORREF colors[] = { theme_->muted, theme_->changed, theme_->added, theme_->removed, theme_->changed };
    const std::string_view sign = kSigns[static_cast<size_t>(state)];
    const int middle = y + height / 2;
    canvas_.text(Font::Strong, (gutter_ - text_width(Font::Strong, sign)) / 2 + fonts_->px(2), middle + text_drop(Font::Strong),
                 sign, colors[static_cast<size_t>(state)]);
    char number[32];
    const std::string_view name = count_text(u64(row & ~kOldRow) + 1, number);
    canvas_.text(Font::Small, gutter_ + number_width_ - text_width(Font::Small, name), middle + text_drop(Font::Small), name,
                 theme_->muted);
    for (u32 c = 0; c < d.key_columns; c++)
        paint_cell(c, state, gutter_ + number_width_ + shapes_[c].left, y);

    canvas_.fill(0, y + height - 1, width, 1, theme_->line);
    canvas_.fill(fixed_ - 1, y, 1, height, theme_->strong_line);
    if (chosen)
        canvas_.fill(0, y, fonts_->px(3), height, theme_->accent);
    if (mark_left)
        canvas_.fill(fixed_, y, fonts_->px(4), height, theme_->changed);
    if (i == row_ && column_ < shapes_.size()) {
        const bool key = column_ < d.key_columns;
        const Shape& shape = shapes_[column_];
        const int x = shape.left + (key ? gutter_ + number_width_ : fixed_ - left_);
        const RECT cell = { key ? x : larger(x, fixed_), y, x + shape.width, y + height - 1 };
        if (cell.left < cell.right)
            canvas_.frame(cell, fonts_->px(GetFocus() == window_ ? 2 : 1), theme_->accent);
    }
}

bool TableView::differs(u32 c)
{
    Value a, b;
    return !reader_.values(column(c), &a, &b) || reader_.differs(column(c), a, b); // never hides one
}

const TableView::Span& TableView::changed_span(u32 at)
{
    Span& span = spans_[at % (sizeof(spans_) / sizeof(spans_[0]))];
    if (span.position == at)
        return span;
    span = { at, kNone, 0 };
    for (u32 c = document_->key_columns; c < columns_.size() && span.first == kNone; c++) {
        if (differs(c))
            span.first = c;
    }
    if (span.first != kNone) {
        span.last = static_cast<u32>(columns_.size()) - 1;
        while (span.last > span.first && !differs(span.last))
            span.last--;
    }
    return span;
}

void TableView::struck(Font font, int x, int y, std::string_view s, COLORREF color, int room)
{
    const int width = canvas_.text(font, x, y, s, color, room);
    const int at = y - text_drop(font) * 3 / 4;
    if (width)
        canvas_.fill(x - 1, at, width + 2, fonts_->px(1), color);
}

void TableView::paint_cell(u32 c, RowState state, int x, int y)
{
    const ShownColumn& column = this->column(c);
    const Shape& shape = shapes_[c];
    Value a, b;
    if (!reader_.values(column, &a, &b)) {
        canvas_.text(Font::Small, x + fonts_->px(kPadding), y + row_height() / 2 + text_drop(Font::Small), tr("sin memoria", "no memory"),
                     theme_->removed, shape.width - 2 * fonts_->px(kPadding));
        return;
    }
    if (state == RowState::Changed && reader_.differs(column, a, b)) {
        paint_changed(shape, a, b, column, x, y);
        return;
    }
    const bool removed = state == RowState::Removed;
    const Value& v = only_value(state, column, a, b);
    if (v.text.empty())
        return;
    const int padding = fonts_->px(kPadding), gap = fonts_->px(kGap);
    const int room = shape.width - 2 * padding;
    const int base = y + row_height() / 2 + text_drop(Font::Body);
    const COLORREF color = !removed && (column.is_key || state == RowState::Added) ? theme_->ink : theme_->muted;
    int at = x + padding;
    if (shape.is_number) {
        // In the same place as the new values.
        const int after = shape.percent_width ? shape.percent_width + gap : 0;
        at = larger(at, x + shape.width - padding - after - text_width(Font::Body, v.text, room));
    }
    if (removed)
        struck(Font::Body, at, base, v.text, column.is_key ? theme_->removed : theme_->muted, x + shape.width - padding - at);
    else
        canvas_.text(Font::Body, at, base, v.text, color, x + shape.width - padding - at);
}

void TableView::paint_changed(const Shape& shape, const Value& a, const Value& b, const ShownColumn& column, int x, int y)
{
    const int height = row_height(), padding = fonts_->px(kPadding), gap = fonts_->px(kGap), one = fonts_->px(1);
    const int middle = y + height / 2, base = middle + text_drop(Font::Body), small = middle + text_drop(Font::Small);
    const RECT cell = { x + one, y + one, x + shape.width - one, y + height - one - 1 };
    canvas_.fill(cell, theme_->changed_tint);
    if (theme_->high_contrast)
        canvas_.frame(cell, one, theme_->ink);
    const int left = x + padding, right = x + shape.width - padding, room = right - left;
    const Pair& pair = document_->columns.pairs[column.pair];
    const std::string_view why = why_alike(a, b, pair);
    if (!why.empty()) {
        const int most = larger(room - text_width(Font::Small, why) - gap, room / 2);
        const int width = canvas_.text(Font::Strong, left, base, b.text, theme_->ink, most);
        canvas_.text(Font::Small, left + width + gap, small, why, theme_->changed, room - width - gap);
        return;
    }
    const std::string_view before = told(a.text), after = told(b.text);
    const bool was_empty = before.data() != a.text.data(), is_empty = after.data() != b.text.data();
    const Font before_font = was_empty ? Font::Small : Font::Body, after_font = is_empty ? Font::Small : Font::Strong;
    const int after_width = text_width(after_font, after, room), before_width = text_width(before_font, before, room);
    const auto draw_before = [&](int at, std::string_view s, int most) {
        if (was_empty)
            canvas_.text(before_font, at, small, s, theme_->muted, most);
        else
            struck(before_font, at, base, s, theme_->muted, most);
    };
    if (shape.is_number) {
        char text[32];
        std::string_view change;
        double percent;
        if (percent_change(a, b, pair.old_format, pair.new_format, &percent) == Percent::Known)
            change = percent_text(percent, text);
        // The widths come from some rows: this one can need more.
        const int change_width = larger(shape.percent_width, text_width(Font::Small, change));
        const int end = right - (change_width ? change_width + gap : 0);
        if (before_width + gap + after_width <= end - left) {
            canvas_.text(Font::Small, right - text_width(Font::Small, change), small, change, theme_->changed);
            canvas_.text(after_font, end - after_width, is_empty ? small : base, after, is_empty ? theme_->muted : theme_->ink);
            draw_before(larger(left, end - larger(after_width, shape.new_width) - gap - before_width), before, before_width + 1);
            return;
        }
        // Without room for everything, the two values go before the change.
    }
    // Both share the room. The new value keeps almost two thirds of it, and the old one at least its "…".
    const auto share = [&](std::string_view old_text, int old_width, std::string_view new_text, int new_width) {
        int most = room - new_width - gap;
        if (most < old_width)
            most = larger(most, larger(room / 3 - gap, text_width(before_font, kEllipsis)));
        const int used = smaller(old_width, most);
        draw_before(left, old_text, used + 1);
        canvas_.text(after_font, left + used + gap, is_empty ? small : base, new_text, is_empty ? theme_->muted : theme_->ink,
                     room - used - gap);
    };
    // Two long texts that are the same up to where they would be cut start a little before their difference.
    const size_t same = was_empty || is_empty || before_width + gap + after_width <= room ? 0 : shared_start(before, after);
    if (same && text_width(before_font, before.substr(0, same), room) > room / 3 - gap - fonts_->px(24)) {
        char texts[2][512];
        const std::string_view old_end = end_text(before, same, texts[0]), new_end = end_text(after, same, texts[1]);
        share(old_end, text_width(before_font, old_end, room), new_end, text_width(after_font, new_end, room));
    } else {
        share(before, before_width, after, after_width);
    }
}

} // namespace ldd
