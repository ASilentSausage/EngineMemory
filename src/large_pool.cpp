#include "engine/memory/large_pool.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <stdexcept>
#include <cassert>
#include <limits>
#include <mutex>
#include <new>
#include <vector>

#include "engine/memory/object_header.hpp"
#include "engine/memory/platform.hpp"

namespace engine::memory {

namespace {

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324) // intentional 64-byte alignment padding
#endif
struct alignas(64) ChunkHeader {
    std::uint32_t magic = kChunkMagic;
    std::uint32_t kind = 0;
    std::uint32_t sizeClass = 0xFFFFFFFFu;
    std::uint32_t id = 0;
    std::uint32_t capacity = 0;
    std::uint32_t used = 0;      // bump bytes used or allocated slot count
    std::uint32_t freeSlots = 0; // slab only
    std::uint32_t slabSize = 0;
    void* freeList = nullptr; // slab free-list head
    void* rawBase = nullptr;
    std::size_t rawSize = 0; // chunk total bytes
    ChunkHeader* nextFree = nullptr;
    std::size_t dataOffset = 0;
    std::size_t dataBytes = 0;
};

static_assert(sizeof(ChunkHeader) <= 256);
static_assert(alignof(ChunkHeader) == 64);
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

constexpr std::size_t kStandaloneClass = std::numeric_limits<std::uint32_t>::max();

} // namespace

struct LargePoolSystem::Impl {
    struct Bucket {
        mutable std::mutex mutex;
        ChunkHeader* head = nullptr;
        std::size_t count = 0;
        std::size_t nextBatch = 1; // geometric growth: 1, 2, 4, 8
    };

    std::array<Bucket, kLargeChunkClassCount> buckets;

    mutable std::mutex allMutex;
    std::vector<void*> allAllocations;

    std::atomic<std::uint32_t> nextId{1};
    std::atomic<std::uint64_t> chunksAcquired{0};
    std::atomic<std::uint64_t> chunksReleased{0};
    std::atomic<std::uint64_t> chunksReused{0};
    std::atomic<std::uint64_t> liveChunks{0};
    std::atomic<std::uint64_t> liveBytes{0};
    std::atomic<std::uint64_t> osAllocations{0};
    std::atomic<std::uint64_t> slabSlotsAllocated{0};
    std::atomic<std::uint64_t> slabSlotsFreed{0};

    ~Impl() { releaseAll(); }

    static bool validHeader(const LargeChunkHandle& handle) noexcept {
        if (handle.internal == nullptr || handle.data == nullptr) {
            return false;
        }
        const auto* header = static_cast<const ChunkHeader*>(handle.internal);
        return header->magic == kChunkMagic && header->id == handle.id;
    }

    void trackAllocation(void* ptr) {
        std::lock_guard lock(allMutex);
        allAllocations.push_back(ptr);
    }

    void untrackAllocation(void* ptr) {
        std::lock_guard lock(allMutex);
        auto it = std::find(allAllocations.begin(), allAllocations.end(), ptr);
        if (it != allAllocations.end()) {
            allAllocations.erase(it);
        }
    }

    std::size_t chooseClass(std::size_t needed) const noexcept {
        for (std::size_t i = 0; i < kLargeChunkClassCount; ++i) {
            if (kLargeChunkSizes[i] >= needed) {
                return i;
            }
        }
        return kLargeChunkClassCount; // standalone
    }

    static void initializeHeader(ChunkHeader* header, void* base,
                                 std::size_t chunkBytes, ChunkKind kind,
                                 std::size_t alignment, std::size_t slabObjectSize,
                                 std::size_t sizeClass, std::uint32_t id) {
        const std::size_t effectiveAlign =
            alignment < alignof(std::max_align_t) ? alignof(std::max_align_t) : alignment;
        const std::size_t dataOffset =
            alignUp(sizeof(ChunkHeader), std::max<std::size_t>(effectiveAlign, 64));
        const std::size_t dataBytes =
            chunkBytes > dataOffset ? chunkBytes - dataOffset : 0;

        header->magic = kChunkMagic;
        header->kind = static_cast<std::uint32_t>(kind);
        header->sizeClass = static_cast<std::uint32_t>(sizeClass);
        header->id = id;
        header->rawBase = base;
        header->rawSize = chunkBytes;
        header->nextFree = nullptr;
        header->dataOffset = dataOffset;
        header->dataBytes = dataBytes;
        header->used = 0;
        header->freeList = nullptr;
        header->slabSize = 0;
        header->freeSlots = 0;

        if (kind == ChunkKind::Slab) {
            const std::size_t slotAlign =
                alignment < sizeof(void*) ? sizeof(void*) : alignment;
            const std::size_t slotSize =
                alignUp(std::max(slabObjectSize, sizeof(void*)), slotAlign);
            const std::size_t count = dataBytes / slotSize;
            header->slabSize = static_cast<std::uint32_t>(slotSize);
            header->capacity = static_cast<std::uint32_t>(count);
            header->freeSlots = static_cast<std::uint32_t>(count);
            auto* data = static_cast<std::byte*>(base) + dataOffset;
            void* freeHead = nullptr;
            for (std::size_t i = 0; i < count; ++i) {
                auto* node = reinterpret_cast<FreeNode*>(data + i * slotSize);
                node->next = static_cast<FreeNode*>(freeHead);
                freeHead = node;
            }
            header->freeList = freeHead;
        } else {
            header->capacity = static_cast<std::uint32_t>(dataBytes);
        }
    }

    LargeChunkHandle acquireChunk(std::size_t minBytes,
                                  std::size_t alignment,
                                  ChunkKind kind,
                                  std::size_t slabObjectSize = 0,
                                  std::size_t minSlots = 1,
                                  std::size_t targetChunkBytes = 0) {
        assert(isPowerOfTwo(alignment));
        if (!isPowerOfTwo(alignment)) {
            throw std::invalid_argument("LargePoolSystem: alignment must be power of two");
        }

        // Compute required minimum bytes including worst-case header padding.
        const std::size_t dataOffsetMin =
            alignUp(sizeof(ChunkHeader), std::max<std::size_t>(alignment, 64));
        std::size_t needed = dataOffsetMin + minBytes;
        std::size_t slotSize = 0;
        if (kind == ChunkKind::Slab) {
            const std::size_t slotAlign =
                alignment < sizeof(void*) ? sizeof(void*) : alignment;
            slotSize = alignUp(std::max(slabObjectSize, sizeof(void*)), slotAlign);
            needed = dataOffsetMin + slotSize * minSlots;
        }
        if (targetChunkBytes > needed) {
            needed = targetChunkBytes;
        }
        if (needed > std::numeric_limits<std::size_t>::max() - kLargeChunkAlignment) {
            throw std::bad_alloc();
        }

        std::size_t classIdx = chooseClass(needed);
        std::size_t chunkBytes = 0;
        if (classIdx < kLargeChunkClassCount) {
            chunkBytes = kLargeChunkSizes[classIdx];
        } else {
            chunkBytes = alignUp(needed, kLargeChunkAlignment);
        }

        const std::size_t allocAlign =
            std::max(alignment, kLargeChunkAlignment);

        ChunkHeader* header = nullptr;
        if (classIdx < kLargeChunkClassCount) {
            auto& bucket = buckets[classIdx];
            std::lock_guard lock(bucket.mutex);
            if (bucket.head != nullptr) {
                header = bucket.head;
                bucket.head = header->nextFree;
                bucket.count--;
                chunksReused.fetch_add(1, std::memory_order_relaxed);
            } else {
                // Geometric prefetch: allocate a batch of chunks per class.
                const std::size_t batch = std::min<std::size_t>(bucket.nextBatch, 8);
                bucket.nextBatch = std::min<std::size_t>(batch * 2, 8);

                ChunkHeader* firstNew = nullptr;
                for (std::size_t i = 0; i < batch; ++i) {
                    void* base = platform::allocAligned(chunkBytes, allocAlign);
                    if (base == nullptr) {
                        if (firstNew == nullptr) {
                            throw std::bad_alloc();
                        }
                        break;
                    }
                    trackAllocation(base);
                    osAllocations.fetch_add(1, std::memory_order_relaxed);
                    auto* h = static_cast<ChunkHeader*>(base);
                    h->magic = kChunkMagic;
                    h->rawBase = base;
                    h->rawSize = chunkBytes;
                    h->nextFree = nullptr;
                    if (firstNew == nullptr) {
                        firstNew = h;
                    } else {
                        h->nextFree = bucket.head;
                        bucket.head = h;
                        bucket.count++;
                    }
                }
                header = firstNew;
            }
        } else {
            void* base = platform::allocAligned(chunkBytes, allocAlign);
            if (base == nullptr) {
                throw std::bad_alloc();
            }
            trackAllocation(base);
            osAllocations.fetch_add(1, std::memory_order_relaxed);
            header = static_cast<ChunkHeader*>(base);
        }

        const std::uint32_t id = nextId.fetch_add(1, std::memory_order_relaxed);
        initializeHeader(header, header, chunkBytes, kind, alignment,
                         slabObjectSize, classIdx, id);

        LargeChunkHandle handle;
        handle.internal = header;
        handle.data = static_cast<std::byte*>(header->rawBase) + header->dataOffset;
        handle.size = header->dataBytes;
        handle.id = id;
        handle.kind = kind;

        chunksAcquired.fetch_add(1, std::memory_order_relaxed);
        liveChunks.fetch_add(1, std::memory_order_relaxed);
        liveBytes.fetch_add(chunkBytes, std::memory_order_relaxed);
        return handle;
    }

    void releaseChunk(const LargeChunkHandle& handle) noexcept {
        if (!validHeader(handle)) {
            return;
        }
        auto* header = static_cast<ChunkHeader*>(handle.internal);
        const std::size_t chunkBytes = header->rawSize;
        const std::uint32_t sizeClass = header->sizeClass;
        header->magic = 0; // invalidate stale handles

        chunksReleased.fetch_add(1, std::memory_order_relaxed);
        liveChunks.fetch_sub(1, std::memory_order_relaxed);
        liveBytes.fetch_sub(chunkBytes, std::memory_order_relaxed);

        if (sizeClass < kLargeChunkClassCount) {
            auto& bucket = buckets[sizeClass];
            std::lock_guard lock(bucket.mutex);
            header->nextFree = bucket.head;
            bucket.head = header;
            bucket.count++;
        } else {
            void* base = header->rawBase;
            untrackAllocation(base);
            platform::freeAligned(base, chunkBytes);
        }
    }

    void releaseAll() noexcept {
        std::vector<void*> bases;
        {
            std::lock_guard lock(allMutex);
            bases.swap(allAllocations);
        }
        for (std::size_t i = 0; i < kLargeChunkClassCount; ++i) {
            auto& bucket = buckets[i];
            std::lock_guard lock(bucket.mutex);
            bucket.head = nullptr;
            bucket.count = 0;
            bucket.nextBatch = 1;
        }
        for (void* base : bases) {
            platform::freeAligned(base, 0);
        }
        liveChunks.store(0, std::memory_order_relaxed);
        liveBytes.store(0, std::memory_order_relaxed);
    }
};

LargePoolSystem::LargePoolSystem() : impl_(std::make_unique<Impl>()) {}
LargePoolSystem::~LargePoolSystem() = default;

LargeChunkHandle LargePoolSystem::allocateChunk(std::size_t minBytes,
                                                std::size_t alignment,
                                                ChunkKind kind) {
    if (kind == ChunkKind::Slab) {
        // Slab chunks require an object size; use a sensible default of 64 B.
        return impl_->acquireChunk(minBytes, alignment, kind, 64, 1);
    }
    return impl_->acquireChunk(minBytes, alignment, kind);
}

LargeChunkHandle LargePoolSystem::allocateSlab(std::size_t slabObjectSize,
                                               std::size_t alignment,
                                               std::size_t minSlots,
                                               std::size_t preferredChunkBytes) {
    if (slabObjectSize == 0 || minSlots == 0) {
        throw std::invalid_argument("LargePoolSystem: invalid slab parameters");
    }
    return impl_->acquireChunk(0, alignment, ChunkKind::Slab, slabObjectSize,
                               minSlots, preferredChunkBytes);
}

void LargePoolSystem::freeChunk(LargeChunkHandle handle) noexcept {
    impl_->releaseChunk(handle);
}

void* LargePoolSystem::allocateSlot(LargeChunkHandle handle) noexcept {
    if (!Impl::validHeader(handle)) {
        return nullptr;
    }
    auto* header = static_cast<ChunkHeader*>(handle.internal);
    if (header->kind != static_cast<std::uint32_t>(ChunkKind::Slab)) {
        return nullptr;
    }
    if (header->freeList == nullptr) {
        return nullptr;
    }
    auto* node = static_cast<FreeNode*>(header->freeList);
    header->freeList = node->next;
    header->freeSlots--;
    header->used++;
    impl_->slabSlotsAllocated.fetch_add(1, std::memory_order_relaxed);
    return node;
}

void LargePoolSystem::freeSlot(LargeChunkHandle handle, void* slot) noexcept {
    if (!Impl::validHeader(handle) || slot == nullptr) {
        return;
    }
    auto* header = static_cast<ChunkHeader*>(handle.internal);
    if (header->kind != static_cast<std::uint32_t>(ChunkKind::Slab)) {
        return;
    }
    auto* node = static_cast<FreeNode*>(slot);
    node->next = static_cast<FreeNode*>(header->freeList);
    header->freeList = node;
    header->freeSlots++;
    if (header->used > 0) {
        header->used--;
    }
    impl_->slabSlotsFreed.fetch_add(1, std::memory_order_relaxed);
}

std::size_t LargePoolSystem::slabFreeSlots(LargeChunkHandle handle) const noexcept {
    if (!Impl::validHeader(handle)) {
        return 0;
    }
    const auto* header = static_cast<const ChunkHeader*>(handle.internal);
    return header->freeSlots;
}

void* LargePoolSystem::bumpAlloc(LargeChunkHandle handle, std::size_t bytes,
                                 std::size_t alignment) noexcept {
    if (!Impl::validHeader(handle) || bytes == 0 || !isPowerOfTwo(alignment)) {
        return nullptr;
    }
    auto* header = static_cast<ChunkHeader*>(handle.internal);
    if (header->kind == static_cast<std::uint32_t>(ChunkKind::Slab)) {
        return nullptr;
    }
    const std::size_t offset = alignUp(header->used, alignment);
    if (offset > header->dataBytes || bytes > header->dataBytes - offset) {
        return nullptr;
    }
    header->used = static_cast<std::uint32_t>(offset + bytes);
    return static_cast<std::byte*>(handle.data) + offset;
}

void LargePoolSystem::resetChunk(LargeChunkHandle handle) noexcept {
    if (!Impl::validHeader(handle)) {
        return;
    }
    auto* header = static_cast<ChunkHeader*>(handle.internal);
    if (header->kind == static_cast<std::uint32_t>(ChunkKind::Slab)) {
        // Rebuild the slab free-list from scratch.
        void* freeHead = nullptr;
        auto* data = static_cast<std::byte*>(handle.data);
        for (std::size_t i = 0; i < header->capacity; ++i) {
            auto* node =
                reinterpret_cast<FreeNode*>(data + i * header->slabSize);
            node->next = static_cast<FreeNode*>(freeHead);
            freeHead = node;
        }
        header->freeList = freeHead;
        header->freeSlots = header->capacity;
        header->used = 0;
        return;
    }
    header->used = 0;
}

std::size_t LargePoolSystem::chunkCapacity(LargeChunkHandle handle) const noexcept {
    if (!Impl::validHeader(handle)) {
        return 0;
    }
    return static_cast<const ChunkHeader*>(handle.internal)->dataBytes;
}

LargePoolStats LargePoolSystem::stats() const noexcept {
    LargePoolStats s;
    s.chunksAcquired = impl_->chunksAcquired.load(std::memory_order_relaxed);
    s.chunksReleased = impl_->chunksReleased.load(std::memory_order_relaxed);
    s.chunksReused = impl_->chunksReused.load(std::memory_order_relaxed);
    s.liveChunks = impl_->liveChunks.load(std::memory_order_relaxed);
    s.liveBytes = impl_->liveBytes.load(std::memory_order_relaxed);
    s.osAllocations = impl_->osAllocations.load(std::memory_order_relaxed);
    s.slabSlotsAllocated = impl_->slabSlotsAllocated.load(std::memory_order_relaxed);
    s.slabSlotsFreed = impl_->slabSlotsFreed.load(std::memory_order_relaxed);
    return s;
}

void LargePoolSystem::releaseAll() noexcept {
    impl_->releaseAll();
}

} // namespace engine::memory
