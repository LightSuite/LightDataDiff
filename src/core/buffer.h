#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>
#include <utility>

#ifdef __SANITIZE_ADDRESS__ // only in "build.bat asan"
extern "C" void __asan_poison_memory_region(const volatile void* at, size_t size);
extern "C" void __asan_unpoison_memory_region(const volatile void* at, size_t size);
#endif

namespace ldd {

using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using u64 = uint64_t;

// Given by the platform. The tests use their own to simulate failures.
void* mem_reserve(size_t bytes); // only addresses, no memory; nullptr if it fails
bool mem_commit(void* at, size_t bytes);
void mem_release(void* at);

// The memory of an Array, in bytes. Apart so that its code exists only once.
class Memory {
public:
    bool reserve(size_t bytes); // releases what it had
    bool commit(size_t bytes);  // at least these, from the start
    void release();
    void swap(Memory& other);

    char* data = nullptr;
    size_t committed = 0;
    size_t reserved = 0;
};

// Array for whatever grows with the file. It never moves its items, and every step that
// needs memory says if it failed.
template <class T>
class Array {
    static_assert(std::is_trivially_copyable_v<T>, "items are never constructed or destroyed");

public:
    Array() = default;
    Array(const Array&) = delete;
    Array& operator=(const Array&) = delete;
    Array(Array&& other) noexcept { swap(other); }
    Array& operator=(Array&& other) noexcept
    {
        release();
        swap(other);
        return *this;
    }
    ~Array() { memory_.release(); }

    // Must be called before use, with the most items it will ever hold.
    bool init(size_t max_items)
    {
        size_ = capacity_ = 0;
        return max_items <= SIZE_MAX / 2 / sizeof(T) && memory_.reserve(max_items * sizeof(T));
    }

    void release()
    {
        size_ = capacity_ = 0;
        memory_.release();
    }

    // Items above the largest size so far are zero.
    bool resize(size_t n)
    {
        if (n > capacity_ && !grow(n))
            return false;
        allow(n);
        size_ = n;
        return true;
    }

    bool push(const T& item)
    {
        if (size_ == capacity_ && !grow(size_ + 1))
            return false;
        allow(size_ + 1);
        data()[size_++] = item;
        return true;
    }

    bool append(const T* items, size_t n)
    {
        const size_t at = size_;
        if (n > SIZE_MAX - at || !resize(at + n))
            return false;
        if (n)
            memcpy(data() + at, items, n * sizeof(T));
        return true;
    }

    void clear() { size_ = 0; }
    void pop() { size_--; }

    T* data() { return reinterpret_cast<T*>(memory_.data); }
    const T* data() const { return reinterpret_cast<const T*>(memory_.data); }
    size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }
    T& operator[](size_t i) { return data()[checked(i)]; }
    const T& operator[](size_t i) const { return data()[checked(i)]; }
    T* begin() { return data(); }
    T* end() { return data() + size_; }
    const T* begin() const { return data(); }
    const T* end() const { return data() + size_; }

private:
    size_t checked(size_t i) const
    {
#ifdef LDD_CHECK_BOUNDS // only in the tests
        if (i >= size_)
            __debugbreak();
#endif
        return i;
    }

    // Tells the sanitizer that only the first n items can be used.
    void allow([[maybe_unused]] size_t n)
    {
#ifdef __SANITIZE_ADDRESS__
        const size_t from = (n < size_ ? n : size_) * sizeof(T) & ~size_t(7);
        if (n < size_)
            __asan_poison_memory_region(memory_.data + from, size_ * sizeof(T) - from);
        __asan_unpoison_memory_region(memory_.data + from, n * sizeof(T) - from);
#endif
    }

    void swap(Array& other)
    {
        memory_.swap(other.memory_);
        std::swap(size_, other.size_);
        std::swap(capacity_, other.capacity_);
    }

    bool grow(size_t n)
    {
        if (n > memory_.reserved / sizeof(T) || !memory_.commit(n * sizeof(T)))
            return false;
        capacity_ = memory_.committed / sizeof(T);
        return true;
    }

    Memory memory_;
    size_t size_ = 0;
    size_t capacity_ = 0; // items
};

enum class Status : u8 {
    Ok,
    NoMemory,
    Cancelled,
    ReadFailed,
    WriteFailed,
    Empty,
    FileTooBig,
    TooManyRows,
    TooManyColumns,
    NoHeaderRow,    // the header row asked for does not exist
    NoCommonColumn,
    NeedsAnswer,    // see Comparison::ask

    // Only in workbooks.
    Damaged,        // or not a workbook
    ContentTooBig,  // once decompressed
    TextTooBig,     // of the cells of a sheet
    TooManyFiles,
    TooManyLevels,
    BadXmlEncoding, // only UTF-8 is read
    BinaryWorkbook, // .xlsb
    NoSheet,        // without a sheet with cells
    SheetNotFound,  // the sheet asked for does not exist
};

// Lets a long task stop. Asked once per block or every few thousand rows.
struct Job {
    bool (*cancelled)(void* context) = nullptr;
    void* context = nullptr;

    bool stop() const { return cancelled && cancelled(context); }
};

} // namespace ldd
