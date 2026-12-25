#pragma once

#include <windows.h>
#include <shellapi.h>

#include "export.h"
#include "search.h"
#include "settings.h"
#include "table.h"

namespace ldd {

// Messages of the threads to the window.
constexpr UINT kCompared = WM_APP + 10;  // a Work ended, also if it was abandoned
constexpr UINT kProgress = WM_APP + 11;  // the number of a Work
constexpr UINT kSearched = WM_APP + 12;  // the number of a Task
constexpr UINT kExported = WM_APP + 13;
constexpr UINT kPress = WM_APP + 14;     // an Action, from a screen reader

double now_ms();
void wait_frame(); // until Windows shows the next one

// A comparison in its own thread. It owns the document until it ends, so that the window never waits for it:
// to cancel is to forget it.
struct Work {
    HWND window = nullptr;
    u32 number = 0;
    Document* document = nullptr;
    Document* old_document = nullptr; // to delete: it can take a while
    bool load = false;                // if not, only compares again
    const Arguments* arguments = nullptr;
    Reading reading;
    volatile ULONGLONG told = 0;
    Message problem;
    Status status = Status::NoMemory;
    double took = 0;
};

// Something that reads the document in another thread. The window waits for it before changing anything.
template <class T>
struct Task : T {
    HWND window = nullptr;
    UINT message = 0;
    u32 number = 0;
    HANDLE thread = nullptr;

    bool start(HWND to, UINT when_done, u32 id)
    {
        window = to;
        message = when_done;
        number = id;
        thread = CreateThread(nullptr, 0, go, this, 0, nullptr);
        return thread != nullptr;
    }
    ~Task()
    {
        if (!thread)
            return;
        InterlockedExchange(&this->stopped, 1);
        CancelSynchronousIo(thread);
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
    }

private:
    static DWORD WINAPI go(void* context)
    {
        Task& self = *static_cast<Task*>(context);
        self.run();
        PostMessageW(self.window, self.message, self.number, 0);
        return 0;
    }
};

enum class Screen : u8 { Start, Working, Ready, Problem, Question };

// Everything in the window that can be clicked or read, apart from the table.
enum Action : int {
    kNothing,
    kOldFile, kNewFile, kSwap, kKey,
    kFilter, // plus the Filter
    kMainColumns = kFilter + 8, kAllColumns,
    kSearch, kExport, kOptions,
    kFindBack, kFindNext, kFindAll, kFindClose,
    kNotes,
    kStrip, // plus the number of the button
    kStripClose = kStrip + 3,
    kPanel, // plus the number of the button
    kPanelToggle = kPanel + 8,
    kMap,
    kLastAction = kMap,
    // Only to be read.
    kTitleText, kDetailText, kStripText, kFindText, kFootText,
    kNoteText, // plus the number of the note
    // What the buttons of the strip and of the panel do, apart from the ones above.
    kIgnoreZeros = 1000, kIgnoreSpaces, kAddToKey, kShowSkipped, kStopExport, kOpenExport,
    kCancel, kRetry, kRestart, kOpenOld, kOpenNew, kOldHeader, kNewHeader, kAnswer,
};

struct Area {
    RECT r;
    int action;
};

class Window {
public:
    int run(HINSTANCE instance, int count, wchar_t** values);

    // For the screen readers.
    HWND handle() const { return window_; }
    TableView& table() { return table_; }
    u32 area_count() const { return area_count_; }
    const Area& area(u32 i) const { return areas_[i]; }
    int focus() const { return focus_; }
    bool is_chosen(int action) const; // of a group
    static bool is_group(int action) { return (action >= kFilter && action < kSearch) || action == kPanelToggle; }
    static bool is_button(int action) { return action > kNothing && action <= kLastAction; }
    void label(int action, Text* out) const;
    void press(int action); // as if it were clicked
    void set_focus_to(int action);
    int action_at(int x, int y) const;

private:
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wide, LPARAM low);
    static DWORD WINAPI work(void* context);
    LRESULT handle_message(UINT message, WPARAM wide, LPARAM low);
    bool handle_key(const MSG& m); // before the window that has the focus
    int loop();

    // Comparisons
    void begin(bool load);
    void cancel();
    void finished(Work* work);
    void show_problem();
    void panel_button(std::string_view name, int does);
    void restart(); // with other files
    void set_file(int which, const wchar_t* path);
    void dropped(HDROP drop);
    void compare_if_both();
    void answer(u32 option);
    void ask();
    bool busy(); // a file is being written

    // Actions
    void act(int action, int y);
    void choose_file(int which);
    void file_menu(int which, int from);
    void header_menu(int which, int from);
    void key_menu(int from, bool only_more);
    void options_menu(int from);
    void cell_menu(int x, int y);
    void set_key(u32 pair, bool more);
    int show_menu(HMENU menu, int from) const; // under an area
    void copy(TableView::Copy what);
    void export_file();
    void export_to(const wchar_t* path);
    void exported();
    void set_filter(Filter filter);
    void set_all_columns(bool all);
    void open_search();
    void close_search();
    void start_search();
    void stop_search();
    void searched();
    void find(int way);
    void no_memory();
    void say(std::string_view text); // in the strip, until it is closed
    void announce(std::string_view text) const;
    void tab(bool back);
    void update_title();
    void set_texts(); // in another language
    void save_settings();

    // Drawing
    void restyle(bool other_size);
    void place();
    void redraw();
    void paint(HDC to);
    void paint_start();
    void paint_files();
    void paint_answer();
    void paint_find();
    void paint_strip();
    void paint_panel(int top, int bottom);
    void paint_notes(int top, int bottom);
    void paint_foot();
    void paint_map();
    void find_marks(int height);
    bool button(const RECT& r, int action); // true if the mouse is over it
    int button_width(std::string_view name, std::string_view key) const;
    int text_button(int x, int middle, int action, std::string_view name, std::string_view key, bool framed);
    void close_button(int right, int middle, int action);
    void add_area(const RECT& r, int action);
    void arrow_down(int x, int y);
    // Centered. Returns its height.
    int paragraph(Font font, int x, int y, int width, std::string_view s, COLORREF color, bool draw);
    void panel_texts(Message* title, Message* detail) const;
    bool can_search_more() const;

    struct Strip {
        Text text;
        struct {
            std::string_view name;
            int does;
        } buttons[3];
        u32 count = 0;
        u32 kind = 0; // a bit of dismissed_
    };
    static constexpr u32 kSaid = 1, kFewMatches = 2, kSkippedRows = 4, kOtherKey = 8, kSameFile = 16;
    bool strip(Strip* out) const;

    int px(int dip) const { return fonts_.px(dip); }
    std::string_view file_name(int which) const { return { names_[which].data(), names_[which].size() }; }
    bool table_shown() const { return screen_ == Screen::Ready && !notes_open_ && table_.count() != 0; }

    HWND window_ = nullptr;
    HWND edit_ = nullptr, edit_label_ = nullptr;
    HWND last_focus_ = nullptr; // before going to another program
    HFONT edit_font_ = nullptr;
    HBRUSH edit_brush_ = nullptr;
    Settings settings_;
    Arguments arguments_;
    Fonts fonts_;
    Theme theme_ = {};
    Canvas canvas_;
    TableView table_;
    Screen screen_ = Screen::Start;

    Choice choice_; // for the next time that the files are read
    Array<char> names_[2];
    Document* document_ = nullptr;
    Work* work_ = nullptr;
    u32 numbers_ = 0;
    u32 percent_ = 0;
    bool waiting_ = false; // for a moment before saying that it is working
    ULONGLONG panel_since_ = 0; // when its buttons became other ones
    double took_ = 0;
    Notes notes_;
    bool notes_open_ = false;

    // The screens that explain or ask something.
    Status status_ = Status::Ok;
    Message problem_; // of the command line
    Message title_, detail_;
    Text panel_names_[8];
    int panel_does_[8] = {};
    u32 panel_count_ = 0;
    u32 question_ = 0;
    u8 options_[8] = {}; // Point or order of each button
    bool for_all_ = true;
    u32 others_ = 0; // questions like this one that follow

    Task<Search>* search_ = nullptr;
    bool searching_ = false, search_open_ = false;
    Task<Export>* export_ = nullptr;
    Array<wchar_t> export_path_;
    Text said_;
    bool can_open_ = false; // the strip offers the exported file
    u32 dismissed_ = 0;

    Area areas_[80];
    u32 area_count_ = 0;
    int hot_ = kNothing, focus_ = kNothing;
    bool show_focus_ = false; // it is being used with the keyboard
    bool chrome_dirty_ = true;
    SIZE drawn_ = {}; // what the canvas has
    int strip_does_[3] = {};
    RECT map_ = {};
    int panel_top_ = 0;
    u8 marks_[3][16384]; // for each kind of change, how wide is each line of the map
    int marks_height_ = 0;  // 0: they have to be found again
    RECT client_ = {};

#ifdef LDD_MEASURE // only in the program that measures and takes pictures, see measure.cpp
public:
    struct Extra {
        u32 dpi = 0;
        int width = 0, height = 0;
        int theme = -1, language = -1;
        int filter = 0;
        u32 row = kNone;
        bool all_columns = false, notes = false;
        const wchar_t* find = nullptr;
        const wchar_t* measure = nullptr;
        const wchar_t* startup = nullptr;
    } extra;
    static int take_extra(int count, wchar_t** values, Extra* out); // returns how many are left

private:
    void extra_ready();
    void extra_painted();
    void measure();
    bool painted_ = false;
#endif
};

} // namespace ldd
