#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "engine/memory/large_pool.hpp"

namespace engine::memory {

struct ComponentDesc {
    std::size_t size;
    std::size_t alignment;
};

// Result of building a SoA layout inside a chunk.
struct EcsLayout {
    std::vector<std::size_t> componentOffsets;
    std::size_t entityOffset = 0;
    std::size_t entitySize = 4; // 4-byte entity index
    std::size_t capacity = 0;   // number of entities that fit in chunkBytes
    std::size_t bytesPerEntity = 0;
    std::size_t requiredChunkBytes = 0;
};

// Computes SoA offsets for a chunk of `chunkBytes`.
EcsLayout buildEcsLayout(std::span<const ComponentDesc> components,
                         std::size_t chunkBytes,
                         std::size_t entitySize = 4);

// Convenience owner of a single SoA ECS chunk allocated from LargePoolSystem.
// Components are laid out contiguously: [entities][component 0][component 1]...
class EcsChunk {
public:
    EcsChunk(LargePoolSystem& pool, std::span<const ComponentDesc> components,
             std::size_t chunkBytes = 64 * 1024, std::size_t entitySize = 4);
    ~EcsChunk();
    EcsChunk(const EcsChunk&) = delete;
    EcsChunk& operator=(const EcsChunk&) = delete;
    EcsChunk(EcsChunk&&) noexcept;
    EcsChunk& operator=(EcsChunk&&) noexcept;

    std::size_t capacity() const noexcept { return layout_.capacity; }
    std::size_t size() const noexcept { return count_; }
    bool full() const noexcept { return count_ >= layout_.capacity; }

    void* push() noexcept;
    void pop() noexcept;
    void clear() noexcept;

    template <class T>
    std::span<T> component(std::size_t index) noexcept {
        auto* base = static_cast<std::byte*>(handle_.data) +
                     layout_.componentOffsets[index];
        return {reinterpret_cast<T*>(base), count_};
    }

    template <class T>
    std::span<const T> component(std::size_t index) const noexcept {
        const auto* base = static_cast<const std::byte*>(handle_.data) +
                           layout_.componentOffsets[index];
        return {reinterpret_cast<const T*>(base), count_};
    }

    std::span<std::uint32_t> entities() noexcept;
    const EcsLayout& layout() const noexcept { return layout_; }
    LargeChunkHandle handle() const noexcept { return handle_; }
    std::size_t chunkBytes() const noexcept { return chunkBytes_; }

private:
    LargePoolSystem* pool_ = nullptr;
    LargeChunkHandle handle_;
    EcsLayout layout_;
    std::size_t chunkBytes_ = 0;
    std::size_t count_ = 0;
};

} // namespace engine::memory
