#include "buffer.h"

namespace ldd {

static constexpr size_t kPage = 4096;
static constexpr size_t kLargestStep = size_t(4) << 20;

static size_t round_up(size_t bytes) { return (bytes + kPage - 1) & ~(kPage - 1); }

bool Memory::reserve(size_t bytes)
{
    release();
    bytes = round_up(bytes ? bytes : 1);
    data = static_cast<char*>(mem_reserve(bytes));
    reserved = data ? bytes : 0;
    return data != nullptr;
}

// Grows by half to need few calls, but never far beyond what was asked.
bool Memory::commit(size_t bytes)
{
    size_t want = committed + (committed / 2 < kLargestStep ? committed / 2 : kLargestStep);
    want = round_up(want < bytes ? bytes : want);
    if (want > reserved)
        want = reserved;
    if (want < bytes || !mem_commit(data + committed, want - committed))
        return false;
#ifdef __SANITIZE_ADDRESS__
    __asan_poison_memory_region(data + committed, want - committed);
#endif
    committed = want;
    return true;
}

void Memory::release()
{
#ifdef __SANITIZE_ADDRESS__
    __asan_unpoison_memory_region(data, committed);
#endif
    if (data)
        mem_release(data);
    data = nullptr;
    committed = reserved = 0;
}

void Memory::swap(Memory& other)
{
    std::swap(data, other.data);
    std::swap(committed, other.committed);
    std::swap(reserved, other.reserved);
}

} // namespace ldd
