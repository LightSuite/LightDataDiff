// Only in build\test\window.exe: the same window, with more options to measure it and to take pictures.
//
//   --dpi <n>  --size <w>x<h> (pixels)  --theme light|dark  --language es|en  --all-columns  --notes
//   --filter changes|changed|added|removed|all|skipped  --row <n>  --find <text>
//   --measure <file>  --startup <file>

#include <cstdio>
#include <cstdlib>

#include "window.h"

#include <psapi.h>

namespace ldd {

int Window::take_extra(int count, wchar_t** values, Extra* out)
{
    int left = 0;
    for (int i = 0; i < count; i++) {
        const auto is = [&](const wchar_t* name) { return !wcscmp(values[i], name) && i + 1 < count; };
        if (is(L"--dpi")) {
            out->dpi = static_cast<u32>(_wtoi(values[++i]));
        } else if (is(L"--size")) {
            const wchar_t* const by = wcschr(values[++i], L'x');
            out->width = _wtoi(values[i]);
            out->height = by ? _wtoi(by + 1) : 800;
        } else if (is(L"--theme")) {
            out->theme = !wcscmp(values[++i], L"dark");
        } else if (is(L"--language")) {
            out->language = !wcscmp(values[++i], L"en");
        } else if (is(L"--filter")) {
            static const wchar_t* const kNames[] = { L"changes", L"changed", L"added", L"removed", L"all", L"skipped" };
            i++;
            for (int k = 0; k < 6; k++) {
                if (!wcscmp(values[i], kNames[k]))
                    out->filter = k;
            }
        } else if (is(L"--row")) {
            out->row = static_cast<u32>(_wtoi(values[++i]));
        } else if (is(L"--find")) {
            out->find = values[++i];
        } else if (is(L"--measure")) {
            out->measure = values[++i];
        } else if (is(L"--startup")) {
            out->startup = values[++i];
        } else if (!wcscmp(values[i], L"--all-columns")) {
            out->all_columns = true;
        } else if (!wcscmp(values[i], L"--notes")) {
            out->notes = true;
        } else {
            values[left++] = values[i];
        }
    }
    return left;
}

void Window::extra_ready()
{
    if (extra.filter)
        set_filter(static_cast<Filter>(extra.filter));
    if (extra.all_columns)
        set_all_columns(true);
    if (extra.row != kNone)
        table_.select(extra.row, 0);
    if (extra.notes)
        act(kNotes, 0);
    if (extra.find) {
        open_search();
        SetWindowTextW(edit_, extra.find);
    }
    if (extra.measure) {
        measure();
        DestroyWindow(window_);
    }
}

void Window::extra_painted()
{
    if (painted_ || !extra.startup)
        return;
    painted_ = true;
    FILETIME made, now, a, b, c;
    GdiFlush();
    GetSystemTimePreciseAsFileTime(&now);
    GetProcessTimes(GetCurrentProcess(), &made, &a, &b, &c);
    const auto ticks = [](const FILETIME& t) { return u64(t.dwHighDateTime) << 32 | t.dwLowDateTime; };
    FILE* f = _wfopen(extra.startup, L"a");
    if (f) {
        fprintf(f, "%.1f\n", static_cast<double>(ticks(now) - ticks(made)) / 10000);
        fclose(f);
    }
}

static int by_value(const void* a, const void* b)
{
    const double x = *static_cast<const double*>(a), y = *static_cast<const double*>(b);
    return x < y ? -1 : x > y;
}

void Window::measure()
{
    FILE* const f = _wfopen(extra.measure, L"ab");
    if (!f)
        return;
    SetWindowPos(window_, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    RECT r;
    GetClientRect(table_.window(), &r);
    RECT seen = {};
    const HDC dc = GetDC(table_.window());
    GetClipBox(dc, &seen); // the last copy is only of what is inside the screen
    ReleaseDC(table_.window(), dc);
    fprintf(f, "tabla %ld x %ld (en pantalla %ld x %ld), %u filas x %u columnas a la vista de %u, comparada en %.0f ms\n", r.right,
            r.bottom, seen.right - seen.left, seen.bottom - seen.top, static_cast<u32>(document_->rows.size()), table_.column_count(),
            static_cast<u32>(document_->shown.size()), took_);
    constexpr int kFrames = 300;
    static double times[kFrames];
    const auto draw = [&] {
        UpdateWindow(table_.window());
        UpdateWindow(window_);
        GdiFlush();
    };
    const auto run = [&](const char* name, Filter filter, auto move) {
        table_.set_filter(filter);
        draw();
        for (int i = 0; i < kFrames; i++) {
            const double from = now_ms();
            move(i);
            draw();
            times[i] = now_ms() - from;
            if (!(i % 20)) { // it must not look as if it hung
                MSG m;
                while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE))
                    DispatchMessageW(&m);
            }
        }
        qsort(times, kFrames, sizeof(double), by_value);
        fprintf(f, "  %-34s mediana %5.2f  p99 %5.2f  peor %5.2f ms\n", name, times[kFrames / 2], times[kFrames * 99 / 100],
                times[kFrames - 1]);
        fflush(f);
    };
    const u32 all = static_cast<u32>(document_->rows.size());
    run("rueda, 40 px por cuadro", Filter::All, [&](int) { table_.scroll_by(40, 0); });
    run("rueda, solo cambios", Filter::Changes, [&](int i) { table_.scroll_by(i % 200 < 100 ? 40 : -40, 0); });
    run("pagina completa", Filter::All, [&](int) { table_.scroll_by(r.bottom, 0); });
    run("arrastre por todo el archivo", Filter::All, [&](int i) { table_.scroll_to_row(static_cast<u32>(u64(i) * all / kFrames)); });
    run("arrastre, solo cambios", Filter::Changes, [&](int i) { table_.scroll_to_row(static_cast<u32>(u64(i) * table_.count() / kFrames)); });
    run("teclado, flecha abajo", Filter::All, [&](int) { table_.move_row(1); });
    // From one side to the other, always moving.
    int way = 40;
    const auto sideways = [&](int) {
        const int before = table_.left();
        table_.scroll_by(0, way);
        if (table_.left() == before)
            table_.scroll_by(0, way = -way);
    };
    const int before = table_.left();
    sideways(0);
    if (table_.left() != before) {
        run("horizontal, 40 px por cuadro", Filter::All, sideways);
        run("horizontal, solo cambios", Filter::Changes, sideways);
    } else {
        fprintf(f, "  horizontal: caben todas las columnas\n");
    }

    // The real pace on the screen: one step for each frame that Windows shows.
    table_.set_filter(Filter::All);
    wait_frame();
    double last = now_ms(), worst = 0;
    int late = 0, frames = 0;
    constexpr int kWaits = 61;
    for (int i = 0; i < kWaits; i++) {
        wait_frame();
        const double t = now_ms();
        times[i] = t - last;
        last = t;
    }
    qsort(times, kWaits, sizeof(double), by_value);
    const double usual = times[kWaits / 2]; // one pause does not change it
    const double start = last;
    for (; frames < 400; frames++) {
        table_.scroll_by(40, 0);
        UpdateWindow(table_.window());
        UpdateWindow(window_);
        wait_frame();
        const double t = now_ms();
        late += t - last > usual * 1.5;
        worst = t - last > worst ? t - last : worst;
        last = t;
    }
    fprintf(f, "  en pantalla: %.0f cuadros por segundo de %.0f, %d tarde de %d, peor %.1f ms\n", frames * 1000 / (last - start),
            1000 / usual, late, frames, worst);

    // With what they draw.
    run("cambiar de filtro", Filter::All, [&](int i) {
        table_.set_filter(i & 1 ? Filter::Changes : Filter::Changed);
        redraw();
    });
    run("F8", Filter::All, [&](int) { table_.next_change(1); });
    PROCESS_MEMORY_COUNTERS_EX memory = {};
    memory.cb = sizeof(memory);
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory));
    const double bytes = static_cast<double>(document_->old_side.size + document_->new_side.size);
    fprintf(f, "  memoria privada %.1f MB, pico %.1f MB, %.2f veces los archivos\n", static_cast<double>(memory.PrivateUsage) / 1e6,
            static_cast<double>(memory.PeakPagefileUsage) / 1e6, static_cast<double>(memory.PeakPagefileUsage) / bytes);
    fclose(f);
}

} // namespace ldd
