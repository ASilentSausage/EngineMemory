#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "engine/memory/config.hpp"

namespace engine::memory {

inline constexpr std::uint8_t kObjFlagFinalizing = 1u << 0;
inline constexpr std::uint8_t kObjFlagTraced = 1u << 1;

// Every small-pool block starts with this 16-byte header. The user payload
// follows immediately at offset 16 and therefore keeps 16-byte alignment.
//
// Layout:
//   [0..7]   destroy function pointer (type-erased destructor)
//   [8..11]  atomic reference count
//   [12..13] bin index
//   [14]     generation (mirror / debug)
//   [15]     flags
struct alignas(16) ObjectHeader {
    void (*destroy)(void*) noexcept;
    std::atomic<std::uint32_t> refCount;
    std::uint16_t binIndex;
    std::uint8_t generation;
    std::uint8_t flags;
};

static_assert(sizeof(ObjectHeader) == 16);
static_assert(alignof(ObjectHeader) == 16);
static_assert(alignof(ObjectHeader) == kObjectHeaderSize);

inline ObjectHeader* headerOf(void* payload) noexcept {
    return reinterpret_cast<ObjectHeader*>(static_cast<std::byte*>(payload) -
                                          kObjectHeaderSize);
}

inline const ObjectHeader* headerOf(const void* payload) noexcept {
    return reinterpret_cast<const ObjectHeader*>(
        static_cast<const std::byte*>(payload) - kObjectHeaderSize);
}

inline void* blockOfPayload(void* payload) noexcept {
    return static_cast<std::byte*>(payload) - kObjectHeaderSize;
}

// Intrusive free-list node stored directly inside an unused block.
struct FreeNode {
    FreeNode* next;
};

static_assert(sizeof(FreeNode) <= kObjectHeaderSize);

} // namespace engine::memory
