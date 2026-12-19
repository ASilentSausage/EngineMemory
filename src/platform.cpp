#include "engine/memory/platform.hpp"

#include <cassert>
#include <cstdint>
#include <cstdlib>

#if defined(_WIN32)
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace engine::memory::platform {

void* allocAligned(std::size_t size, std::size_t alignment) noexcept {
    if (size == 0) {
        size = 1;
    }
    if (alignment == 0) {
        alignment = alignof(std::max_align_t);
    }
#if defined(_WIN32)
    // VirtualAlloc returns memory aligned to 64 KiB (allocation granularity)
    // and zero-initialized. For larger alignments we over-allocate and align.
    const std::size_t granularity = 64 * 1024;
    if (alignment <= granularity) {
        const std::size_t rounded = (size + granularity - 1) / granularity * granularity;
        return VirtualAlloc(nullptr, rounded, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    }
    const std::size_t extra = alignment - granularity;
    const std::size_t total = size + extra;
    const std::size_t rounded = (total + granularity - 1) / granularity * granularity;
    void* raw = VirtualAlloc(nullptr, rounded, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (raw == nullptr) {
        return nullptr;
    }
    const auto rawAddr = reinterpret_cast<std::uintptr_t>(raw);
    const auto alignedAddr = (rawAddr + alignment - 1) / alignment * alignment;
    return reinterpret_cast<void*>(alignedAddr);
#else
    void* ptr = nullptr;
    const std::size_t rounded = (size + alignment - 1) / alignment * alignment;
    if (posix_memalign(&ptr, alignment < sizeof(void*) ? sizeof(void*) : alignment,
                       rounded) != 0) {
        return nullptr;
    }
    return ptr;
#endif
}

void freeAligned(void* ptr, std::size_t size) noexcept {
    (void)size;
    if (ptr == nullptr) {
        return;
    }
#if defined(_WIN32)
    // VirtualFree requires the base address returned by VirtualAlloc. For
    // alignments > 64 KiB we over-allocated; callers that use such alignments
    // must keep the raw base. Our pools always request >= 64 KiB granularity
    // so the returned pointer is the VirtualAlloc base for small alignments.
    // For over-aligned allocations we search downward by allocation granularity
    // to recover the base (VirtualQuery could also be used).
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(ptr, &mbi, sizeof(mbi)) != 0) {
        VirtualFree(mbi.AllocationBase, 0, MEM_RELEASE);
    }
#else
    std::free(ptr);
#endif
}

std::size_t pageSize() noexcept {
#if defined(_WIN32)
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    return si.dwPageSize;
#else
    const long n = sysconf(_SC_PAGESIZE);
    return n > 0 ? static_cast<std::size_t>(n) : 4096;
#endif
}

} // namespace engine::memory::platform
