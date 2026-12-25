// bench.exe make <folder>                   writes pairs of files with known differences
// bench.exe run <old> <new> <key> [cold]    median of 7 comparisons, by stage, and the memory used

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>

#include "../core/compare.h"
#include "../platform/load.h"

using namespace ldd;

static double now()
{
    static LARGE_INTEGER frequency;
    LARGE_INTEGER t;
    if (!frequency.QuadPart)
        QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart) * 1000 / static_cast<double>(frequency.QuadPart);
}

// ---- Files ----

static u32 g_random;

static u32 random_below(u32 n)
{
    g_random = g_random * 1664525 + 1013904223;
    return static_cast<u32>(u64(g_random >> 4) * n >> 28);
}

// The same row always has the same data, in both files.
static void write_row(FILE* f, u32 id, bool changed)
{
    static const char* const kNames[] = { "Tornillo", "Tuerca", "Perno", "Golilla", "Clavo", "Broca" };
    g_random = id * 2654435761u + 12345;
    const u32 name = random_below(6), size = random_below(90), stock = random_below(900);
    const u32 price = random_below(90000), day = random_below(28), store = random_below(40);
    fprintf(f, "%07u;%s %u;%u,%02u;%u;2026-%02u-%02u;Bodega %u;%s;%u;%s;%u\r\n", id, kNames[name], size,
            price, random_below(100), changed ? stock + 1000 : stock, 1 + random_below(12), 1 + day, store,
            random_below(2) ? "Activo" : "Inactivo", random_below(5000), random_below(3) ? "CL" : "PE",
            random_below(100000));
}

// Of every 1000 rows: 5 changed, 2 removed and 2 added.
static bool make_pair(const char* folder, const char* name, u32 rows, bool shuffled)
{
    static const char kHeader[] = "sku;Producto;Precio;Stock;Fecha;Bodega;Estado;Ventas;Pais;Codigo\r\n";
    u32* const order = static_cast<u32*>(malloc(rows * sizeof(u32)));
    if (!order)
        return false;
    for (u32 i = 0; i < rows; i++)
        order[i] = i;
    g_random = 7;
    for (u32 i = rows - 1; shuffled && i; i--)
        std::swap(order[i], order[random_below(i + 1)]);
    for (int is_new = 0; is_new < 2; is_new++) {
        char path[MAX_PATH];
        snprintf(path, sizeof(path), "%s\\%s_%s.csv", folder, name, is_new ? "new" : "old");
        FILE* const f = fopen(path, "wb");
        if (!f)
            return false;
        setvbuf(f, nullptr, _IOFBF, 1 << 20);
        fputs(kHeader, f);
        for (u32 i = 0; i < rows; i++) {
            const u32 id = is_new ? order[i] : i;
            const u32 kind = id % 1000;
            if (!is_new || kind >= 12 || kind < 10)
                write_row(f, id, is_new && kind < 5);
            if (is_new && (kind == 20 || kind == 21))
                write_row(f, rows + id, false);
        }
        fclose(f);
    }
    free(order);
    return true;
}

// ---- Measures ----

// Opening a file without cache makes Windows forget what it had of it, if nobody else uses it.
static void forget(const wchar_t* path)
{
    const HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                    FILE_FLAG_NO_BUFFERING, nullptr);
    if (file != INVALID_HANDLE_VALUE)
        CloseHandle(file);
}

static double median(double* v, int n)
{
    std::sort(v, v + n);
    return v[n / 2];
}

static int run(const wchar_t* old_path, const wchar_t* new_path, const wchar_t* key, bool cold)
{
    constexpr int kTimes = 7;
    double load[kTimes], columns_ms[kTimes], comparing[kTimes], total[kTimes];
    PROCESS_MEMORY_COUNTERS_EX before = {}, after = {};
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&before), sizeof(before));
    char name[256];
    WideCharToMultiByte(CP_UTF8, 0, key, -1, name, sizeof(name), nullptr, nullptr);
    u64 bytes = 0;
    u32 rows = 0, equal = 0, changed = 0, added = 0, removed = 0;
    for (int i = 0; i < kTimes; i++) {
        if (cold) {
            forget(old_path);
            forget(new_path);
        }
        const Job job;
        Side a, b;
        Columns columns;
        Comparison result;
        a.path = old_path;
        b.path = new_path;
        const double t0 = now();
        load_both(&a, &b, job);
        const double t1 = now();
        if (a.error != LoadError::None || b.error != LoadError::None ||
            match_columns(a.table, b.table, job, &columns) != Status::Ok)
            return puts("cannot load"), 1;
        bool found = false;
        for (Pair& pair : columns.pairs)
            found |= pair.is_key = b.table.name(pair.new_column) == name;
        const double t2 = now();
        if (!found || compare(a.table, b.table, &columns, {}, job, &result) != Status::Ok)
            return puts("cannot compare"), 1;
        const double t3 = now();
        load[i] = t1 - t0;
        columns_ms[i] = t2 - t1;
        comparing[i] = t3 - t2;
        total[i] = t3 - t0;
        bytes = a.size + b.size;
        rows = result.new_rows;
        equal = result.equal, changed = result.changed, added = result.added, removed = result.removed;
    }
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&after), sizeof(after));
    const double peak = static_cast<double>(after.PeakPagefileUsage - before.PagefileUsage);
    double sorted[kTimes];
    memcpy(sorted, total, sizeof(total));
    const double middle = median(sorted, kTimes);
    printf("%u rows, %.1f MB, equal %u changed %u added %u removed %u\n", rows,
           static_cast<double>(bytes) / 1e6, equal, changed, added, removed);
    printf("  total %.1f ms (%.1f to %.1f) = load %.1f + columns %.1f + compare %.1f\n", middle, sorted[0],
           sorted[kTimes - 1], median(load, kTimes), median(columns_ms, kTimes), median(comparing, kTimes));
    printf("  peak private memory %.1f MB = %.2f times both files\n", peak / 1e6, peak / static_cast<double>(bytes));
    return 0;
}

int wmain(int count, wchar_t** arguments)
{
    if (count == 3 && !wcscmp(arguments[1], L"make")) {
        char folder[MAX_PATH];
        WideCharToMultiByte(CP_ACP, 0, arguments[2], -1, folder, sizeof(folder), nullptr, nullptr);
        return make_pair(folder, "100k", 100000, false) && make_pair(folder, "1m", 1000000, false) &&
                       make_pair(folder, "1m_shuffled", 1000000, true)
                   ? 0
                   : 1;
    }
    if (count >= 5 && !wcscmp(arguments[1], L"run"))
        return run(arguments[2], arguments[3], arguments[4], count > 5);
    puts("bench make <folder> | bench run <old> <new> <key> [cold]");
    return 2;
}
