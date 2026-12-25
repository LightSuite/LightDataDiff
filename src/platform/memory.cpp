#include <new>

#include <windows.h>

#include "../core/buffer.h"

namespace ldd {

void* mem_reserve(size_t bytes)
{
    return VirtualAlloc(nullptr, bytes, MEM_RESERVE, PAGE_READWRITE);
}

bool mem_commit(void* at, size_t bytes)
{
    return VirtualAlloc(at, bytes, MEM_COMMIT, PAGE_READWRITE) != nullptr;
}

void mem_release(void* at)
{
    VirtualFree(at, 0, MEM_RELEASE);
}

} // namespace ldd

// The ones of the library bring all of its exceptions, which are never used: 20 KB.
void* operator new(size_t size, const std::nothrow_t&) noexcept
{
    return HeapAlloc(GetProcessHeap(), 0, size);
}

void operator delete(void* at) noexcept
{
    if (at)
        HeapFree(GetProcessHeap(), 0, at);
}

void operator delete(void* at, size_t) noexcept
{
    operator delete(at);
}

void operator delete(void* at, const std::nothrow_t&) noexcept
{
    operator delete(at);
}
