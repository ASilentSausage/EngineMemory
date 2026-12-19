#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

#include "engine/memory/config.hpp"

namespace engine::memory {

enum class ChunkKind : std::uint32_t {
    Raw = 0,
    Slab = 1,
    Ecs = 2,
};

// Opaque handle to a large-pool chunk. The handle does not own the chunk:
// the owning system (ECS world, resource loader, frame arena) must return it
// with LargePoolSystem::freeChunk().
struct LargeChunkHandle {
    void* data = nullptr;  // aligned usable memory
    void* internal = nullptr; // chunk header (used by LargePoolSystem)
    std::size_t size = 0; // usable bytes (capacity)
    std::uint32_t id = 0;
    ChunkKind kind = ChunkKind::Raw;

    explicit operator bool() const noexcept { return data != nullptr; }
};

struct LargePoolStats {
    std::uint64_t chunksAcquired = 0;
    std::uint64_t chunksReleased = 0;
    std::uint64_t chunksReused = 0;
    std::uint64_t liveChunks = 0;
    std::uint64_t liveBytes = 0;
    std::uint64_t osAllocations = 0;
    std::uint64_t slabSlotsAllocated = 0;
    std::uint64_t slabSlotsFreed = 0;
};

// Large pool for objects > 512 bytes.
//
//  * No reference counting; lifetime is owned by the caller.
//  * Chunks are 64K / 128K / 256K aligned continuous blocks; larger requests
//    get a dedicated chunk rounded up to 64 KiB.
//  * Free chunks are cached per size class; a class grows geometrically
//    (1, 2, 4, ... up to 8 chunks per refill batch) to avoid frequent OS calls.
//  * allocateChunk/freeChunk are thread-safe (per size-class mutex).
//  * allocateSlot/freeSlot/bumpAlloc operate on an exclusively owned chunk and
//    are lock-free.
class LargePoolSystem {
public:
    LargePoolSystem();
    ~LargePoolSystem();
    LargePoolSystem(const LargePoolSystem&) = delete;
    LargePoolSystem& operator=(const LargePoolSystem&) = delete;

    LargeChunkHandle allocateChunk(std::size_t minBytes,
                                   std::size_t alignment = 64,
                                   ChunkKind kind = ChunkKind::Raw);

    // Allocates a chunk pre-partitioned into equal slots of `slabObjectSize`.
    LargeChunkHandle allocateSlab(std::size_t slabObjectSize,
                                  std::size_t alignment = 16,
                                  std::size_t minSlots = 1,
                                  std::size_t preferredChunkBytes = 64 * 1024);

    void freeChunk(LargeChunkHandle handle) noexcept;

    // Slab operations. Return nullptr / no-op on invalid handles.
    void* allocateSlot(LargeChunkHandle handle) noexcept;
    void freeSlot(LargeChunkHandle handle, void* slot) noexcept;
    std::size_t slabFreeSlots(LargeChunkHandle handle) const noexcept;

    // Bump allocation from the usable area of a Raw/Ecs chunk.
    void* bumpAlloc(LargeChunkHandle handle, std::size_t bytes,
                    std::size_t alignment = 16) noexcept;
    void resetChunk(LargeChunkHandle handle) noexcept;

    std::size_t chunkCapacity(LargeChunkHandle handle) const noexcept;
    LargePoolStats stats() const noexcept;

    // Frees every chunk currently tracked (including allocated ones). Only
    // call when no external code still holds a chunk handle.
    void releaseAll() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace engine::memory
