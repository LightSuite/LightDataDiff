#include "files.h"

namespace ldd {

bool full_path(const wchar_t* path, Array<wchar_t>* out)
{
    constexpr DWORD kLongest = 32767;
    constexpr size_t kPrefix = 8;
    if (!out->init(kLongest + kPrefix + 32) || !out->resize(kLongest + kPrefix))
        return false;
    wchar_t* const at = out->data() + kPrefix;
    const DWORD n = GetFullPathNameW(path, kLongest, at, nullptr);
    if (!n || n >= kLongest) {
        if (n)
            SetLastError(ERROR_FILENAME_EXCED_RANGE);
        return false;
    }
    const bool network = at[0] == L'\\' && at[1] == L'\\';
    const bool special = network && (at[2] == L'?' || at[2] == L'.');
    const wchar_t* prefix = special || n < 240 ? L"" : network ? L"\\\\?\\UNC" : L"\\\\?\\";
    const size_t skip = network && *prefix ? 1 : 0; // \\server -> \\?\UNC\server
    const size_t size = wcslen(prefix);
    wmemcpy(out->data(), prefix, size);
    wmemmove(out->data() + size, at + skip, n + 1 - skip);
    return out->resize(size + n + 1 - skip);
}

bool to_utf8(const wchar_t* text, Array<char>* out)
{
    const size_t size = wcslen(text);
    if (!size)
        return true;
    if (size > 0x1000000)
        return false;
    const int n = WideCharToMultiByte(CP_UTF8, 0, text, static_cast<int>(size), nullptr, 0, nullptr,
                                      nullptr);
    const size_t at = out->size();
    return n > 0 && out->resize(at + static_cast<size_t>(n)) &&
           WideCharToMultiByte(CP_UTF8, 0, text, static_cast<int>(size), out->data() + at, n,
                               nullptr, nullptr) == n;
}

static bool file_information(const wchar_t* path, BY_HANDLE_FILE_INFORMATION* out)
{
    Array<wchar_t> full;
    if (!full_path(path, &full))
        return false;
    const HANDLE file =
        CreateFileW(full.data(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                    OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    const bool ok = GetFileInformationByHandle(file, out) != 0;
    CloseHandle(file);
    return ok;
}

bool same_file(const wchar_t* a, const wchar_t* b)
{
    BY_HANDLE_FILE_INFORMATION x, y;
    return file_information(a, &x) && file_information(b, &y) &&
           x.dwVolumeSerialNumber == y.dwVolumeSerialNumber && x.nFileIndexHigh == y.nFileIndexHigh &&
           x.nFileIndexLow == y.nFileIndexLow;
}

// ---- Input ----

bool InputFile::open(const wchar_t* path)
{
    close();
    Array<wchar_t> full;
    if (!full_path(path, &full))
        return false;
    file_ = CreateFileW(full.data(), GENERIC_READ,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                        OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file_ == INVALID_HANDLE_VALUE)
        return false;
    LARGE_INTEGER size;
    if (GetFileType(file_) != FILE_TYPE_DISK) {
        close();
        SetLastError(ERROR_INVALID_NAME); // a device such as CON
        return false;
    }
    if (!GetFileSizeEx(file_, &size) || !GetFileTime(file_, nullptr, nullptr, &time_)) {
        const DWORD error = GetLastError();
        close();
        SetLastError(error);
        return false;
    }
    size_ = left_ = static_cast<u64>(size.QuadPart);
    return true;
}

void InputFile::close()
{
    if (file_ != INVALID_HANDLE_VALUE)
        CloseHandle(file_);
    file_ = INVALID_HANDLE_VALUE;
}

Source InputFile::source()
{
    Source source;
    source.read = read;
    source.context = this;
    source.size = size_;
    return source;
}

long long InputFile::read(void* context, void* to, size_t size)
{
    InputFile& self = *static_cast<InputFile*>(context);
    constexpr size_t kMost = size_t(16) << 20;
    if (size > kMost)
        size = kMost;
    if (size > self.left_)
        size = static_cast<size_t>(self.left_);
    DWORD done = 0;
    if (!ReadFile(self.file_, to, static_cast<DWORD>(size), &done, nullptr))
        return -1;
    self.left_ -= done;
    if (self.counter)
        InterlockedExchangeAdd64(self.counter, done);
    return done;
}

size_t InputFile::peek(u64 from, char* out, size_t size)
{
    LARGE_INTEGER start = {}, at;
    at.QuadPart = static_cast<LONGLONG>(from);
    DWORD done = 0;
    if (from >= size_ || !SetFilePointerEx(file_, at, nullptr, FILE_BEGIN) ||
        !ReadFile(file_, out, static_cast<DWORD>(size), &done, nullptr))
        done = 0;
    SetFilePointerEx(file_, start, nullptr, FILE_BEGIN);
    return done;
}

bool InputFile::changed() const
{
    LARGE_INTEGER size;
    FILETIME time;
    return !GetFileSizeEx(file_, &size) || !GetFileTime(file_, nullptr, nullptr, &time) ||
           static_cast<u64>(size.QuadPart) != size_ || CompareFileTime(&time, &time_) != 0;
}

// ---- Output ----

bool OutputFile::create(const wchar_t* path)
{
    discard();
    if (!full_path(path, &path_) || !full_path(path, &temporary_))
        return false;
    wchar_t suffix[] = L".tmp00000000";
    constexpr size_t kSize = sizeof(suffix) / sizeof(suffix[0]);
    temporary_.pop();
    const size_t at = temporary_.size();
    if (!temporary_.resize(at + kSize))
        return false;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    DWORD id = now.LowPart ^ GetCurrentProcessId() << 16;
    for (int attempt = 0; attempt < 100; attempt++, id++) { // never opens a file that exists
        for (size_t i = 0; i < 8; i++)
            suffix[4 + i] = L"0123456789abcdef"[id >> 4 * i & 15];
        wmemcpy(temporary_.data() + at, suffix, kSize);
        file_ = CreateFileW(temporary_.data(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file_ != INVALID_HANDLE_VALUE || GetLastError() != ERROR_FILE_EXISTS)
            break;
    }
    return file_ != INVALID_HANDLE_VALUE;
}

Sink OutputFile::sink()
{
    Sink sink;
    sink.write = write;
    sink.context = this;
    return sink;
}

bool OutputFile::write(void* context, const char* data, size_t size)
{
    DWORD done = 0;
    return WriteFile(static_cast<OutputFile*>(context)->file_, data, static_cast<DWORD>(size), &done,
                     nullptr) &&
           done == size;
}

bool OutputFile::commit()
{
    if (file_ == INVALID_HANDLE_VALUE)
        return false;
    const bool closed = CloseHandle(file_) != 0;
    file_ = INVALID_HANDLE_VALUE;
    if (closed && MoveFileExW(temporary_.data(), path_.data(),
                              MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return true;
    const DWORD error = GetLastError();
    DeleteFileW(temporary_.data());
    SetLastError(error);
    return false;
}

void OutputFile::discard()
{
    if (file_ == INVALID_HANDLE_VALUE)
        return;
    CloseHandle(file_);
    file_ = INVALID_HANDLE_VALUE;
    DeleteFileW(temporary_.data());
}

} // namespace ldd
