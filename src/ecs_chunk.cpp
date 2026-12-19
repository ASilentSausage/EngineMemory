#include "engine/memory/ecs_chunk.hpp"

#include <algorithm>
#include <cstring>
#include <stdexcept>

#include "engine/memory/object_header.hpp"

namespace engine::memory {

namespace {

struct LayoutResult {
    std::vector<std::size_t> offsets;
    std::size_t total = 0;
};

LayoutResult tryLayout(std::span<const ComponentDesc> components,
                       std::size_t capacity, std::size_t entitySize) {
    LayoutResult result;
    result.offsets.resize(components.size());
    std::size_t offset = capacity * entitySize;
    for (std::size_t i = 0; i < components.size(); ++i) {
        const std::size_t align = components[i].alignment == 0
                                      ? alignof(std::max_align_t)
                                      : components[i].alignment;
        offset = alignUp(offset, align);
        result.offsets[i] = offset;
        offset += capacity * components[i].size;
    }
    result.total = offset;
    return result;
}

} // namespace

EcsLayout buildEcsLayout(std::span<const ComponentDesc> components,
                         std::size_t chunkBytes,
                         std::size_t entitySize) {
    EcsLayout layout;
    layout.entitySize = entitySize;
    layout.entityOffset = 0;

    std::size_t sumPerEntity = entitySize;
    for (const auto& c : components) {
        sumPerEntity += c.size;
    }
    if (sumPerEntity == 0 || chunkBytes == 0) {
        return layout;
    }

    // Binary search the maximum entity capacity that fits in chunkBytes.
    std::size_t lo = 0;
    std::size_t hi = chunkBytes / sumPerEntity;
    while (lo < hi) {
        const std::size_t mid = lo + (hi - lo + 1) / 2;
        const auto candidate = tryLayout(components, mid, entitySize);
        if (candidate.total <= chunkBytes) {
            lo = mid;
        } else {
            hi = mid - 1;
        }
    }

    layout.capacity = lo;
    layout.bytesPerEntity = sumPerEntity;
    const auto finalLayout = tryLayout(components, lo, entitySize);
    layout.componentOffsets = finalLayout.offsets;
    layout.requiredChunkBytes = finalLayout.total;
    return layout;
}

EcsChunk::EcsChunk(LargePoolSystem& pool,
                   std::span<const ComponentDesc> components,
                   std::size_t chunkBytes, std::size_t entitySize)
    : pool_(&pool) {
    // Allocate a chunk of the requested class/size; LargePoolSystem adds its
    // own header so request enough bytes to cover header + requested payload.
    handle_ = pool.allocateChunk(chunkBytes, 64, ChunkKind::Ecs);
    chunkBytes_ = handle_.size;
    layout_ = buildEcsLayout(components, chunkBytes_, entitySize);
    if (layout_.capacity == 0) {
        pool.freeChunk(handle_);
        handle_ = {};
        throw std::invalid_argument("EcsChunk: chunk too small for components");
    }
}

EcsChunk::~EcsChunk() {
    if (pool_ != nullptr && handle_) {
        pool_->freeChunk(handle_);
    }
}

EcsChunk::EcsChunk(EcsChunk&& other) noexcept
    : pool_(other.pool_),
      handle_(other.handle_),
      layout_(std::move(other.layout_)),
      chunkBytes_(other.chunkBytes_),
      count_(other.count_) {
    other.pool_ = nullptr;
    other.handle_ = {};
    other.count_ = 0;
}

EcsChunk& EcsChunk::operator=(EcsChunk&& other) noexcept {
    if (this != &other) {
        if (pool_ != nullptr && handle_) {
            pool_->freeChunk(handle_);
        }
        pool_ = other.pool_;
        handle_ = other.handle_;
        layout_ = std::move(other.layout_);
        chunkBytes_ = other.chunkBytes_;
        count_ = other.count_;
        other.pool_ = nullptr;
        other.handle_ = {};
        other.count_ = 0;
    }
    return *this;
}

void* EcsChunk::push() noexcept {
    if (full()) {
        return nullptr;
    }
    auto* entity = entities().data() + count_;
    *entity = static_cast<std::uint32_t>(count_);
    ++count_;
    return entity;
}

void EcsChunk::pop() noexcept {
    if (count_ > 0) {
        --count_;
    }
}

void EcsChunk::clear() noexcept {
    count_ = 0;
}

std::span<std::uint32_t> EcsChunk::entities() noexcept {
    auto* base = static_cast<std::byte*>(handle_.data) + layout_.entityOffset;
    return {reinterpret_cast<std::uint32_t*>(base), layout_.capacity};
}

} // namespace engine::memory
