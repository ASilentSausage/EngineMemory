#include "engine/memory/small_pool.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstring>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <vector>

#include "engine/memory/platform.hpp"

namespace engine::memory {

struct ArenaBlock {
    void* base = nullptr;
    std::size_t size = 0;
    std::uint16_t bin = 0;
    std::uint32_t id = 0;
};

inline std::atomic<std::uint64_t> g_nextCoreId{1};

struct SmallPoolCore : std::enable_shared_from_this<SmallPoolCore> {
    explicit SmallPoolCore(SmallPoolConfig c) : cfg(c) {
        id = g_nextCoreId.fetch_add(1, std::memory_order_relaxed);
    }

    std::uint64_t id = 0;
    SmallPoolConfig cfg;

    alignas(64) mutable std::mutex cachesMutex;
    std::vector<detail::TlsCache*> caches;

    struct alignas(64) Bucket {
        mutable std::mutex mutex;
        FreeNode* head = nullptr;
        std::size_t count = 0;
    };
    std::array<Bucket, kBinCount> buckets{};

    alignas(64) mutable std::mutex arenaMutex;
    std::vector<std::unique_ptr<ArenaBlock>> arenas;
    std::uint32_t nextArenaId = 1;

    // Cold stats: only touched on sync/flush/exit and slow paths.
    alignas(64) std::atomic<std::uint64_t> allocations{0};
    std::atomic<std::uint64_t> frees{0};
    std::atomic<std::int64_t> live{0};
    std::atomic<std::int64_t> peakLiveBlocks{0};
    std::atomic<std::uint64_t> arenaBlocks{0};
    std::atomic<std::uint64_t> tlsRefills{0};
    std::atomic<std::uint64_t> centralBatches{0};
    std::atomic<std::uint64_t> centralFlushes{0};

    ~SmallPoolCore();

    void recycle(void* payload) noexcept;
    void recycleFromGc(void* payload) noexcept;
    void removeCache(detail::TlsCache* cache) noexcept;
    void shutdown() noexcept;
};

namespace detail {

struct TlsRegistry {
    struct Slot {
        std::uint64_t poolId = 0;
        TlsCache* cache = nullptr;
    };
    std::vector<Slot> slots;

    ~TlsRegistry();
};

thread_local TlsRegistry g_tlsRegistry;

void flushAllCore(SmallPoolCore* core, TlsCache* tls) noexcept;

TlsCache::~TlsCache() {
    if (g_lastTlsCache == this) {
        g_lastTlsCache = nullptr;
    }
    SmallPoolCore* c = core;
    if (c != nullptr) {
        flushAllCore(c, this);
        c->removeCache(this);
        core = nullptr;
        coreOwner.reset();
    }
}

} // namespace detail

// ---------------------------------------------------------------------------
// Helpers (detail)
// ---------------------------------------------------------------------------

namespace detail {

ArenaBlock* createArena(SmallPoolCore* core, std::size_t bin) {
    void* base = platform::allocAligned(kArenaBlockSize, kArenaBlockAlignment);
    if (base == nullptr) {
        throw std::bad_alloc();
    }

    std::lock_guard lock(core->arenaMutex);
    auto arena = std::make_unique<ArenaBlock>();
    arena->base = base;
    arena->size = kArenaBlockSize;
    arena->bin = static_cast<std::uint16_t>(bin);
    arena->id = core->nextArenaId++;
    ArenaBlock* raw = arena.get();
    core->arenas.push_back(std::move(arena));
    core->arenaBlocks.fetch_add(1, std::memory_order_relaxed);
    return raw;
}

void spliceIntoCentral(SmallPoolCore* core, std::size_t bin, FreeNode* chain,
                       FreeNode* tail, std::size_t moved) noexcept {
    if (chain == nullptr || moved == 0) {
        return;
    }
    auto& bucket = core->buckets[bin];
    std::lock_guard lock(bucket.mutex);
    tail->next = bucket.head;
    bucket.head = chain;
    bucket.count += moved;
}

void syncStats(SmallPoolCore* core, TlsCache* tls) noexcept {
    if (core == nullptr || tls == nullptr) {
        return;
    }
    const std::uint64_t a = tls->statAllocs;
    const std::uint64_t f = tls->statFrees;
    const std::int64_t net = tls->statNetLive;
    const std::int64_t peak = tls->statPeakLive;
    const std::uint64_t refills = tls->statRefills;
    const std::uint64_t batches = tls->statCentralBatches;
    const std::uint64_t flushes = tls->statCentralFlushes;

    tls->statAllocs = 0;
    tls->statFrees = 0;
    tls->statNetLive = 0;
    tls->statPeakLive = 0;
    tls->statRefills = 0;
    tls->statCentralBatches = 0;
    tls->statCentralFlushes = 0;

    if (a != 0) {
        core->allocations.fetch_add(a, std::memory_order_relaxed);
    }
    if (f != 0) {
        core->frees.fetch_add(f, std::memory_order_relaxed);
    }
    if (refills != 0) {
        core->tlsRefills.fetch_add(refills, std::memory_order_relaxed);
    }
    if (batches != 0) {
        core->centralBatches.fetch_add(batches, std::memory_order_relaxed);
    }
    if (flushes != 0) {
        core->centralFlushes.fetch_add(flushes, std::memory_order_relaxed);
    }

    const std::int64_t before = core->live.load(std::memory_order_relaxed);
    const std::int64_t after = net != 0
        ? core->live.fetch_add(net, std::memory_order_relaxed) + net
        : before;

    if (peak > 0) {
        // Global live at the beginning of this thread's unsynced interval
        // was `after - net`; add the thread-local high-water mark.
        std::int64_t cand = (after - net) + peak;
        std::int64_t p = core->peakLiveBlocks.load(std::memory_order_relaxed);
        while (cand > p &&
               !core->peakLiveBlocks.compare_exchange_weak(
                   p, cand, std::memory_order_relaxed)) {
        }
    }
}

void flushAllCore(SmallPoolCore* core, TlsCache* tls) noexcept {
    for (std::size_t bin = 0; bin < kBinCount; ++bin) {
        auto& b = tls->bins[bin];
        if (b.head != nullptr && b.count != 0) {
            FreeNode* tail = b.head;
            for (std::uint32_t i = 1; i < b.count; ++i) {
                tail = tail->next;
            }
            spliceIntoCentral(core, bin, b.head, tail, b.count);
            tls->statCentralFlushes++;
            b.head = nullptr;
            b.count = 0;
        }
        if (b.bumpCur != nullptr && b.bumpEnd != nullptr) {
            const std::size_t blockSize = kBinSizes[bin];
            FreeNode* chain = nullptr;
            FreeNode* tail = nullptr;
            std::size_t moved = 0;
            std::byte* cur = b.bumpCur;
            while (static_cast<std::size_t>(b.bumpEnd - cur) >= blockSize) {
                auto* node = reinterpret_cast<FreeNode*>(cur);
                cur += blockSize;
                node->next = chain;
                chain = node;
                if (tail == nullptr) {
                    tail = node;
                }
                ++moved;
            }
            b.bumpCur = nullptr;
            b.bumpEnd = nullptr;
            if (moved != 0) {
                spliceIntoCentral(core, bin, chain, tail, moved);
                tls->statCentralFlushes++;
            }
        }
    }
    syncStats(core, tls);
}

TlsCache* acquireTlsSlow(SmallPoolCore* core, std::uint64_t poolId) {
    auto& slots = g_tlsRegistry.slots;
    // Prune caches detached by pool shutdown.
    for (std::size_t i = 0; i < slots.size();) {
        if (slots[i].cache->core == nullptr) {
            TlsCache* dead = slots[i].cache;
            if (g_lastTlsCache == dead) {
                g_lastTlsCache = nullptr;
            }
            delete dead;
            slots[i] = slots.back();
            slots.pop_back();
        } else {
            ++i;
        }
    }

    for (auto& slot : slots) {
        if (slot.poolId == poolId) {
            g_lastTlsCache = slot.cache;
            return slot.cache;
        }
    }

    auto* cache = new TlsCache();
    cache->poolId = poolId;
    cache->core = core;
    cache->coreOwner = core->shared_from_this();
    cache->flushThreshold = static_cast<std::uint32_t>(
        std::max<std::size_t>(1, core->cfg.flushThreshold));

    slots.push_back({poolId, cache});
    {
        std::lock_guard lock(core->cachesMutex);
        core->caches.push_back(cache);
    }
    g_lastTlsCache = cache;
    return cache;
}

TlsCache* findTlsExisting(std::uint64_t poolId) noexcept {
    TlsCache* last = g_lastTlsCache;
    if (last != nullptr && last->poolId == poolId && last->core != nullptr) {
        return last;
    }
    for (auto& slot : g_tlsRegistry.slots) {
        if (slot.poolId == poolId && slot.cache->core != nullptr) {
            return slot.cache;
        }
    }
    return nullptr;
}

FreeNode* refillSlow(SmallPoolCore* core, TlsCache* tls, std::size_t bin) {
    ++tls->statRefills;

    const std::size_t batch = std::max<std::size_t>(1, core->cfg.refillBatch);
    FreeNode* first = nullptr;
    std::size_t got = 0;
    {
        auto& bucket = core->buckets[bin];
        std::lock_guard lock(bucket.mutex);
        while (bucket.head != nullptr && got < batch) {
            FreeNode* node = bucket.head;
            bucket.head = node->next;
            --bucket.count;
            node->next = first;
            first = node;
            ++got;
        }
    }

    if (got != 0) {
        tls->statCentralBatches += got;
        auto& b = tls->bins[bin];
        b.head = first->next;
        b.count = static_cast<std::uint32_t>(got - 1);
        return first;
    }

    ArenaBlock* arena = createArena(core, bin);
    auto& b = tls->bins[bin];
    b.bumpCur = static_cast<std::byte*>(arena->base);
    b.bumpEnd = b.bumpCur + arena->size;
    auto* node = reinterpret_cast<FreeNode*>(b.bumpCur);
    b.bumpCur += kBinSizes[bin];
    return node;
}

void flushBinSlow(SmallPoolCore* core, TlsCache* tls, std::size_t bin,
                  std::uint32_t keep) noexcept {
    auto& b = tls->bins[bin];
    if (b.count <= keep || b.head == nullptr) {
        return;
    }
    const std::size_t moved = b.count - keep;
    FreeNode* chain = b.head;
    FreeNode* tail = chain;
    for (std::size_t i = 1; i < moved; ++i) {
        tail = tail->next;
    }
    b.head = tail->next;
    b.count -= static_cast<std::uint32_t>(moved);
    spliceIntoCentral(core, bin, chain, tail, moved);
    ++tls->statCentralFlushes;
}

void recycleFromGcCore(void* core, void* payload) noexcept {
    static_cast<SmallPoolCore*>(core)->recycleFromGc(payload);
}

TlsRegistry::~TlsRegistry() {
    for (auto& slot : slots) {
        delete slot.cache;
    }
}

} // namespace detail

// ---------------------------------------------------------------------------
// SmallPoolCore
// ---------------------------------------------------------------------------

SmallPoolCore::~SmallPoolCore() {
    for (auto& arena : arenas) {
        platform::freeAligned(arena->base, arena->size);
    }
}

void SmallPoolCore::removeCache(detail::TlsCache* cache) noexcept {
    std::lock_guard lock(cachesMutex);
    auto it = std::find(caches.begin(), caches.end(), cache);
    if (it != caches.end()) {
        caches.erase(it);
    }
}

void SmallPoolCore::shutdown() noexcept {
    std::vector<detail::TlsCache*> list;
    {
        std::lock_guard lock(cachesMutex);
        list.swap(caches);
    }
    for (detail::TlsCache* cache : list) {
        if (cache == nullptr) {
            continue;
        }
        if (cache->core != nullptr) {
            detail::flushAllCore(this, cache);
            cache->core = nullptr;
            cache->coreOwner.reset();
        }
    }
}

void SmallPoolCore::recycle(void* payload) noexcept {
    ObjectHeader* header = headerOf(payload);
    detail::TlsCache* tls = detail::acquireTls(this, id);
    detail::recycleBlock(this, tls, header, payload);
}

void SmallPoolCore::recycleFromGc(void* payload) noexcept {
    recycle(payload);
}

// ---------------------------------------------------------------------------
// SmallPoolSystem
// ---------------------------------------------------------------------------

SmallPoolSystem::SmallPoolSystem(SmallPoolConfig cfg)
    : core_(std::make_shared<SmallPoolCore>(cfg)) {
    poolId_ = core_->id;
}

SmallPoolSystem::~SmallPoolSystem() {
    if (core_) {
        core_->shutdown();
    }
}

void SmallPoolSystem::allocateInvalidAlignment() {
    throw std::invalid_argument(
        "SmallPoolSystem: alignment must be a power of two <= 16");
}

void SmallPoolSystem::allocateTooLarge() {
    throw std::invalid_argument(
        "SmallPoolSystem: size exceeds 512 bytes, use LargePoolSystem");
}

void SmallPoolSystem::recycleFromGc(void* payload) noexcept {
    core_->recycleFromGc(payload);
}

void SmallPoolSystem::addRef(void* ptr) noexcept {
    if (ptr == nullptr) {
        return;
    }
    ObjectHeader* header = headerOf(ptr);
    const std::uint32_t old = header->refCount.fetch_add(1, std::memory_order_relaxed);
    if (old == std::numeric_limits<std::uint32_t>::max()) {
        header->refCount.fetch_sub(1, std::memory_order_relaxed);
        assert(false && "SmallPoolSystem: reference count overflow");
    }
    assert((header->flags & kObjFlagFinalizing) == 0 &&
           "SmallPoolSystem: addRef on finalizing object");
}

void SmallPoolSystem::release(void* ptr) noexcept {
    if (ptr == nullptr) {
        return;
    }
    ObjectHeader* header = headerOf(ptr);

    // GC finalization owns the object: only drop the count while destructors
    // of a cycle are running; sweeping happens after all destructors.
    if ((header->flags & kObjFlagFinalizing) != 0) {
        const std::uint32_t old =
            header->refCount.fetch_sub(1, std::memory_order_acq_rel);
        assert(old > 0);
        (void)old;
        return;
    }

    // Standard refcount decrement: release on the non-final path, acquire
    // fence only when we are the last owner.
    const std::uint32_t old =
        header->refCount.fetch_sub(1, std::memory_order_release);
    if (old == 0) {
        header->refCount.fetch_add(1, std::memory_order_relaxed);
        assert(false && "SmallPoolSystem: double release");
        return;
    }
    if (old > 1) {
        return;
    }
    std::atomic_thread_fence(std::memory_order_acquire);

    if ((header->flags & kObjFlagFinalizing) != 0) {
        return;
    }

    const bool traced = (header->flags & kObjFlagTraced) != 0;
    if (traced) {
        GcWorld::instance().unregisterObject(ptr);
    }
    auto destroy = header->destroy;
    header->destroy = nullptr;
    header->flags = 0;
    if (destroy != nullptr) {
        destroy(ptr);
    }
    core_->recycle(ptr);
}

std::uint32_t SmallPoolSystem::refCount(const void* ptr) const noexcept {
    if (ptr == nullptr) {
        return 0;
    }
    return headerOf(ptr)->refCount.load(std::memory_order_acquire);
}

bool SmallPoolSystem::owns(const void* ptr) const noexcept {
    if (ptr == nullptr) {
        return false;
    }
    const auto addr = reinterpret_cast<std::uintptr_t>(ptr);
    std::lock_guard lock(core_->arenaMutex);
    for (const auto& arena : core_->arenas) {
        const auto base = reinterpret_cast<std::uintptr_t>(arena->base);
        if (addr >= base && addr < base + arena->size) {
            return true;
        }
    }
    return false;
}

SmallPoolStats SmallPoolSystem::stats() const noexcept {
    if (detail::TlsCache* tls = detail::findTlsExisting(poolId_)) {
        detail::syncStats(core_.get(), tls);
    }

    SmallPoolStats s;
    s.allocations = core_->allocations.load(std::memory_order_relaxed);
    s.frees = core_->frees.load(std::memory_order_relaxed);
    const std::int64_t live = core_->live.load(std::memory_order_relaxed);
    s.liveBlocks = live > 0 ? static_cast<std::uint64_t>(live) : 0;
    const std::int64_t peak = core_->peakLiveBlocks.load(std::memory_order_relaxed);
    s.peakLiveBlocks = peak > 0 ? static_cast<std::uint64_t>(peak) : 0;
    s.arenaBlocks = core_->arenaBlocks.load(std::memory_order_relaxed);
    s.tlsRefills = core_->tlsRefills.load(std::memory_order_relaxed);
    s.centralBatches = core_->centralBatches.load(std::memory_order_relaxed);
    s.centralFlushes = core_->centralFlushes.load(std::memory_order_relaxed);
    return s;
}

void SmallPoolSystem::flushCurrentThread() {
    if (detail::TlsCache* tls = detail::findTlsExisting(poolId_)) {
        detail::flushAllCore(core_.get(), tls);
    }
}

} // namespace engine::memory
