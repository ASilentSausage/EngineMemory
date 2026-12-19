#pragma once

#include <cstddef>

namespace engine::memory::platform {

// Allocates `size` bytes aligned to at least `alignment` (power of two).
// Memory is zero-initialized by the OS. Returns nullptr on failure.
void* allocAligned(std::size_t size, std::size_t alignment) noexcept;

// Frees memory returned by allocAligned. `size` is only used on platforms
// that need it (e.g. posix_memalign does not; VirtualFree needs 0).
void freeAligned(void* ptr, std::size_t size) noexcept;

std::size_t pageSize() noexcept;

} // namespace engine::memory::platform
