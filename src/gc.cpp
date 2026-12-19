#include "engine/memory/gc.hpp"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "engine/memory/config.hpp"
#include "engine/memory/object_header.hpp"

namespace engine::memory {

namespace {

struct RegistryEntry {
    std::uint64_t token = 0;
    GcWorld::TraceFn trace = nullptr;
    std::shared_ptr<void> owner;
    GcWorld::RecycleFn recycle = nullptr;
    std::uint8_t generation = 0;
};

struct SnapshotNode {
    void* obj = nullptr;
    std::uint32_t refs = 0;
    std::uint64_t token = 0;
    std::uint8_t generation = 0;
};

struct Snapshot {
    std::vector<SnapshotNode> nodes;
    std::vector<std::vector<std::uint32_t>> adj;
};

struct PendingGarbage {
    void* obj = nullptr;
    std::uint64_t token = 0;
    std::uint32_t expectedRefs = 0;
    std::uint64_t dueRound = 0;
};

struct Analysis {
    std::vector<std::uint32_t> garbage; // indices into snapshot nodes
    std::vector<std::uint32_t> promote; // indices into snapshot nodes
};

struct FinalizeItem {
    void* obj = nullptr;
    ObjectHeader* header = nullptr;
    std::shared_ptr<void> owner;
    GcWorld::RecycleFn recycle = nullptr;
};

thread_local bool t_registeredMutator = false;

} // namespace

struct GcWorld::Impl {
    mutable std::mutex registryMutex;
    std::unordered_map<void*, RegistryEntry> entries;
    std::uint64_t nextToken = 1;

    mutable std::mutex configMutex;
    GcConfig cfg;

    std::mutex collectMutex;

    // Pending garbage / grace period state.
    mutable std::mutex pendingMutex;
    std::vector<PendingGarbage> pending;
    std::uint64_t round = 0;

    // Stats.
    std::atomic<std::uint64_t> statRounds{0};
    std::atomic<std::uint64_t> statScanned{0};
    std::atomic<std::uint64_t> statCollected{0};
    std::atomic<std::uint64_t> statRevived{0};

    // Cooperative safepoint barrier.
    std::mutex pauseMutex;
    std::condition_variable pauseCv;
    bool pauseRequested = false;
    std::size_t registeredMutators = 0;
    std::size_t parkedMutators = 0;
    std::atomic<bool> stopping{false};

    // Background collector thread.
    std::mutex bgMutex;
    std::condition_variable bgCv;
    std::thread bgThread;
    bool bgRunning = false;
    std::chrono::milliseconds bgInterval{100};
    std::uint32_t bgGraceRounds = 1;

    std::size_t otherMutatorsLocked() const noexcept {
        std::size_t others = registeredMutators;
        if (t_registeredMutator && others > 0) {
            --others;
        }
        return others;
    }

    bool pauseOthers() {
        std::unique_lock lock(pauseMutex);
        pauseRequested = true;
        pauseCv.notify_all();
        const bool ok = pauseCv.wait_for(lock, std::chrono::seconds(5), [&] {
            return parkedMutators >= otherMutatorsLocked() || stopping.load();
        });
        if (!ok || stopping.load()) {
            pauseRequested = false;
            pauseCv.notify_all();
            return false;
        }
        return true;
    }

    void resumeMutators() {
        {
            std::lock_guard lock(pauseMutex);
            pauseRequested = false;
        }
        pauseCv.notify_all();
    }

    Snapshot takeSnapshot() {
        struct Item {
            void* obj;
            TraceFn trace;
            std::uint64_t token;
            std::uint8_t generation;
        };
        std::vector<Item> items;
        {
            std::lock_guard lock(registryMutex);
            items.reserve(entries.size());
            for (auto& [ptr, entry] : entries) {
                items.push_back({ptr, entry.trace, entry.token, entry.generation});
            }
        }

        Snapshot snap;
        snap.nodes.reserve(items.size());
        std::unordered_map<void*, std::uint32_t> index;
        index.reserve(items.size() * 2 + 1);
        for (std::uint32_t i = 0; i < items.size(); ++i) {
            auto* header = headerOf(items[i].obj);
            SnapshotNode node;
            node.obj = items[i].obj;
            node.refs = header->refCount.load(std::memory_order_acquire);
            node.token = items[i].token;
            node.generation = items[i].generation;
            snap.nodes.push_back(node);
            index.emplace(items[i].obj, i);
        }

        snap.adj.resize(items.size());
        for (std::size_t i = 0; i < items.size(); ++i) {
            if (items[i].trace == nullptr) {
                continue;
            }
            std::vector<void*> edges;
            GcTracer tracer(edges);
            items[i].trace(items[i].obj, tracer);
            auto& out = snap.adj[i];
            out.reserve(edges.size());
            for (void* target : edges) {
                auto it = index.find(target);
                if (it != index.end()) {
                    out.push_back(it->second);
                }
            }
        }
        return snap;
    }

    Analysis analyze(const Snapshot& snap) const {
        const std::size_t n = snap.nodes.size();
        Analysis result;
        std::vector<std::uint32_t> inDegree(n, 0);
        for (std::size_t i = 0; i < n; ++i) {
            for (std::uint32_t target : snap.adj[i]) {
                inDegree[target]++;
            }
        }

        std::vector<std::uint8_t> marked(n, 0);
        std::vector<std::uint32_t> work;
        work.reserve(n);

        // Any object whose refCount differs from its traced incoming edge
        // count has an external (root) strong reference, or inconsistent
        // tracing. Either way it is treated as a root / non-garbage.
        for (std::size_t i = 0; i < n; ++i) {
            const auto& node = snap.nodes[i];
            if (node.refs != inDegree[i] || node.refs == 0) {
                marked[i] = 1;
                work.push_back(static_cast<std::uint32_t>(i));
            }
        }

        while (!work.empty()) {
            const std::uint32_t idx = work.back();
            work.pop_back();
            for (std::uint32_t target : snap.adj[idx]) {
                if (!marked[target]) {
                    marked[target] = 1;
                    work.push_back(target);
                }
            }
        }

        std::uint32_t promotionAge = kGcPromotionAge;
        {
            std::lock_guard lock(configMutex);
            promotionAge = cfg.promotionAge;
        }

        for (std::size_t i = 0; i < n; ++i) {
            if (marked[i]) {
                result.promote.push_back(static_cast<std::uint32_t>(i));
                continue;
            }
            // Unreachable cycle.
            if (snap.nodes[i].generation >= promotionAge) {
                result.garbage.push_back(static_cast<std::uint32_t>(i));
            } else {
                // Young cycle: keep alive this round but promote so that it
                // becomes collectable on a later round.
                result.promote.push_back(static_cast<std::uint32_t>(i));
            }
        }
        return result;
    }

    void commitPromotions(const Snapshot& snap,
                          const std::vector<std::uint32_t>& promote) {
        std::lock_guard lock(registryMutex);
        for (std::uint32_t idx : promote) {
            const auto& node = snap.nodes[idx];
            auto it = entries.find(node.obj);
            if (it == entries.end() || it->second.token != node.token) {
                continue;
            }
            auto& entry = it->second;
            if (entry.generation < kGcMaxGeneration) {
                ++entry.generation;
            }
            auto* header = headerOf(node.obj);
            header->generation = entry.generation;
        }
    }

    void enqueueGarbage(const Snapshot& snap,
                        const std::vector<std::uint32_t>& garbage,
                        std::uint64_t currentRound, std::uint32_t grace) {
        if (garbage.empty()) {
            return;
        }
        std::lock_guard lock(pendingMutex);
        for (std::uint32_t idx : garbage) {
            const auto& node = snap.nodes[idx];
            PendingGarbage p;
            p.obj = node.obj;
            p.token = node.token;
            p.expectedRefs = node.refs;
            p.dueRound = currentRound + grace;
            pending.push_back(p);
        }
    }

    std::size_t finalizeDue(std::uint64_t currentRound) {
        std::vector<PendingGarbage> due;
        {
            std::lock_guard lock(pendingMutex);
            std::vector<PendingGarbage> keep;
            keep.reserve(pending.size());
            for (const auto& p : pending) {
                if (p.dueRound <= currentRound) {
                    due.push_back(p);
                } else {
                    keep.push_back(p);
                }
            }
            pending.swap(keep);
        }
        if (due.empty()) {
            return 0;
        }

        std::vector<FinalizeItem> valid;
        valid.reserve(due.size());

        // Validate and mark finalizing.
        {
            std::lock_guard lock(registryMutex);
            for (const auto& p : due) {
                auto it = entries.find(p.obj);
                if (it == entries.end() || it->second.token != p.token) {
                    continue; // already destroyed/reused
                }
                auto* header = headerOf(p.obj);
                if ((header->flags & kObjFlagFinalizing) != 0) {
                    continue;
                }
                const std::uint32_t refs =
                    header->refCount.load(std::memory_order_acquire);
                if (refs != p.expectedRefs) {
                    statRevived.fetch_add(1, std::memory_order_relaxed);
                    continue; // resurrected or altered by mutator
                }
                header->flags |= kObjFlagFinalizing;
                FinalizeItem item;
                item.obj = p.obj;
                item.header = header;
                item.owner = it->second.owner;
                item.recycle = it->second.recycle;
                valid.push_back(std::move(item));
            }
        }

        if (valid.empty()) {
            return 0;
        }

        // Phase 1: run all destructors while every cycle member's storage is
        // still valid. release() on a finalizing peer only decrements the
        // count, so peers are neither double-destroyed nor freed early.
        for (auto& item : valid) {
            auto destroy = item.header->destroy;
            if (destroy != nullptr) {
                destroy(item.obj);
            }
        }

        // Phase 2: unregister and recycle storage.
        std::size_t collected = 0;
        for (auto& item : valid) {
            {
                std::lock_guard lock(registryMutex);
                auto it = entries.find(item.obj);
                if (it != entries.end() && it->second.token != 0) {
                    entries.erase(it);
                }
            }
            item.header->refCount.store(0, std::memory_order_release);
            item.header->flags = 0;
            item.header->destroy = nullptr;
            if (item.recycle != nullptr) {
                item.recycle(item.owner.get(), item.obj);
            }
            ++collected;
        }
        statCollected.fetch_add(collected, std::memory_order_relaxed);
        return collected;
    }

    // Runs one full collection cycle. Caller must hold collectMutex.
    bool runCycle(bool pauseAndFinalize) {
        if (pauseAndFinalize) {
            if (!pauseOthers()) {
                return false;
            }
        } else {
            if (!pauseOthers()) {
                return false;
            }
        }

        Snapshot snap;
        try {
            snap = takeSnapshot();
        } catch (...) {
            resumeMutators();
            throw;
        }
        // Snapshot is complete and self-contained: mutators may resume while
        // marking runs on snapshot data.
        resumeMutators();

        Analysis analysis = analyze(snap);
        commitPromotions(snap, analysis.promote);

        const std::uint64_t currentRound = [&] {
            std::lock_guard lock(pendingMutex);
            return ++round;
        }();

        enqueueGarbage(snap, analysis.garbage, currentRound,
                       pauseAndFinalize ? 0u : bgGraceRounds);

        statRounds.fetch_add(1, std::memory_order_relaxed);
        statScanned.fetch_add(snap.nodes.size(), std::memory_order_relaxed);

        if (pauseAndFinalize) {
            if (!pauseOthers()) {
                return false;
            }
            try {
                finalizeDue(currentRound);
            } catch (...) {
                resumeMutators();
                throw;
            }
            resumeMutators();
        }
        return true;
    }

    void backgroundLoop() {
        for (;;) {
            {
                std::unique_lock lock(bgMutex);
                bgCv.wait_for(lock, bgInterval, [&] { return stopping.load(); });
                if (stopping.load()) {
                    return;
                }
            }
            std::lock_guard collectLock(collectMutex);
            if (stopping.load()) {
                return;
            }
            runCycle(false);
        }
    }
};

// ---------------------------------------------------------------------------
// GcWorld
// ---------------------------------------------------------------------------

GcWorld& GcWorld::instance() {
    static GcWorld world;
    return world;
}

GcWorld::GcWorld() : impl_(std::make_unique<Impl>()) {}

GcWorld::~GcWorld() {
    stopBackground();
}

void GcWorld::registerObject(void* obj, TraceFn trace,
                             std::shared_ptr<void> owner, RecycleFn recycle) {
    if (obj == nullptr || trace == nullptr) {
        return;
    }
    std::lock_guard lock(impl_->registryMutex);
    RegistryEntry entry;
    entry.token = impl_->nextToken++;
    entry.trace = trace;
    entry.owner = std::move(owner);
    entry.recycle = recycle;
    entry.generation = 0;
    impl_->entries[obj] = std::move(entry);
    headerOf(obj)->generation = 0;
}

void GcWorld::unregisterObject(void* obj) noexcept {
    if (obj == nullptr) {
        return;
    }
    std::lock_guard lock(impl_->registryMutex);
    impl_->entries.erase(obj);
}

void GcWorld::registerMutatorThread() {
    std::lock_guard lock(impl_->pauseMutex);
    if (t_registeredMutator) {
        return;
    }
    t_registeredMutator = true;
    impl_->registeredMutators++;
}

void GcWorld::unregisterMutatorThread() noexcept {
    {
        std::lock_guard lock(impl_->pauseMutex);
        if (!t_registeredMutator) {
            return;
        }
        t_registeredMutator = false;
        if (impl_->registeredMutators > 0) {
            impl_->registeredMutators--;
        }
    }
    impl_->pauseCv.notify_all();
}

void GcWorld::safepoint() {
    if (!t_registeredMutator) {
        return;
    }
    std::unique_lock lock(impl_->pauseMutex);
    if (!impl_->pauseRequested) {
        return;
    }
    impl_->parkedMutators++;
    impl_->pauseCv.notify_all();
    impl_->pauseCv.wait(lock, [&] {
        return !impl_->pauseRequested || impl_->stopping.load();
    });
    if (impl_->parkedMutators > 0) {
        impl_->parkedMutators--;
    }
    impl_->pauseCv.notify_all();
}

GcStats GcWorld::collectNow() {
    std::unique_lock<std::mutex> collectLock(impl_->collectMutex, std::defer_lock);
    while (!collectLock.try_lock()) {
        safepoint();
        std::this_thread::yield();
    }
    impl_->runCycle(true);
    GcStats s;
    std::lock_guard lock(impl_->pendingMutex);
    s.rounds = impl_->statRounds.load(std::memory_order_relaxed);
    s.scannedObjects = impl_->statScanned.load(std::memory_order_relaxed);
    s.collectedObjects = impl_->statCollected.load(std::memory_order_relaxed);
    s.revivedObjects = impl_->statRevived.load(std::memory_order_relaxed);
    s.pendingObjects = impl_->pending.size();
    return s;
}

void GcWorld::startBackground(std::chrono::milliseconds interval,
                              std::uint32_t graceRounds) {
    stopBackground();
    {
        std::lock_guard lock(impl_->bgMutex);
        impl_->bgInterval = interval;
        impl_->bgGraceRounds = graceRounds;
        impl_->bgRunning = true;
        impl_->stopping.store(false);
    }
    impl_->bgThread = std::thread([this] { impl_->backgroundLoop(); });
}

void GcWorld::stopBackground() {
    impl_->stopping.store(true);
    {
        std::lock_guard lock(impl_->bgMutex);
        impl_->bgRunning = false;
    }
    impl_->bgCv.notify_all();
    {
        std::lock_guard lock(impl_->pauseMutex);
        impl_->pauseRequested = false;
    }
    impl_->pauseCv.notify_all();
    if (impl_->bgThread.joinable()) {
        impl_->bgThread.join();
    }
    impl_->stopping.store(false);
}

std::size_t GcWorld::pumpGc() {
    std::unique_lock<std::mutex> collectLock(impl_->collectMutex, std::defer_lock);
    while (!collectLock.try_lock()) {
        safepoint();
        std::this_thread::yield();
    }
    if (!impl_->pauseOthers()) {
        return 0;
    }
    std::size_t finalized = 0;
    try {
        std::uint64_t currentRound = 0;
        {
            std::lock_guard lock(impl_->pendingMutex);
            currentRound = impl_->round;
        }
        finalized = impl_->finalizeDue(currentRound);
    } catch (...) {
        impl_->resumeMutators();
        throw;
    }
    impl_->resumeMutators();
    return finalized;
}

void GcWorld::setConfig(GcConfig cfg) {
    std::lock_guard lock(impl_->configMutex);
    impl_->cfg = cfg;
}

GcConfig GcWorld::config() const {
    std::lock_guard lock(impl_->configMutex);
    return impl_->cfg;
}

GcStats GcWorld::stats() const {
    GcStats s;
    s.rounds = impl_->statRounds.load(std::memory_order_relaxed);
    s.scannedObjects = impl_->statScanned.load(std::memory_order_relaxed);
    s.collectedObjects = impl_->statCollected.load(std::memory_order_relaxed);
    s.revivedObjects = impl_->statRevived.load(std::memory_order_relaxed);
    std::lock_guard lock(impl_->pendingMutex);
    s.pendingObjects = impl_->pending.size();
    return s;
}

std::size_t GcWorld::liveTracedObjects() const {
    std::lock_guard lock(impl_->registryMutex);
    return impl_->entries.size();
}

std::size_t GcWorld::pendingFinalizeCount() const {
    std::lock_guard lock(impl_->pendingMutex);
    return impl_->pending.size();
}

} // namespace engine::memory
