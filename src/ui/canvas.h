#pragma once

#include <string_view>

#include <windows.h>

#include "../core/buffer.h"

struct IDWriteBitmapRenderTarget;

namespace ldd {

enum class Font : u8 { Body, Strong, Small, SmallStrong, Big, Title, Count };

// The fonts of the program, for one DPI. It draws with GDI until DirectWrite is needed: the first
// screen has to appear at once.
class Fonts {
public:
    bool load_directwrite();
    bool has_directwrite() const;
    void set_dpi(u32 dpi);
    int px(int dip) const { return MulDiv(dip, static_cast<int>(dpi_), 96); }

private:
    u32 dpi_ = 96;
};

// Where a window is drawn before it is shown. Coordinates in pixels.
class Canvas {
public:
    Canvas() = default;
    Canvas(const Canvas&) = delete;
    Canvas& operator=(const Canvas&) = delete;

    bool resize(int width, int height); // its content is lost
    HDC dc() const { return dc_; }
    // Until the next call no text is drawn outside these lines: some letters are taller than a row.
    void clip(int top, int bottom)
    {
        clip_top_ = top;
        clip_bottom_ = bottom;
    }

    void fill(const RECT& area, COLORREF color);
    void fill(int x, int y, int width, int height, COLORREF color)
    {
        fill({ x, y, x + width, y + height }, color);
    }
    void frame(const RECT& area, int thickness, COLORREF color);

    // `y` is the base line. If it does not fit in `room` it ends with "…". Returns its width.
    int text(Font font, int x, int y, std::string_view s, COLORREF color, int room = 1 << 20);

private:
    bool make(int width, int height);

    HDC dc_ = nullptr;
    HBITMAP bitmap_ = nullptr; // only with GDI
    IDWriteBitmapRenderTarget* target_ = nullptr;
    int width_ = 0, height_ = 0;
    int clip_top_ = 0, clip_bottom_ = 0;
};

// Width of a text, at most `most`.
int text_width(Font font, std::string_view s, int most = 1 << 20);
// From the middle of a line to its base line.
int text_drop(Font font);

} // namespace ldd
