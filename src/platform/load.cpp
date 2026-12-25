#include "load.h"

namespace ldd {

// Old workbooks and the ones with a password are the same kind of file, a small disk with folders.
static LoadError old_kind(InputFile* file, const char* head)
{
    static constexpr std::string_view kName("E\0n\0c\0r\0y\0p\0t\0e\0d\0P\0a\0c\0k\0a\0g\0e\0", 32);
    char folder[4096];
    u16 shift;
    u32 sector;
    memcpy(&shift, head + 30, sizeof(shift));
    memcpy(&sector, head + 48, sizeof(sector));
    const size_t n = file->peek((u64(sector) + 1) << (shift & 15), folder, sizeof(folder));
    return std::string_view(folder, n).find(kName) != std::string_view::npos ? LoadError::Protected
                                                                            : LoadError::OldWorkbook;
}

// Some programs give a web page the name of a workbook.
static bool is_web_page(const wchar_t* path, std::string_view head)
{
    const wchar_t* const dot = wcsrchr(path, L'.');
    if (!dot || _wcsnicmp(dot, L".xls", 4))
        return false;
    if (head.substr(0, 3) == "\xEF\xBB\xBF")
        head.remove_prefix(3);
    head = trim(head);
    return !head.empty() && head[0] == '<';
}

void Reading::stop()
{
    InterlockedExchange(&stopped_, 1);
    AcquireSRWLockExclusive(&lock_);
    for (const HANDLE thread : threads_) {
        if (thread)
            CancelSynchronousIo(thread); // a network that does not answer can take minutes
    }
    ReleaseSRWLockExclusive(&lock_);
}

u32 Reading::percent() const
{
    const LONG64 part = done, all = size;
    return all <= 0 ? 0 : part >= all ? 100 : static_cast<u32>(part * 100 / all);
}

void Reading::enter(int which)
{
    HANDLE thread = nullptr;
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &thread, THREAD_TERMINATE, FALSE, 0);
    AcquireSRWLockExclusive(&lock_);
    threads_[which] = thread;
    ReleaseSRWLockExclusive(&lock_);
}

void Reading::leave(int which)
{
    AcquireSRWLockExclusive(&lock_);
    if (threads_[which])
        CloseHandle(threads_[which]);
    threads_[which] = nullptr;
    ReleaseSRWLockExclusive(&lock_);
}

static void load(Side* side, const Job& job, Reading* reading)
{
    for (int attempt = 0;; attempt++) {
        InputFile file;
        if (!file.open(side->path)) {
            side->error = LoadError::CannotOpen;
            side->system_error = GetLastError();
            return;
        }
        char bytes[512] = {};
        const std::string_view head(bytes, file.peek(0, bytes, sizeof(bytes)));
        if (head.substr(0, 4) == "\xD0\xCF\x11\xE0") {
            side->error = old_kind(&file, bytes);
            return;
        }
        if (is_web_page(side->path, head)) {
            side->error = LoadError::WebPage;
            return;
        }
        side->size = file.source().size;
        if (reading) {
            file.counter = &reading->done;
            InterlockedExchangeAdd64(&reading->size, static_cast<LONG64>(side->size));
        }
        side->is_workbook = head.substr(0, 2) == "PK" && head.size() > 3 && head[2] < 8 && head[3] < 9;
        side->table = Table();
        if (side->is_workbook)
            side->status = load_xlsx(file.source(), { side->sheet, side->options.header }, job,
                                     &side->table, &side->sheets);
        else
            side->status = load_csv(file.source(), side->options, job, &side->table);
        side->system_error = GetLastError();
        // A program was saving it: what was read may be half of each version.
        if (!file.changed() || side->status == Status::Cancelled)
            break;
        if (attempt) {
            side->error = LoadError::KeepsChanging;
            return;
        }
        Sleep(200);
    }
    side->error = side->status == Status::Ok ? LoadError::None : LoadError::Reader;
}

namespace {
struct Task {
    Side* side;
    const Job* job;
    Reading* reading;
    int which;

    void run() const
    {
        if (reading)
            reading->enter(which);
        load(side, *job, reading);
        if (reading)
            reading->leave(which);
    }
};
}

static DWORD WINAPI load_thread(void* context)
{
    static_cast<const Task*>(context)->run();
    return 0;
}

void load_both(Side* old_side, Side* new_side, const Job& job, Reading* reading)
{
    Task task = { old_side, &job, reading, 0 };
    const HANDLE thread = CreateThread(nullptr, 0, load_thread, &task, 0, nullptr);
    if (!thread)
        task.run();
    Task{ new_side, &job, reading, 1 }.run();
    if (thread) {
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
    }
}

} // namespace ldd
