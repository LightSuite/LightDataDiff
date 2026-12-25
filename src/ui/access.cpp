#include "access.h"

#include <new>

#include <objbase.h>
#include <oleauto.h>
#include <uiautomationclient.h>
#include <uiautomationcore.h>
#include <uiautomationcoreapi.h>

namespace ldd {
namespace {

// The libraries are loaded when the first screen reader asks for something.
struct Api {
    decltype(&UiaReturnRawElementProvider) give;
    decltype(&UiaHostProviderFromHwnd) host;
    decltype(&UiaRaiseAutomationEvent) raise;
    decltype(&UiaClientsAreListening) listening;
    HRESULT(WINAPI* notify)(IRawElementProviderSimple*, NotificationKind, NotificationProcessing, BSTR, BSTR); // Windows 10 1709
    decltype(&SysAllocStringLen) text;
    decltype(&SysFreeString) free_text;
    decltype(&SafeArrayCreateVector) array;
    decltype(&SafeArrayPutElement) put;
    bool ready;
};
Api g_api;
bool g_closed;

bool load_api()
{
    static bool tried = false;
    if (tried)
        return g_api.ready;
    tried = true;
    constexpr const wchar_t* kCore = L"uiautomationcore.dll";
    constexpr const wchar_t* kTypes = L"oleaut32.dll";
    const auto start = from_system<decltype(&CoInitializeEx)>(L"ole32.dll", "CoInitializeEx");
    g_api.give = from_system<decltype(g_api.give)>(kCore, "UiaReturnRawElementProvider");
    g_api.host = from_system<decltype(g_api.host)>(kCore, "UiaHostProviderFromHwnd");
    g_api.raise = from_system<decltype(g_api.raise)>(kCore, "UiaRaiseAutomationEvent");
    g_api.listening = from_system<decltype(g_api.listening)>(kCore, "UiaClientsAreListening");
    g_api.notify = from_system<decltype(g_api.notify)>(kCore, "UiaRaiseNotificationEvent");
    g_api.text = from_system<decltype(g_api.text)>(kTypes, "SysAllocStringLen");
    g_api.free_text = from_system<decltype(g_api.free_text)>(kTypes, "SysFreeString");
    g_api.array = from_system<decltype(g_api.array)>(kTypes, "SafeArrayCreateVector");
    g_api.put = from_system<decltype(g_api.put)>(kTypes, "SafeArrayPutElement");
    g_api.ready = start && g_api.give && g_api.host && g_api.raise && g_api.listening && g_api.text && g_api.free_text && g_api.array &&
                  g_api.put && SUCCEEDED(start(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE));
    return g_api.ready;
}

bool listening()
{
    return g_api.ready && !g_closed && g_api.listening();
}

BSTR make_text(std::string_view s)
{
    Array<wchar_t> wide;
    const int size = static_cast<int>(s.size() < (1 << 20) ? s.size() : 1 << 20);
    if (!size || !wide.init(static_cast<size_t>(size)) || !wide.resize(static_cast<size_t>(size)))
        return g_api.text(L"", 0);
    return g_api.text(wide.data(), static_cast<UINT>(MultiByteToWideChar(CP_UTF8, 0, s.data(), size, wide.data(), size)));
}

enum class Part : int { Window, Area, Table, Header, Title, Row, Cell };

constexpr u32 kMostTitles = 256; // with more columns, only the titles in view are given all at once

// Something that a screen reader can ask about. All of them are the same class: what they are is in `part_`.
class Element final : public IRawElementProviderSimple,
                      public IRawElementProviderFragment,
                      public IRawElementProviderFragmentRoot,
                      public IInvokeProvider,
                      public IToggleProvider,
                      public ISelectionItemProvider,
                      public ISelectionProvider,
                      public IValueProvider,
                      public IScrollItemProvider,
                      public IGridProvider,
                      public ITableProvider,
                      public IGridItemProvider,
                      public ITableItemProvider {
public:
    // `a` is the action of an area, the row, or the column of a title; `b` the column of a cell.
    Element(Window* window, Part part, u32 a = 0, u32 b = 0)
        : window_(*window), part_(part), a_(a), b_(b), generation_(window->table().generation())
    {
    }

    IFACEMETHODIMP QueryInterface(REFIID id, void** out) override
    {
        *out = nullptr;
        if (id == __uuidof(IUnknown) || id == __uuidof(IRawElementProviderSimple))
            *out = static_cast<IRawElementProviderSimple*>(this);
        else if (id == __uuidof(IRawElementProviderFragment))
            *out = static_cast<IRawElementProviderFragment*>(this);
        else if (id == __uuidof(IRawElementProviderFragmentRoot) && is_root())
            *out = static_cast<IRawElementProviderFragmentRoot*>(this);
        else if (id == __uuidof(IInvokeProvider))
            *out = pattern(UIA_InvokePatternId);
        else if (id == __uuidof(IToggleProvider))
            *out = pattern(UIA_TogglePatternId);
        else if (id == __uuidof(ISelectionItemProvider))
            *out = pattern(UIA_SelectionItemPatternId);
        else if (id == __uuidof(ISelectionProvider))
            *out = pattern(UIA_SelectionPatternId);
        else if (id == __uuidof(IValueProvider))
            *out = pattern(UIA_ValuePatternId);
        else if (id == __uuidof(IScrollItemProvider))
            *out = pattern(UIA_ScrollItemPatternId);
        else if (id == __uuidof(IGridProvider))
            *out = pattern(UIA_GridPatternId);
        else if (id == __uuidof(ITableProvider))
            *out = pattern(UIA_TablePatternId);
        else if (id == __uuidof(IGridItemProvider))
            *out = pattern(UIA_GridItemPatternId);
        else if (id == __uuidof(ITableItemProvider))
            *out = pattern(UIA_TableItemPatternId);
        if (!*out)
            return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&references_)); }
    IFACEMETHODIMP_(ULONG) Release() override
    {
        const LONG left = InterlockedDecrement(&references_);
        if (!left)
            delete this;
        return static_cast<ULONG>(left);
    }

    // ---- Any element ----

    IFACEMETHODIMP get_ProviderOptions(ProviderOptions* out) override
    {
        *out = static_cast<ProviderOptions>(ProviderOptions_ServerSideProvider | ProviderOptions_UseComThreading);
        return S_OK;
    }

    IFACEMETHODIMP GetPatternProvider(PATTERNID id, IUnknown** out) override
    {
        *out = static_cast<IUnknown*>(pattern(id));
        if (*out)
            AddRef();
        return S_OK;
    }

    IFACEMETHODIMP GetPropertyValue(PROPERTYID id, VARIANT* out) override
    {
        out->vt = VT_EMPTY;
        if (!exists())
            return UIA_E_ELEMENTNOTAVAILABLE;
        const auto truth = [&](bool value) {
            out->vt = VT_BOOL;
            out->boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
        };
        const auto text = [&](std::string_view s) {
            out->vt = VT_BSTR;
            out->bstrVal = make_text(s);
        };
        const auto number = [&](int n) {
            out->vt = VT_I4;
            out->lVal = n;
        };
        const bool is_button = part_ == Part::Area && Window::is_button(action()) && action() != kMap;
        switch (id) {
        case UIA_ControlTypePropertyId:
            number(control_type());
            break;
        case UIA_NamePropertyId:
            if (part_ != Part::Window) {
                Message name;
                put_name(&name);
                text(name);
            }
            break;
        case UIA_LocalizedControlTypePropertyId:
            if (part_ == Part::Row)
                text(tr("fila", "row"));
            else if (part_ == Part::Cell)
                text(tr("celda", "cell"));
            break;
        case UIA_IsControlElementPropertyId:
        case UIA_IsContentElementPropertyId:
            truth(id == UIA_IsControlElementPropertyId || part_ != Part::Header);
            break;
        case UIA_IsEnabledPropertyId:
            truth(true);
            break;
        case UIA_IsKeyboardFocusablePropertyId:
            truth(is_button || part_ == Part::Table || part_ == Part::Cell);
            break;
        case UIA_HasKeyboardFocusPropertyId:
            truth(has_focus());
            break;
        case UIA_IsOffscreenPropertyId: {
            UiaRect r;
            truth(FAILED(get_BoundingRectangle(&r)) || r.width <= 0 || r.height <= 0);
            break;
        }
        case UIA_AcceleratorKeyPropertyId:
            if (part_ == Part::Area && action() == kSearch)
                text("Ctrl+F");
            else if (part_ == Part::Area && action() == kExport)
                text("Ctrl+E");
            break;
        case UIA_AutomationIdPropertyId:
            if (part_ == Part::Area) {
                Message name;
                text(name << "area" << u64(a_));
            }
            break;
        case UIA_HelpTextPropertyId:
            if (part_ == Part::Table)
                text(tr("F8 va al siguiente cambio y Mayús+F8 al anterior", "F8 goes to the next change, and Shift+F8 to the previous one"));
            break;
        }
        return S_OK;
    }

    IFACEMETHODIMP get_HostRawElementProvider(IRawElementProviderSimple** out) override
    {
        *out = nullptr;
        return is_root() && !g_closed ? g_api.host(handle(), out) : S_OK;
    }

    IFACEMETHODIMP Navigate(NavigateDirection way, IRawElementProviderFragment** out) override
    {
        *out = nullptr;
        if (!exists())
            return UIA_E_ELEMENTNOTAVAILABLE;
        const bool first = way == NavigateDirection_FirstChild, last = way == NavigateDirection_LastChild;
        const bool next = way == NavigateDirection_NextSibling, previous = way == NavigateDirection_PreviousSibling;
        const bool up = way == NavigateDirection_Parent;
        const TableView& t = table();
        const u32 from_row = t.count() ? t.first_row() : 0, to_row = from_row + t.rows_in_view();
        switch (part_) {
        case Part::Window:
            if ((first || last) && window_.area_count())
                give(out, Part::Area, static_cast<u32>(window_.area(first ? 0 : window_.area_count() - 1).action));
            break;
        case Part::Area:
            if (up)
                give(out, Part::Window);
            for (u32 i = 0; i < window_.area_count() && (next || previous); i++) {
                const u32 other = next ? i + 1 : i - 1;
                if (window_.area(i).action == action() && other < window_.area_count()) {
                    give(out, Part::Area, static_cast<u32>(window_.area(other).action));
                    break;
                }
            }
            break;
        case Part::Table:
            if (!t.count())
                break;
            if (last && to_row > from_row)
                give(out, Part::Row, to_row - 1);
            else if (first || last)
                give(out, Part::Header);
            break;
        case Part::Header:
            if (up)
                give(out, Part::Table);
            else if (next && to_row > from_row)
                give(out, Part::Row, from_row);
            else if (first || last)
                give(out, Part::Title, first ? 0 : last_column());
            break;
        case Part::Row:
            if (up)
                give(out, Part::Table);
            else if (next && a_ + 1 < to_row)
                give(out, Part::Row, a_ + 1);
            else if (previous && a_ > from_row)
                give(out, Part::Row, a_ - 1);
            else if (previous)
                give(out, Part::Header);
            else if (first || last)
                give(out, Part::Cell, a_, first ? 0 : last_column());
            break;
        case Part::Title:
        case Part::Cell: {
            const u32 column = part_ == Part::Title ? a_ : b_;
            const u32 other = next ? next_column(column) : previous ? previous_column(column) : kNone;
            if (up)
                give(out, part_ == Part::Title ? Part::Header : Part::Row, a_);
            else if (other != kNone)
                give(out, part_, part_ == Part::Title ? other : a_, other);
            break;
        }
        }
        return S_OK;
    }

    IFACEMETHODIMP GetRuntimeId(SAFEARRAY** out) override
    {
        *out = nullptr;
        if (is_root())
            return S_OK; // Windows makes it from the window
        const int id[] = { UiaAppendRuntimeId, static_cast<int>(part_), static_cast<int>(part_ == Part::Area ? 0 : generation_),
                           static_cast<int>(a_), static_cast<int>(b_) };
        *out = g_api.array(VT_I4, 0, 5);
        for (LONG i = 0; *out && i < 5; i++)
            g_api.put(*out, &i, const_cast<int*>(&id[i]));
        return *out ? S_OK : E_OUTOFMEMORY;
    }

    IFACEMETHODIMP get_BoundingRectangle(UiaRect* out) override
    {
        *out = {};
        if (!exists())
            return UIA_E_ELEMENTNOTAVAILABLE;
        RECT client, r = {};
        GetClientRect(handle(), &client);
        const TableView& t = table();
        switch (part_) {
        case Part::Window:
        case Part::Table: r = client; break;
        case Part::Area:
            for (u32 i = 0; i < window_.area_count(); i++) {
                if (window_.area(i).action == action())
                    r = window_.area(i).r;
            }
            break;
        case Part::Header: r = { 0, 0, client.right, t.header_height() }; break;
        case Part::Title: r = t.header_area(a_); break;
        case Part::Row:
            r = t.cell_area(a_, 0);
            r.left = 0;
            r.right = client.right;
            client.top = t.header_height();
            break;
        case Part::Cell:
            r = t.cell_area(a_, b_);
            client.top = t.header_height();
            break;
        }
        RECT seen;
        if (!IntersectRect(&seen, &r, &client))
            return S_OK;
        POINT p = { seen.left, seen.top };
        ClientToScreen(handle(), &p);
        *out = { static_cast<double>(p.x), static_cast<double>(p.y), static_cast<double>(seen.right - seen.left),
                 static_cast<double>(seen.bottom - seen.top) };
        return S_OK;
    }

    IFACEMETHODIMP GetEmbeddedFragmentRoots(SAFEARRAY** out) override
    {
        *out = nullptr;
        return S_OK;
    }

    IFACEMETHODIMP SetFocus() override
    {
        if (!exists())
            return UIA_E_ELEMENTNOTAVAILABLE;
        if (part_ == Part::Cell)
            table().select(a_, b_);
        if (in_table())
            ::SetFocus(table().window());
        else if (part_ == Part::Area && Window::is_button(action()))
            window_.set_focus_to(action());
        return S_OK;
    }

    IFACEMETHODIMP get_FragmentRoot(IRawElementProviderFragmentRoot** out) override
    {
        *out = new (std::nothrow) Element(&window_, in_table() ? Part::Table : Part::Window);
        return *out ? S_OK : E_OUTOFMEMORY;
    }

    // ---- The two windows ----

    IFACEMETHODIMP ElementProviderFromPoint(double x, double y, IRawElementProviderFragment** out) override
    {
        *out = nullptr;
        if (!exists())
            return UIA_E_ELEMENTNOTAVAILABLE;
        POINT p = { static_cast<LONG>(x), static_cast<LONG>(y) };
        ScreenToClient(handle(), &p);
        if (part_ == Part::Window) {
            for (u32 i = window_.area_count(); i--;) {
                if (PtInRect(&window_.area(i).r, p))
                    return give(out, Part::Area, static_cast<u32>(window_.area(i).action));
            }
            return give(out, Part::Window);
        }
        const TableView& t = table();
        const u32 column = t.count() ? t.column_at_point(p.x) : kNone, row = t.count() ? t.row_at(p.y) : kNone;
        if (p.y < t.header_height() && column != kNone)
            return give(out, Part::Title, column);
        if (row != kNone)
            return column == kNone ? give(out, Part::Row, row) : give(out, Part::Cell, row, column);
        return give(out, Part::Table);
    }

    IFACEMETHODIMP GetFocus(IRawElementProviderFragment** out) override
    {
        *out = nullptr;
        if (!exists())
            return UIA_E_ELEMENTNOTAVAILABLE;
        if (part_ == Part::Window && window_.focus() != kNothing)
            return give(out, Part::Area, static_cast<u32>(window_.focus()));
        if (part_ == Part::Table && table().count())
            return give(out, Part::Cell, table().row(), table().current_column());
        return S_OK;
    }

    // ---- What can be done with an area ----

    // Later, because a menu does not return until it is closed.
    IFACEMETHODIMP Invoke() override { return later(kPress, a_); }
    IFACEMETHODIMP Toggle() override { return later(kPress, a_); }
    IFACEMETHODIMP get_ToggleState(ToggleState* out) override
    {
        *out = window_.is_chosen(action()) ? ToggleState_On : ToggleState_Off;
        return S_OK;
    }

    IFACEMETHODIMP Select() override
    {
        if (!exists())
            return UIA_E_ELEMENTNOTAVAILABLE;
        if (part_ == Part::Area)
            return later(kPress, a_);
        table().select(a_, b_);
        return S_OK;
    }
    IFACEMETHODIMP AddToSelection() override { return UIA_E_INVALIDOPERATION; }
    IFACEMETHODIMP RemoveFromSelection() override { return UIA_E_INVALIDOPERATION; }
    IFACEMETHODIMP get_IsSelected(BOOL* out) override
    {
        *out = FALSE;
        if (!exists())
            return UIA_E_ELEMENTNOTAVAILABLE;
        *out = part_ == Part::Area ? window_.is_chosen(action()) : a_ == table().row() && b_ == table().current_column();
        return S_OK;
    }
    IFACEMETHODIMP get_SelectionContainer(IRawElementProviderSimple** out) override
    {
        *out = new (std::nothrow) Element(&window_, in_table() ? Part::Table : Part::Window);
        return *out ? S_OK : E_OUTOFMEMORY;
    }

    IFACEMETHODIMP GetSelection(SAFEARRAY** out) override
    {
        *out = nullptr;
        if (!exists() || !table().count())
            return S_OK;
        return list(out, 1, [&](u32) { return new (std::nothrow) Element(&window_, Part::Cell, table().row(), table().current_column()); });
    }
    IFACEMETHODIMP get_CanSelectMultiple(BOOL* out) override
    {
        *out = FALSE;
        return S_OK;
    }
    IFACEMETHODIMP get_IsSelectionRequired(BOOL* out) override
    {
        *out = TRUE;
        return S_OK;
    }

    // ---- The table ----

    IFACEMETHODIMP get_RowCount(int* out) override
    {
        *out = static_cast<int>(table().count());
        return S_OK;
    }
    IFACEMETHODIMP get_ColumnCount(int* out) override
    {
        *out = table().count() ? static_cast<int>(table().column_count()) : 0;
        return S_OK;
    }
    IFACEMETHODIMP GetItem(int row, int column, IRawElementProviderSimple** out) override
    {
        *out = nullptr;
        if (row < 0 || column < 0 || static_cast<u32>(row) >= table().count() || static_cast<u32>(column) >= table().column_count())
            return E_INVALIDARG;
        *out = new (std::nothrow) Element(&window_, Part::Cell, static_cast<u32>(row), static_cast<u32>(column));
        return *out ? S_OK : E_OUTOFMEMORY;
    }

    IFACEMETHODIMP GetRowHeaders(SAFEARRAY** out) override
    {
        *out = nullptr;
        return S_OK;
    }
    IFACEMETHODIMP GetColumnHeaders(SAFEARRAY** out) override
    {
        *out = nullptr;
        if (!table().count())
            return S_OK;
        const u32 columns = table().column_count();
        if (columns <= kMostTitles)
            return list(out, columns, [&](u32 i) { return new (std::nothrow) Element(&window_, Part::Title, i); });
        u32 count = 0;
        for (u32 c = 0; c != kNone; c = next_column(c))
            count++;
        u32 c = 0;
        return list(out, count, [&](u32) {
            const u32 now = c;
            c = next_column(c);
            return new (std::nothrow) Element(&window_, Part::Title, now);
        });
    }
    IFACEMETHODIMP get_RowOrColumnMajor(RowOrColumnMajor* out) override
    {
        *out = RowOrColumnMajor_RowMajor;
        return S_OK;
    }

    // ---- A cell ----

    IFACEMETHODIMP get_Row(int* out) override
    {
        *out = static_cast<int>(a_);
        return S_OK;
    }
    IFACEMETHODIMP get_Column(int* out) override
    {
        *out = static_cast<int>(b_);
        return S_OK;
    }
    IFACEMETHODIMP get_RowSpan(int* out) override
    {
        *out = 1;
        return S_OK;
    }
    IFACEMETHODIMP get_ColumnSpan(int* out) override
    {
        *out = 1;
        return S_OK;
    }
    IFACEMETHODIMP get_ContainingGrid(IRawElementProviderSimple** out) override
    {
        *out = new (std::nothrow) Element(&window_, Part::Table);
        return *out ? S_OK : E_OUTOFMEMORY;
    }
    IFACEMETHODIMP GetRowHeaderItems(SAFEARRAY** out) override
    {
        *out = nullptr;
        return S_OK;
    }
    IFACEMETHODIMP GetColumnHeaderItems(SAFEARRAY** out) override
    {
        *out = nullptr;
        return exists() ? list(out, 1, [&](u32) { return new (std::nothrow) Element(&window_, Part::Title, b_); }) : UIA_E_ELEMENTNOTAVAILABLE;
    }
    IFACEMETHODIMP SetValue(LPCWSTR) override { return UIA_E_INVALIDOPERATION; }
    IFACEMETHODIMP get_Value(BSTR* out) override
    {
        *out = nullptr;
        if (!exists())
            return UIA_E_ELEMENTNOTAVAILABLE;
        Message text;
        put_name(&text);
        *out = make_text(text);
        return S_OK;
    }
    IFACEMETHODIMP get_IsReadOnly(BOOL* out) override
    {
        *out = TRUE;
        return S_OK;
    }
    IFACEMETHODIMP ScrollIntoView() override
    {
        if (!exists())
            return UIA_E_ELEMENTNOTAVAILABLE;
        table().show_cell(a_, part_ == Part::Cell ? b_ : table().current_column());
        return S_OK;
    }

private:
    ~Element() = default;

    TableView& table() const { return window_.table(); }
    int action() const { return static_cast<int>(a_); }
    bool is_root() const { return part_ == Part::Window || part_ == Part::Table; }
    bool in_table() const { return part_ >= Part::Table; }
    HWND handle() const { return in_table() ? table().window() : window_.handle(); }

    bool exists() const
    {
        if (g_closed)
            return false;
        const TableView& t = table();
        const bool same = t.count() && generation_ == t.generation();
        switch (part_) {
        case Part::Area:
            for (u32 i = 0; i < window_.area_count(); i++) {
                if (window_.area(i).action == action())
                    return true;
            }
            return false;
        case Part::Header: return same;
        case Part::Title: return same && a_ < t.column_count();
        case Part::Row: return same && a_ < t.count();
        case Part::Cell: return same && a_ < t.count() && b_ < t.column_count();
        default: return true;
        }
    }

    bool has_focus() const
    {
        const HWND now = ::GetFocus();
        if (part_ == Part::Cell)
            return now == table().window() && a_ == table().row() && b_ == table().current_column();
        if (part_ == Part::Area)
            return now == window_.handle() && window_.focus() == action();
        if (part_ == Part::Window)
            return now == window_.handle() && window_.focus() == kNothing;
        return part_ == Part::Table && now == table().window() && !table().count();
    }

    int control_type() const
    {
        switch (part_) {
        case Part::Window: return UIA_WindowControlTypeId;
        case Part::Table: return UIA_DataGridControlTypeId;
        case Part::Header: return UIA_HeaderControlTypeId;
        case Part::Title: return UIA_HeaderItemControlTypeId;
        case Part::Row:
        case Part::Cell: return UIA_DataItemControlTypeId;
        default: break;
        }
        return action() == kPanelToggle        ? UIA_CheckBoxControlTypeId
               : Window::is_group(action())    ? UIA_RadioButtonControlTypeId
               : action() == kMap              ? UIA_ImageControlTypeId
               : Window::is_button(action()) ? UIA_ButtonControlTypeId
                                               : UIA_TextControlTypeId;
    }

    void put_name(Message* out) const
    {
        switch (part_) {
        case Part::Area: {
            Text text;
            window_.label(action(), &text);
            *out << text;
            break;
        }
        case Part::Table: *out << tr("Filas", "Rows"); break;
        case Part::Title: *out << table().column_name(a_); break;
        case Part::Row: table().describe_row(a_, out); break;
        case Part::Cell: table().describe(a_, b_, out); break;
        default: break;
        }
    }

    // Itself, as one of the things that it can do.
    void* pattern(PATTERNID id)
    {
        const bool area = part_ == Part::Area, cell = part_ == Part::Cell, grid = part_ == Part::Table;
        const bool button = area && Window::is_button(action()) && action() != kMap;
        const bool toggle = area && action() == kPanelToggle, group = button && !toggle && Window::is_group(action());
        switch (id) {
        case UIA_InvokePatternId: return button && !toggle && !group ? static_cast<IInvokeProvider*>(this) : nullptr;
        case UIA_TogglePatternId: return toggle ? static_cast<IToggleProvider*>(this) : nullptr;
        case UIA_SelectionItemPatternId: return group || cell ? static_cast<ISelectionItemProvider*>(this) : nullptr;
        case UIA_SelectionPatternId: return grid ? static_cast<ISelectionProvider*>(this) : nullptr;
        case UIA_ValuePatternId: return cell ? static_cast<IValueProvider*>(this) : nullptr;
        case UIA_ScrollItemPatternId: return cell || part_ == Part::Row ? static_cast<IScrollItemProvider*>(this) : nullptr;
        case UIA_GridPatternId: return grid ? static_cast<IGridProvider*>(this) : nullptr;
        case UIA_TablePatternId: return grid ? static_cast<ITableProvider*>(this) : nullptr;
        case UIA_GridItemPatternId: return cell ? static_cast<IGridItemProvider*>(this) : nullptr;
        case UIA_TableItemPatternId: return cell ? static_cast<ITableItemProvider*>(this) : nullptr;
        default: return nullptr;
        }
    }

    HRESULT give(IRawElementProviderFragment** out, Part part, u32 a = 0, u32 b = 0) const
    {
        *out = new (std::nothrow) Element(&window_, part, a, part == Part::Cell ? b : 0);
        return *out ? S_OK : E_OUTOFMEMORY;
    }

    template <class F>
    static HRESULT list(SAFEARRAY** out, u32 count, F make)
    {
        *out = g_api.array(VT_UNKNOWN, 0, count);
        for (u32 i = 0; *out && i < count; i++) {
            LONG at = static_cast<LONG>(i);
            Element* const e = make(i);
            if (!e)
                continue;
            g_api.put(*out, &at, static_cast<IUnknown*>(static_cast<IRawElementProviderSimple*>(e)));
            e->Release();
        }
        return *out ? S_OK : E_OUTOFMEMORY;
    }

    HRESULT later(UINT message, u32 what) const
    {
        if (!exists())
            return UIA_E_ELEMENTNOTAVAILABLE;
        PostMessageW(window_.handle(), message, what, 0);
        return S_OK;
    }

    // The key, and the columns in view.
    u32 next_column(u32 column) const
    {
        const u32 keys = table().document()->key_columns, last = last_column();
        if (column >= last)
            return kNone;
        const u32 first = table().first_column();
        return column + 1 >= keys && column + 1 < first ? first : column + 1;
    }
    u32 previous_column(u32 column) const
    {
        const u32 keys = table().document()->key_columns, first = table().first_column();
        return !column ? kNone : column == first && first >= keys ? (keys ? keys - 1 : kNone) : column - 1;
    }
    u32 last_column() const
    {
        RECT r;
        GetClientRect(table().window(), &r);
        const u32 column = table().column_at_point(r.right - 1);
        return column == kNone ? table().column_count() - 1 : column;
    }

    Window& window_;
    const Part part_;
    const u32 a_, b_, generation_;
    volatile LONG references_ = 1;
};

LRESULT access(Window* window, Part part, WPARAM wide, LPARAM low)
{
    const HWND handle = part == Part::Table ? window->table().window() : window->handle();
    if (static_cast<LONG>(low) != UiaRootObjectId || g_closed || !load_api())
        return DefWindowProcW(handle, WM_GETOBJECT, wide, low);
    Element* const root = new (std::nothrow) Element(window, part);
    if (!root)
        return 0;
    const LRESULT result = g_api.give(handle, wide, low, root);
    root->Release();
    return result;
}

void raise(Window* window, Part part, u32 a, u32 b, EVENTID event)
{
    Element* const e = new (std::nothrow) Element(window, part, a, b);
    if (!e)
        return;
    g_api.raise(e, event);
    e->Release();
}

} // namespace

LRESULT access_window(Window* window, WPARAM wide, LPARAM low)
{
    return access(window, Part::Window, wide, low);
}

LRESULT access_table(Window* window, WPARAM wide, LPARAM low)
{
    return access(window, Part::Table, wide, low);
}

void access_focus(Window* window, bool table)
{
    if (!listening())
        return;
    if (!table)
        raise(window, Part::Area, static_cast<u32>(window->focus()), 0, UIA_AutomationFocusChangedEventId);
    else if (window->table().count() && ::GetFocus() == window->table().window())
        raise(window, Part::Cell, window->table().row(), window->table().current_column(), UIA_AutomationFocusChangedEventId);
}

void access_changed(Window* window)
{
    if (!listening())
        return;
    raise(window, Part::Window, 0, 0, UIA_LayoutInvalidatedEventId);
    if (window->table().count())
        raise(window, Part::Table, 0, 0, UIA_LayoutInvalidatedEventId);
}

void access_announce(Window* window, std::string_view text)
{
    if (!listening() || !g_api.notify || text.empty())
        return;
    Element* const e = new (std::nothrow) Element(window, Part::Window);
    const BSTR said = make_text(text), id = make_text("LightDataDiff");
    if (e && said && id)
        g_api.notify(e, NotificationKind_ActionCompleted, NotificationProcessing_MostRecent, said, id);
    g_api.free_text(said);
    g_api.free_text(id);
    if (e)
        e->Release();
}

void access_closed(Window* window)
{
    g_closed = true;
    if (!g_api.ready)
        return;
    g_api.give(window->handle(), 0, 0, nullptr);
    g_api.give(window->table().window(), 0, 0, nullptr);
}

} // namespace ldd
