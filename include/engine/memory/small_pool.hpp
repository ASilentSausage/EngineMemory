#pragma once

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <stdexcept>

#include "engine/memory/config.hpp"
#include "engine/memory/gc.hpp"
#include "engine/memory/object_header.hpp"

namespace engine::memory {

struct SmallPoolCore;

namespace detail {

struct TlsCache;

// Per-pool, per-thread cache. Hot-path fields live at the front and are laid
// out so that every bin occupies its own 32-byte slot inside a single cache
// line (head/count/bump cursor/bump end). Statistics are plain non-atomic
// counters owned by the thread and merged into the core on flush/exit.
struct alignas(64) TlsCache {
    struct alignas(32) Bin {
        FreeNode* head = nullptr;
        std::uint32_t count = 0;
        std::uint32_t pad = 0;
        std::byte* bumpCur = nullptr;
        std::byte* bumpEnd = nullptr;
    };

    Bin bins[kBinCount];

    SmallPoolCore* core = nullptr;
    std::uint64_t poolId = 0;
    std::uint32_t flushThreshold = kTlsFlushThreshold;
    std::uint32_t pad0 = 0;

    // Thread-owned statistics (merged into core atomics on sync/exit).
    std::uint64_t statAllocs = 0;
    std::uint64_t statFrees = 0;
    std::int64_t statNetLive = 0;
    std::int64_t statPeakLive = 0;
    std::uint64_t statRefills = 0;
    std::uint64_t statCentralBatches = 0;
    std::uint64_t statCentralFlushes = 0;

    std::shared_ptr<void> coreOwner; // keeps the core alive while registered

    TlsCache() = default;
    ~TlsCache();

    TlsCache(const TlsCache&) = delete;
    TlsCache& operator=(const TlsCache&) = delete;
};

// Trivially-destructible TLS fast path: no init guard, no destructor
// registration, single pointer load on the common case.
inline thread_local TlsCache* g_lastTlsCache = nullptr;

TlsCache* acquireTlsSlow(SmallPoolCore* core, std::uint64_t poolId);
TlsCache* findTlsExisting(std::uint64_t poolId) noexcept;
FreeNode* refillSlow(SmallPoolCore* core, TlsCache* tls, std::size_t bin);
void flushBinSlow(SmallPoolCore* core, TlsCache* tls, std::size_t bin,
                  std::uint32_t keep) noexcept;
void syncStats(SmallPoolCore* core, TlsCache* tls) noexcept;

inline TlsCache* acquireTls(SmallPoolCore* core, std::uint64_t poolId) {
    TlsCache* tls = g_lastTlsCache;
    if (tls != nullptr && tls->poolId == poolId) {
        return tls;
    }
    return acquireTlsSlow(core, poolId);
}

inline FreeNode* allocateBlock(SmallPoolCore* core, TlsCache* tls,
                               std::size_t bin) {
    auto& b = tls->bins[bin];
    FreeNode* node = b.head;
    if (node != nullptr) {
        b.head = node->next;
        --b.count;
        return node;
    }
    const std::size_t blockSize = kBinSizes[bin];
    if (b.bumpCur != nullptr &&
        static_cast<std::size_t>(b.bumpEnd - b.bumpCur) >= blockSize) {
        node = reinterpret_cast<FreeNode*>(b.bumpCur);
        b.bumpCur += blockSize;
        return node;
    }
    return refillSlow(core, tls, bin);
}

inline void recycleBlock(SmallPoolCore* core, TlsCache* tls,
                         ObjectHeader* header, void* payload) noexcept {
    const std::size_t bin = header->binIndex;
    assert(bin < kBinCount);

    if constexpr (kEngineMemoryDebug) {
        std::memset(payload, 0xDD, kBinSizes[bin] - kObjectHeaderSize);
    }

    auto* node = reinterpret_cast<FreeNode*>(blockOfPayload(payload));
    auto& b = tls->bins[bin];
    node->next = b.head;
    b.head = node;
    ++b.count;

    ++tls->statFrees;
    --tls->statNetLive;

    if (b.count > tls->flushThreshold) {
        flushBinSlow(core, tls, bin, tls->flushThreshold / 2);
    }
}

void recycleFromGcCore(void* core, void* payload) noexcept;

} // namespace detail

struct SmallPoolConfig {
    std::size_t refillBatch = kTlsRefillBatch;
    std::size_t flushThreshold = kTlsFlushThreshold;
};

struct SmallPoolStats {
    std::uint64_t allocations = 0;
    std::uint64_t frees = 0;
    std::uint64_t liveBlocks = 0;
    std::uint64_t peakLiveBlocks = 0;
    std::uint64_t arenaBlocks = 0;
    std::uint64_t tlsRefills = 0;
    std::uint64_t centralBatches = 0;
    std::uint64_t centralFlushes = 0;
};

// Small pool for objects <= 512 bytes with 16-byte alignment.
//
//  * Arena: 64 KiB OS-aligned blocks dedicated to one size class.
//  * Fast path: per-thread, per-bin free list + bump cursor (no next-pointer
//    writes for fresh memory, no locks, no shared atomics).
//  * Statistics: plain per-thread counters merged into core atomics on
//    flush/exit/stats().
//  * Reference counting: atomic, objects destroyed immediately at zero.
//  * Central free lists: per-bin, chain splice in O(1) under the bucket lock.
//  * Generation GC: only opt-in traced types are registered with GcWorld.
class SmallPoolSystem {
public:
    explicit SmallPoolSystem(SmallPoolConfig cfg = {});
    ~SmallPoolSystem();
    SmallPoolSystem(const SmallPoolSystem&) = delete;
    SmallPoolSystem& operator=(const SmallPoolSystem&) = delete;

    // Raw allocation. `size` must be <= kSmallMaxObjectSize and `alignment`
    // must be a power of two <= kSmallMaxAlignment. Throws std::bad_alloc on
    // OS allocation failure and std::invalid_argument on invalid arguments.
    void* allocate(std::size_t size,
                   std::size_t alignment = alignof(std::max_align_t)) {
        if (!isPowerOfTwo(alignment) || alignment > kSmallMaxAlignment) {
            allocateInvalidAlignment();
        }
        if (size > kSmallMaxObjectSize) {
            allocateTooLarge();
        }
        const std::size_t bin = sizeToBin(size);
        if (bin >= kBinCount) {
            allocateTooLarge();
        }

        detail::TlsCache* tls = detail::acquireTls(core_.get(), poolId_);
        FreeNode* node = detail::allocateBlock(core_.get(), tls, bin);

        auto* header = reinterpret_cast<ObjectHeader*>(node);
        header->destroy = nullptr;
        header->refCount.store(1, std::memory_order_relaxed);
        header->binIndex = static_cast<std::uint16_t>(bin);
        header->generation = 0;
        header->flags = 0;

        if constexpr (kEngineMemoryDebug) {
            std::memset(reinterpret_cast<std::byte*>(node) + kObjectHeaderSize, 0xCD,
                        kBinSizes[bin] - kObjectHeaderSize);
        }

        ++tls->statAllocs;
        const std::int64_t net = ++tls->statNetLive;
        if (net > tls->statPeakLive) {
            tls->statPeakLive = net;
        }
        return reinterpret_cast<std::byte*>(node) + kObjectHeaderSize;
    }

    // Raw deallocation; does NOT run a destructor. Must only be called with a
    // pointer returned by allocate() (for create() objects use release()).
    void deallocate(void* ptr) noexcept {
        if (ptr == nullptr) {
            return;
        }
        ObjectHeader* header = headerOf(ptr);
        detail::TlsCache* tls = detail::acquireTls(core_.get(), poolId_);
        detail::recycleBlock(core_.get(), tls, header, ptr);
    }

    // Allocates, constructs and registers a reference-counted object with
    // initial refCount == 1. If T satisfies GcTraceable it is also registered
    // with the cycle collector.
    template <class T, class... Args>
    T* create(Args&&... args);

    void addRef(void* ptr) noexcept;
    void release(void* ptr) noexcept;

    std::uint32_t refCount(const void* ptr) const noexcept;

    // True if `ptr` lies inside one of this pool's arena blocks.
    bool owns(const void* ptr) const noexcept;

    SmallPoolStats stats() const noexcept;

    // Returns the calling thread's cached blocks for this pool to Central.
    void flushCurrentThread();

    // Internal: used by the GC finalizer to return a block to the pool.
    void recycleFromGc(void* payload) noexcept;

private:
    [[noreturn]] static void allocateInvalidAlignment();
    [[noreturn]] static void allocateTooLarge();

    std::shared_ptr<SmallPoolCore> core_;
    std::uint64_t poolId_ = 0;
};

template <class T>
void gcTraceThunk(void* obj, GcTracer& tracer) {
    static_cast<T*>(obj)->trace(tracer);
}

template <class T, class... Args>
T* SmallPoolSystem::create(Args&&... args) {
    static_assert(sizeof(T) <= kSmallMaxObjectSize,
                  "Type too large for SmallPoolSystem; use LargePoolSystem");
    static_assert(alignof(T) <= kSmallMaxAlignment,
                  "Over-aligned type cannot be allocated from SmallPoolSystem");

    void* payload = allocate(sizeof(T), alignof(T));
    ObjectHeader* header = headerOf(payload);
    header->destroy = [](void* p) noexcept { std::destroy_at(static_cast<T*>(p)); };
    header->refCount.store(1, std::memory_order_relaxed);
    header->flags = 0;

    T* obj = nullptr;
    try {
        obj = std::construct_at(static_cast<T*>(payload), std::forward<Args>(args)...);
    } catch (...) {
        deallocate(payload);
        throw;
    }

    if constexpr (GcTraceable<T>) {
        header->flags |= kObjFlagTraced;
        // The owner keeps the pool core alive and provides the recycling
        // callback used by the GC finalizer.
        std::shared_ptr<void> owner = core_;
        GcWorld::instance().registerObject(
            obj, &gcTraceThunk<T>, std::move(owner),
            [](void* ownerRaw, void* payloadRaw) noexcept {
                detail::recycleFromGcCore(ownerRaw, payloadRaw);
            });
    }
    return obj;
}

} // namespace engine::memory
