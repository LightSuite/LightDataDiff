#include "canvas.h"

#include <dwrite_2.h>

#include "../core/text.h"

namespace ldd {

// The glyphs of European alphabets and of the usual signs are found once. The rest needs a layout.
static constexpr u32 kLetters = 0x530, kSigns = 0x2000, kSignCount = 0x300;
static constexpr u32 kGlyphs = kLetters + kSignCount;
static constexpr u32 kMostChars = 512; // of a text in one line
static constexpr u32 kEllipsis = 0x2026;

namespace {

struct FontData {
    HFONT gdi = nullptr;
    IDWriteFontFace* face = nullptr;
    IDWriteTextFormat* format = nullptr;
    float size = 0;
    int drop = 0;
    IDWriteRenderingParams* params = nullptr;
    u16 glyphs[kGlyphs];
    float widths[kGlyphs];
};

struct Style {
    int size;
    int weight;
};

} // namespace

static constexpr Style kStyles[] = { { 14, 400 }, { 14, 600 }, { 12, 400 }, { 12, 600 }, { 26, 600 }, { 22, 600 } };

static FontData g_fonts[static_cast<size_t>(Font::Count)];
static IDWriteFactory* g_factory;
static IDWriteGdiInterop* g_interop;
static IDWriteRenderingParams* g_params[2]; // for small and for large text
static IDWriteFontFace* g_faces[2]; // regular and semibold

static void forget_shaped();

static FontData& data(Font font)
{
    return g_fonts[static_cast<size_t>(font)];
}

static u32 slot(u32 c)
{
    return c < kLetters ? c : c - kSigns < kSignCount ? c - kSigns + kLetters : kGlyphs;
}

static u32 next_shown(const char*& p, const char* end)
{
    const u32 c = next_char(p, end);
    return c < 0x20 || (c >= 0x7F && c < 0xA0) ? ' ' : c;
}

// ---- Fonts ----

bool Fonts::has_directwrite() const
{
    return g_factory != nullptr;
}

static bool load_face(IDWriteFontCollection* fonts, u32 family_at, DWRITE_FONT_WEIGHT weight, IDWriteFontFace** face)
{
    IDWriteFontFamily* family = nullptr;
    IDWriteFont* font = nullptr;
    const bool ok = SUCCEEDED(fonts->GetFontFamily(family_at, &family)) &&
                    SUCCEEDED(family->GetFirstMatchingFont(weight, DWRITE_FONT_STRETCH_NORMAL,
                                                           DWRITE_FONT_STYLE_NORMAL, &font)) &&
                    SUCCEEDED(font->CreateFontFace(face));
    if (font)
        font->Release();
    if (family)
        family->Release();
    return ok;
}

template <class T>
static void release(T** object)
{
    if (*object)
        (*object)->Release();
    *object = nullptr;
}

// From 20 pixels Windows also smooths the text from top to bottom, and that takes four times longer: with
// a scale of 150 % the table would not reach 60 frames per second. It is only for the large text.
static bool load_params(IDWriteFactory* factory)
{
    IDWriteRenderingParams* const& p = g_params[1];
    return SUCCEEDED(factory->CreateRenderingParams(&g_params[1])) &&
           SUCCEEDED(factory->CreateCustomRenderingParams(p->GetGamma(), p->GetEnhancedContrast(), p->GetClearTypeLevel(),
                                                          p->GetPixelGeometry(), DWRITE_RENDERING_MODE_NATURAL, &g_params[0]));
}

bool Fonts::load_directwrite()
{
    if (g_factory)
        return true;
    const HMODULE module = LoadLibraryExW(L"dwrite.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module)
        return false;
    using Create = HRESULT(WINAPI*)(DWRITE_FACTORY_TYPE, REFIID, IUnknown**);
    const auto create = reinterpret_cast<Create>(reinterpret_cast<void*>(GetProcAddress(module, "DWriteCreateFactory")));
    IDWriteFactory* factory = nullptr;
    if (!create || FAILED(create(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                 reinterpret_cast<IUnknown**>(&factory))))
        return false;
    IDWriteFontCollection* fonts = nullptr;
    UINT32 at = 0;
    BOOL exists = FALSE;
    const bool ok = SUCCEEDED(factory->GetGdiInterop(&g_interop)) &&
                    load_params(factory) &&
                    SUCCEEDED(factory->GetSystemFontCollection(&fonts)) &&
                    SUCCEEDED(fonts->FindFamilyName(L"Segoe UI", &at, &exists)) && exists &&
                    load_face(fonts, at, DWRITE_FONT_WEIGHT_NORMAL, &g_faces[0]) &&
                    load_face(fonts, at, DWRITE_FONT_WEIGHT_SEMI_BOLD, &g_faces[1]);
    if (fonts)
        fonts->Release();
    if (!ok) {
        for (int i = 0; i < 2; i++) {
            release(&g_faces[i]);
            release(&g_params[i]);
        }
        release(&g_interop);
        release(&factory);
        return false;
    }
    g_factory = factory;
    set_dpi(dpi_);
    return true;
}

static void find_glyphs(FontData* f)
{
    static UINT32 chars[kGlyphs];
    static DWRITE_GLYPH_METRICS metrics[kGlyphs];
    for (u32 i = 0; i < kGlyphs; i++)
        chars[i] = i < kLetters ? i : i - kLetters + kSigns;
    DWRITE_FONT_METRICS font;
    f->face->GetMetrics(&font);
    if (FAILED(f->face->GetGlyphIndices(chars, kGlyphs, f->glyphs)) ||
        FAILED(f->face->GetDesignGlyphMetrics(f->glyphs, kGlyphs, metrics, FALSE)))
        memset(f->glyphs, 0, sizeof(f->glyphs));
    const float scale = f->size / font.designUnitsPerEm;
    for (u32 i = 0; i < kGlyphs; i++) {
        f->widths[i] = static_cast<float>(metrics[i].advanceWidth) * scale;
        const u32 c = chars[i];
        // Marks over other letters, and signs that are not seen or change the direction of the text.
        if (c == 0xAD || (c >= 0x300 && c < 0x370) || (c >= 0x483 && c < 0x48A) || (c >= 0x200B && c < 0x2010) ||
            (c >= 0x2028 && c < 0x202F) || (c >= 0x2060 && c < 0x2070))
            f->glyphs[i] = 0;
    }
}

void Fonts::set_dpi(u32 dpi)
{
    dpi_ = dpi;
    forget_shaped();
    for (size_t i = 0; i < static_cast<size_t>(Font::Count); i++) {
        FontData& f = g_fonts[i];
        const int size = px(kStyles[i].size);
        f.size = static_cast<float>(size);
        f.drop = MulDiv(size, 35, 100);
        if (f.gdi)
            DeleteObject(f.gdi);
        f.gdi = nullptr;
        if (f.format)
            f.format->Release();
        f.format = nullptr;
        if (g_factory) {
            f.face = g_faces[kStyles[i].weight > 500];
            f.params = g_params[kStyles[i].size > 20];
            find_glyphs(&f);
        } else {
            f.gdi = CreateFontW(-size, 0, 0, 0, kStyles[i].weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                                CLEARTYPE_NATURAL_QUALITY, 0, L"Segoe UI");
        }
    }
}

int text_drop(Font font)
{
    return data(font).drop;
}

// ---- Text that needs a layout: other alphabets, marks, emoji ----

namespace {
struct Run {
    IDWriteFontFace* face;
    float size, x, y;
    u16 first, count;
    u8 level; // odd: from right to left
};

// A text ready to be drawn: its letters in their places. A layout takes ten times more memory.
struct Shaped {
    const FontData* font; // null if it is empty
    u32 size;
    bool cut; // it was longer than `text`
    float whole; // its width when nothing limits it
    float room, width; // the limit it was made for, and its width with it
    int above, below; // what its ink takes from the base line
    IDWriteTextLayout* layout; // only if the letters do not fit here
    float start, top; // of the layout, from the base line
    u32 runs, letters;
    Run run[12];
    u16 glyphs[96];
    float advances[96];
    DWRITE_GLYPH_OFFSET offsets[96];
    char text[kMostChars];
};

class LayoutRenderer final : public IDWriteTextRenderer {
public:
    Shaped* keep = nullptr; // where the letters are kept, or null to draw them
    bool full = false;
    IDWriteBitmapRenderTarget* target = nullptr;
    IDWriteRenderingParams* params = nullptr;
    COLORREF color = 0;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override
    {
        const bool known = id == __uuidof(IUnknown) || id == __uuidof(IDWritePixelSnapping) ||
                           id == __uuidof(IDWriteTextRenderer);
        *out = known ? this : nullptr;
        return known ? S_OK : E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE IsPixelSnappingDisabled(void*, BOOL* out) override
    {
        *out = FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetCurrentTransform(void*, DWRITE_MATRIX* out) override
    {
        *out = { 1, 0, 0, 1, 0, 0 };
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPixelsPerDip(void*, FLOAT* out) override
    {
        *out = 1;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawGlyphRun(void*, FLOAT x, FLOAT y, DWRITE_MEASURING_MODE mode, const DWRITE_GLYPH_RUN* run,
                                           const DWRITE_GLYPH_RUN_DESCRIPTION*, IUnknown*) override
    {
        if (!keep)
            return target->DrawGlyphRun(x, y, mode, run, params, color, nullptr);
        Shaped& t = *keep;
        const u32 n = run->glyphCount;
        if (full || t.runs == ARRAYSIZE(t.run) || n > ARRAYSIZE(t.glyphs) - t.letters || run->isSideways) {
            full = true;
            return S_OK;
        }
        t.run[t.runs++] = { run->fontFace, run->fontEmSize, x, y, static_cast<u16>(t.letters), static_cast<u16>(n),
                            static_cast<u8>(run->bidiLevel) };
        run->fontFace->AddRef();
        memcpy(t.glyphs + t.letters, run->glyphIndices, n * sizeof(u16));
        memcpy(t.advances + t.letters, run->glyphAdvances, n * sizeof(float));
        if (run->glyphOffsets)
            memcpy(t.offsets + t.letters, run->glyphOffsets, n * sizeof(DWRITE_GLYPH_OFFSET));
        else
            memset(t.offsets + t.letters, 0, n * sizeof(DWRITE_GLYPH_OFFSET));
        t.letters += n;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawUnderline(void*, FLOAT, FLOAT, const DWRITE_UNDERLINE*, IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE DrawStrikethrough(void*, FLOAT, FLOAT, const DWRITE_STRIKETHROUGH*, IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE DrawInlineObject(void* context, FLOAT x, FLOAT y, IDWriteInlineObject* object, BOOL sideways,
                                               BOOL right_to_left, IUnknown* effect) override
    {
        return object->Draw(context, this, x, y, sideways, right_to_left, effect);
    }
};
}

static LayoutRenderer g_renderer;

namespace {
// One character, to ask Windows which font has it.
class OneCharacter final : public IDWriteTextAnalysisSource {
public:
    wchar_t c = 0;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override
    {
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE GetTextAtPosition(UINT32 at, const WCHAR** text, UINT32* size) override
    {
        *text = at ? nullptr : &c;
        *size = at ? 0 : 1;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetTextBeforePosition(UINT32 at, const WCHAR** text, UINT32* size) override
    {
        *text = at ? &c : nullptr;
        *size = at ? 1 : 0;
        return S_OK;
    }
    DWRITE_READING_DIRECTION STDMETHODCALLTYPE GetParagraphReadingDirection() override
    {
        return DWRITE_READING_DIRECTION_LEFT_TO_RIGHT;
    }
    HRESULT STDMETHODCALLTYPE GetLocaleName(UINT32, UINT32* size, const WCHAR** name) override
    {
        *size = 1;
        *name = L"";
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetNumberSubstitution(UINT32, UINT32* size, IDWriteNumberSubstitution** out) override
    {
        *size = 1;
        *out = nullptr;
        return S_OK;
    }
};
}

// The family that Windows uses for each letter that is not in Segoe UI. For most texts, finding it again
// takes longer than everything else.
static constexpr u8 kUnknown = 0, kUsual = 1, kLikePrevious = 2, kFirstFamily = 3, kMostFamilies = 32;
static wchar_t g_families[kMostFamilies][64];
static u8 g_family_count;
static u8 g_family_of[0x10000];

static u8 add_family(IDWriteFont* font)
{
    u8 found = kUsual;
    IDWriteFontFamily* family = nullptr;
    IDWriteLocalizedStrings* names = nullptr;
    wchar_t name[64];
    if (SUCCEEDED(font->GetFontFamily(&family)) && SUCCEEDED(family->GetFamilyNames(&names)) &&
        SUCCEEDED(names->GetString(0, name, 64)) && wcscmp(name, L"Segoe UI") != 0) {
        u8 i = 0;
        while (i < g_family_count && wcscmp(name, g_families[i]) != 0)
            i++;
        if (i == g_family_count && i < kMostFamilies)
            memcpy(g_families[g_family_count++], name, sizeof(name));
        if (i < g_family_count)
            found = static_cast<u8>(kFirstFamily + i);
    }
    release(&names);
    release(&family);
    return found;
}

static u8 find_family(wchar_t c)
{
    WORD type = 0;
    GetStringTypeW(CT_CTYPE3, &c, 1, &type);
    if (c == ' ' || c == 0xA0 || (type & C3_NONSPACING) || (c >= 0x200B && c < 0x2010) || (c >= 0xFE00 && c < 0xFE10))
        return kLikePrevious;
    // Of some signs there is also an emoji: what follows them decides, and only Windows sees it.
    if ((c >= 0xD800 && c < 0xE000) || (c >= 0x2000 && c < 0x2C00))
        return kUsual;
    const UINT32 whole = c;
    UINT16 glyph = 0;
    if (FAILED(g_faces[0]->GetGlyphIndices(&whole, 1, &glyph)) || glyph)
        return kUsual;
    static IDWriteFontFallback* fallback;
    if (!fallback) {
        IDWriteFactory2* factory = nullptr;
        if (SUCCEEDED(g_factory->QueryInterface(&factory)))
            factory->GetSystemFontFallback(&fallback);
        release(&factory);
        if (!fallback)
            return kUsual;
    }
    OneCharacter text;
    text.c = c;
    UINT32 size = 0;
    IDWriteFont* font = nullptr;
    FLOAT scale = 1;
    u8 found = kUsual;
    if (SUCCEEDED(fallback->MapCharacters(&text, 0, 1, nullptr, L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                          DWRITE_FONT_STRETCH_NORMAL, &size, &font, &scale)) &&
        font && scale == 1)
        found = add_family(font);
    release(&font);
    return found;
}

static void set_families(IDWriteTextLayout* layout, const wchar_t* text, int n)
{
    u8 family = kUsual;
    int from = 0;
    for (int i = 0; i <= n; i++) {
        u8 now = kUsual;
        if (i < n && (text[i] == 0xDB40 || (i && text[i - 1] == 0xDB40))) { // a variant of the letter before it
            now = family;
        } else if (i < n) {
            u8& known = g_family_of[text[i]];
            if (known == kUnknown)
                known = find_family(text[i]);
            now = known == kLikePrevious ? family : known;
        }
        if (now == family)
            continue;
        if (family >= kFirstFamily)
            layout->SetFontFamilyName(g_families[family - kFirstFamily],
                                      { static_cast<UINT32>(from), static_cast<UINT32>(i - from) });
        family = now;
        from = i;
    }
}

// The texts in view are drawn many times, and those of a changed cell are measured before.
static constexpr u32 kShaped = 1024;
static constexpr float kNoLimit = 1 << 16; // with more, the place of each letter is not exact
static constexpr int kMostInk = 1 << 20;
static Array<Shaped> g_shaped;
static Shaped g_only; // if there is no memory for more

static void forget(Shaped* t)
{
    for (u32 i = 0; i < t->runs; i++)
        t->run[i].face->Release();
    t->runs = t->letters = 0;
    release(&t->layout);
    t->font = nullptr;
}

static void forget_shaped()
{
    forget(&g_only);
    for (size_t i = 0; i < g_shaped.size(); i++)
        forget(&g_shaped[i]);
}

static bool make_format(FontData* f)
{
    if (f->format)
        return true;
    const DWRITE_FONT_WEIGHT weight = f->face == g_faces[1] ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL;
    if (FAILED(g_factory->CreateTextFormat(L"Segoe UI", nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                                           DWRITE_FONT_STRETCH_NORMAL, f->size, L"", &f->format)))
        return false;
    IDWriteInlineObject* sign = nullptr;
    const DWRITE_TRIMMING trimming = { DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
    if (SUCCEEDED(g_factory->CreateEllipsisTrimmingSign(f->format, &sign))) {
        f->format->SetTrimming(&trimming, sign);
        sign->Release();
    }
    f->format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    return true;
}

// Places the letters of `t`, whose text is already there.
static bool place(FontData* f, float room, Shaped* t)
{
    wchar_t wide[kMostChars];
    int n = MultiByteToWideChar(CP_UTF8, 0, t->text, static_cast<int>(t->size), wide, kMostChars);
    for (int i = 0; i < n; i++) {
        const wchar_t c = wide[i];
        if (c < ' ' || (c >= 0x7F && c < 0xA0) || c == 0x2028 || c == 0x2029) // always a single line
            wide[i] = ' ';
        else if ((c >= 0x202A && c < 0x202F) || (c >= 0x2066 && c < 0x206A)) // 321 would be read as 123
            wide[i] = 0xFFFD;
    }
    if (t->cut)
        wide[n++] = kEllipsis;
    const float height = f->size * 2;
    if (!make_format(f) ||
        FAILED(g_factory->CreateTextLayout(wide, static_cast<UINT32>(n), f->format, kNoLimit, height, &t->layout)))
        return false;
    set_families(t->layout, wide, n);
    DWRITE_TEXT_METRICS metrics = {};
    t->layout->GetMetrics(&metrics);
    t->whole = metrics.widthIncludingTrailingWhitespace;
    t->room = kNoLimit;
    if (t->whole > room) {
        t->room = room;
        t->layout->SetMaxWidth(room);
        t->layout->GetMetrics(&metrics);
    }
    t->width = metrics.widthIncludingTrailingWhitespace;
    DWRITE_LINE_METRICS line = {};
    line.baseline = f->size;
    UINT32 lines = 0;
    t->layout->GetLineMetrics(&line, 1, &lines);
    DWRITE_OVERHANG_METRICS ink;
    t->above = t->below = kMostInk;
    if (SUCCEEDED(t->layout->GetOverhangMetrics(&ink))) {
        t->above = static_cast<int>(line.baseline + ink.top) + 2;
        t->below = static_cast<int>(height + ink.bottom - line.baseline) + 2;
    }
    g_renderer.keep = t;
    g_renderer.full = false;
    // Even a text that is read from right to left starts where the others do.
    const bool drawn = SUCCEEDED(t->layout->Draw(nullptr, &g_renderer, -metrics.left, -line.baseline));
    g_renderer.keep = nullptr;
    if (drawn && !g_renderer.full)
        release(&t->layout);
    t->start = -metrics.left;
    t->top = -line.baseline;
    t->font = f;
    return drawn;
}

// Null without memory. It lives until the next call. Only what is drawn depends on the room.
static const Shaped* shape(FontData* f, std::string_view s, int room, bool to_draw)
{
    // Never cuts a character in two.
    size_t size = s.size() < kMostChars ? s.size() : kMostChars - 1;
    while (size < s.size() && size && (s[size] & 0xC0) == 0x80)
        size--;
    const bool cut = size < s.size();
    u32 hash = 2166136261u ^ static_cast<u32>(f - g_fonts);
    for (size_t i = 0; i < size; i++)
        hash = (hash ^ static_cast<u8>(s[i])) * 16777619u;
    const bool many = g_shaped.size() || (g_shaped.init(kShaped) && g_shaped.resize(kShaped));
    Shaped& t = many ? g_shaped[(hash ^ hash >> 16) % kShaped] : g_only;
    const float limit = static_cast<float>(room);
    if (t.font == f && t.size == size && t.cut == cut && memcmp(t.text, s.data(), size) == 0 &&
        (!to_draw || t.room == (t.whole > limit ? limit : kNoLimit)))
        return &t;
    forget(&t);
    t.size = static_cast<u32>(size);
    t.cut = cut;
    memcpy(t.text, s.data(), size);
    if (place(f, limit, &t))
        return &t;
    forget(&t);
    return nullptr;
}

static void draw_shaped(const Shaped& t, IDWriteBitmapRenderTarget* target, int x, int y, COLORREF color)
{
    const float left = static_cast<float>(x), base = static_cast<float>(y);
    if (t.layout) {
        g_renderer.target = target;
        g_renderer.params = t.font->params;
        g_renderer.color = color;
        t.layout->Draw(nullptr, &g_renderer, left + t.start, base + t.top);
        return;
    }
    for (u32 i = 0; i < t.runs; i++) {
        const Run& r = t.run[i];
        const DWRITE_GLYPH_RUN run = { r.face, r.size, r.count, t.glyphs + r.first, t.advances + r.first,
                                       t.offsets + r.first, FALSE, r.level };
        target->DrawGlyphRun(left + r.x, base + r.y, DWRITE_MEASURING_MODE_NATURAL, &run, t.font->params, color, nullptr);
    }
}

static int whole_pixels(float width, int most)
{
    int whole = static_cast<int>(width);
    whole += static_cast<float>(whole) < width;
    return whole < most ? whole : most;
}

static IDWriteBitmapRenderTarget* g_piece; // where a text is drawn to cut what is left over
static int g_piece_width, g_piece_height;

static bool make_piece(int width, int height)
{
    if (width <= g_piece_width && height <= g_piece_height)
        return true;
    width = width > g_piece_width ? width : g_piece_width;
    height = height > g_piece_height ? height : g_piece_height;
    g_piece_width = g_piece_height = 0;
    if (g_piece ? FAILED(g_piece->Resize(static_cast<UINT32>(width), static_cast<UINT32>(height)))
                : FAILED(g_interop->CreateBitmapRenderTarget(nullptr, static_cast<UINT32>(width),
                                                             static_cast<UINT32>(height), &g_piece)))
        return false;
    g_piece->SetPixelsPerDip(1);
    g_piece_width = width;
    g_piece_height = height;
    return true;
}

// ---- Text ----

namespace {
struct Line {
    u16 glyphs[kMostChars + 1];
    float advances[kMostChars + 1];
    u32 count = 0;
    float width = 0;
    bool needs_layout = false;
};
}

static void set_line(const FontData& f, std::string_view s, float room, Line* out)
{
    const char* p = s.data();
    const char* const end = p + s.size();
    while (p < end) {
        const u32 at = slot(next_shown(p, end));
        if (at == kGlyphs || !f.glyphs[at]) {
            out->needs_layout = true;
            return;
        }
        if (out->count == kMostChars || out->width + f.widths[at] > room) {
            const u32 sign = slot(kEllipsis);
            while (out->count && out->width + f.widths[sign] > room)
                out->width -= out->advances[--out->count];
            if (f.widths[sign] <= room) {
                out->glyphs[out->count] = f.glyphs[sign];
                out->advances[out->count++] = f.widths[sign];
                out->width += f.widths[sign];
            }
            return;
        }
        out->glyphs[out->count] = f.glyphs[at];
        out->advances[out->count++] = f.widths[at];
        out->width += f.widths[at];
    }
}

static int gdi_width(HDC dc, const FontData& f, const wchar_t* wide, int n)
{
    SIZE size = {};
    SelectObject(dc, f.gdi);
    GetTextExtentPoint32W(dc, wide, n, &size);
    return size.cx;
}

int text_width(Font font, std::string_view s, int most)
{
    FontData& f = data(font);
    if (!g_factory) {
        static const HDC dc = CreateCompatibleDC(nullptr);
        wchar_t wide[kMostChars];
        const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), wide, kMostChars);
        const int width = gdi_width(dc, f, wide, n);
        return width < most ? width : most;
    }
    float width = 0;
    const char* p = s.data();
    const char* const end = p + s.size();
    while (p < end && width < static_cast<float>(most)) {
        const u32 at = slot(next_shown(p, end));
        if (at == kGlyphs || !f.glyphs[at]) {
            const Shaped* const t = shape(&f, s, most, false);
            return t ? whole_pixels(t->whole, most) : 0;
        }
        width += f.widths[at];
    }
    return whole_pixels(width, most);
}

bool Canvas::resize(int width, int height)
{
    if (width == width_ && height == height_ && dc_ && (target_ || !g_factory))
        return true;
    width_ = height_ = 0;
    if (!make(width, height))
        return false;
    width_ = width;
    height_ = height;
    return true;
}

bool Canvas::make(int width, int height)
{
    if (g_factory) {
        if (target_)
            return SUCCEEDED(target_->Resize(static_cast<UINT32>(width), static_cast<UINT32>(height)));
        if (bitmap_) {
            DeleteDC(dc_);
            DeleteObject(bitmap_);
            bitmap_ = nullptr;
        }
        dc_ = nullptr;
        if (FAILED(g_interop->CreateBitmapRenderTarget(nullptr, static_cast<UINT32>(width), static_cast<UINT32>(height), &target_)))
            return false;
        target_->SetPixelsPerDip(1);
        dc_ = target_->GetMemoryDC();
        return true;
    }
    if (!dc_)
        dc_ = CreateCompatibleDC(nullptr);
    BITMAPINFO info = {};
    info.bmiHeader = { sizeof(info.bmiHeader), width, -height, 1, 32, BI_RGB, 0, 0, 0, 0, 0 };
    void* bits;
    const HBITMAP made = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!made)
        return false;
    SelectObject(dc_, made);
    if (bitmap_)
        DeleteObject(bitmap_);
    bitmap_ = made;
    SetBkMode(dc_, TRANSPARENT);
    SetTextAlign(dc_, TA_BASELINE);
    return true;
}

void Canvas::fill(const RECT& area, COLORREF color)
{
    if (area.left >= area.right || area.top >= area.bottom)
        return;
    SetBkColor(dc_, color);
    ExtTextOutW(dc_, 0, 0, ETO_OPAQUE, &area, nullptr, 0, nullptr);
}

void Canvas::frame(const RECT& r, int thickness, COLORREF color)
{
    fill({ r.left, r.top, r.right, r.top + thickness }, color);
    fill({ r.left, r.bottom - thickness, r.right, r.bottom }, color);
    fill({ r.left, r.top, r.left + thickness, r.bottom }, color);
    fill({ r.right - thickness, r.top, r.right, r.bottom }, color);
}

int Canvas::text(Font font, int x, int y, std::string_view s, COLORREF color, int room)
{
    if (s.empty() || room <= 0)
        return 0;
    FontData& f = data(font);
    if (!target_) {
        wchar_t wide[kMostChars];
        const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), wide, kMostChars);
        const int width = gdi_width(dc_, f, wide, n);
        SetTextColor(dc_, color);
        ExtTextOutW(dc_, x, y, 0, nullptr, wide, static_cast<UINT>(n), nullptr);
        return width;
    }
    Line line;
    set_line(f, s, static_cast<float>(room), &line);
    if (line.needs_layout) {
        const Shaped* const t = shape(&f, s, room, true);
        if (!t)
            return 0;
        const int width = whole_pixels(t->width, room), height = clip_bottom_ - clip_top_;
        const int left = x > 2 ? x - 2 : 0, right = room < width_ - x ? x + room : width_;
        if (left >= right)
            return width;
        const bool fits = height <= 0 || (t->above <= y - clip_top_ && t->below <= clip_bottom_ - y);
        if (fits || !make_piece(right - left, height)) {
            draw_shaped(*t, target_, x, y, color);
            return width;
        }
        const HDC piece = g_piece->GetMemoryDC();
        BitBlt(piece, 0, 0, right - left, height, dc_, left, clip_top_, SRCCOPY);
        draw_shaped(*t, g_piece, x - left, y - clip_top_, color);
        BitBlt(dc_, left, clip_top_, right - left, height, piece, 0, 0, SRCCOPY);
        return width;
    }
    if (!line.count)
        return 0;

    const DWRITE_GLYPH_RUN run = { f.face, f.size, line.count, line.glyphs, line.advances, nullptr, FALSE, 0 };
    target_->DrawGlyphRun(static_cast<float>(x), static_cast<float>(y), DWRITE_MEASURING_MODE_NATURAL, &run, f.params, color, nullptr);
    return whole_pixels(line.width, room);
}

} // namespace ldd
