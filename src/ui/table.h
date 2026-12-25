#pragma once

#include "canvas.h"
#include "search.h"
#include "theme.h"

namespace ldd {

constexpr UINT kTableMoved = WM_APP + 1;  // to the parent: it shows other rows
constexpr UINT kTableChosen = WM_APP + 2; // to the parent: another cell is chosen
constexpr UINT kTableObject = WM_APP + 3; // to the parent: the WM_GETOBJECT of the table

// The table of rows. It draws only what is visible, and when it moves only what appears.
class TableView {
public:
    bool create(HWND parent, HINSTANCE instance, const Fonts* fonts, const Theme* theme);
    HWND window() const { return window_; }

    // Without memory: show() leaves the table empty, and the other two leave it as it was.
    bool show(const Document* document, Filter filter); // measures the columns
    bool set_filter(Filter filter);
    Filter filter() const { return filter_; }
    bool set_all_columns(bool all);
    bool all_columns() const { return all_columns_; }
    void restyle(bool other_size); // another theme or DPI. The first row and column stay in their place
    void hold(); // keeps what it shows, without the document, until the next show()
    u32 column_count() const { return static_cast<u32>(columns_.size()); }

    // The first row and column in view. To keep them, put them back after changing the size of the window.
    struct Place {
        double row;
        u32 column;
        double part; // of the column that is out of view
    };
    Place where() const;
    void put(const Place& place);

    u32 count() const { return !document_ ? 0 : static_cast<u32>(filter_ == Filter::All ? document_->rows.size() : shown_.size()); }
    u32 position(u32 i) const { return filter_ == Filter::All ? i : shown_[i]; } // in Document::rows
    void visible(u32* first, u32* last) const; // positions
    int header_height() const { return fonts_->px(34); }

    void go_near(u32 position); // the row of the filter that is closest
    void go_near_change(u32 position);
    bool next_change(int step); // 1 or -1. False if there are no more
    void select(u32 row, u32 column) { move_to(row, column, true); }
    void select_all();
    u32 row() const { return row_; }
    u32 current_column() const { return column_; }
    u32 first_selected() const { return row_ < anchor_ ? row_ : anchor_; }
    u32 last_selected() const { return row_ < anchor_ ? anchor_ : row_; }
    u32 generation() const { return generation_; } // changes with the rows or the columns

    // The chosen cell or rows, as text for the clipboard. False without memory.
    enum class Copy : u8 { Cell, OldCell, Rows };
    bool copy(Copy what, Array<char>* out);
    bool has_old_value(); // the chosen cell changed

    // What a cell, a row or a column says, for a screen reader.
    RowState state(u32 row) const { return document_->state(document_->rows[position(row)]); }
    const ShownColumn& column(u32 i) const { return document_->shown[columns_[i]]; }
    std::string_view column_name(u32 i) const { return document_->name(column(i)); }
    void describe(u32 row, u32 column, Message* out);
    void describe_row(u32 row, Message* out) const;
    RECT cell_area(u32 row, u32 column) const; // in the window, also if it is out of view
    RECT header_area(u32 column) const;
    u32 row_at(int y) const;                   // kNone if there is none
    u32 column_at_point(int x) const;
    u32 first_column() const { return shapes_.size() > document_->key_columns ? column_at(left_) : 0; } // after the key
    void show_cell(u32 row, u32 column) { make_visible(row, column, false); }
    u32 first_row() const { return static_cast<u32>(top_ / row_height()); }
    u32 rows_in_view() const;
    bool cell_values(u32 row, u32 column, Value* old_value, Value* new_value); // until the next call
    u32 find_in_row(const Needle& needle, u32 row, u32 from, int way); // the column, or kNone

    const Document* document() const { return document_; }
    const Array<u32>* rows_of_filter() const { return filter_ == Filter::All ? nullptr : &shown_; }
    const Array<u32>& columns() const { return columns_; }

    // While the wheel moves it, the message loop calls step() for every frame.
    bool moving() const { return moving_; }
    void step(double ms);

    // For the measurements.
    void scroll_by(double dy, int dx);
    void scroll_to_row(u32 row);
    int left() const { return left_; }
    void move_row(int by) { move_to(row_ + static_cast<u32>(by), column_); }

private:
    struct Shape {
        int left, width;     // `left` from the first column that moves, or from the first of the key
        bool is_number;
        int new_width, percent_width; // the values of a column with changes line up
    };
    // Which columns of a changed row are the first and the last with a change.
    struct Span {
        u32 position = kNone, first = kNone, last = 0;
    };

    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wide, LPARAM low);
    LRESULT handle(UINT message, WPARAM wide, LPARAM low);

    int row_height() const { return fonts_->px(28); }
    int sign_width() const { return fonts_->px(8) + fonts_->px(8) / 2; } // of a title
    int body_height() const;
    double most_top() const;
    int most_left() const;
    bool list_columns(bool all);
    bool measure(u32 only); // kNone: all the columns
    void place_columns();
    void moved(); // the scroll bars, the parent and the window
    void set_scroll_bars();
    void set_top(double top, bool smooth);
    void set_left(int left);
    void move_to(u32 row, u32 column, bool in_the_middle = false, bool extend = false);
    void make_visible(u32 row, u32 column, bool in_the_middle);
    void touch(u32 row); // has to be drawn again

    void paint(HDC to);
    void update(int width, int height);
    void paint_header(int width);
    void paint_rows(int from, int to, int width); // pixels from the top of the body
    void paint_row(u32 i, int y, int width);
    void paint_cell(u32 column, RowState state, int x, int y);
    void paint_changed(const Shape& shape, const Value& a, const Value& b, const ShownColumn& column, int x, int y);
    void struck(Font font, int x, int y, std::string_view s, COLORREF color, int room);
    bool differs(u32 column); // in the row that was read last
    const Span& changed_span(u32 position); // the same
    u32 changed_column(u32 row); // the first one, or the current one if there are none
    u32 column_at(int x) const; // of the ones that move, from their start
    u32 edge_at(int x, int y) const; // the column whose width can be changed there

    HWND window_ = nullptr;
    const Fonts* fonts_ = nullptr;
    const Theme* theme_ = nullptr;
    const Document* document_ = nullptr;
    Filter filter_ = Filter::Changes;
    Array<u32> shown_;
    RowReader reader_;
    Array<u32> columns_;  // the ones that are shown, in Document::shown
    Array<Shape> shapes_; // of each one of them
    bool all_columns_ = false;
    Span spans_[256]; // of the last rows that were drawn
    Canvas canvas_;

    int gutter_ = 0, number_width_ = 0, fixed_ = 0, moving_width_ = 0;
    int placed_row_ = 1;          // height of a row when the columns were placed
    double top_ = 0, target_ = 0; // pixels
    int left_ = 0;
    bool moving_ = false;
    u32 row_ = 0, column_ = 0;
    u32 anchor_ = 0; // the other end of the chosen rows
    u32 generation_ = 0;
    bool held_ = false;

    // What the canvas has.
    bool dirty_ = true;
    int drawn_width_ = 0, drawn_height_ = 0, drawn_left_ = 0;
    long long drawn_top_ = 0;
    u32 touched_[2] = { kNone, kNone };

    u32 sized_ = kNone; // column whose width is being changed
    int sized_from_ = 0;
};

} // namespace ldd
