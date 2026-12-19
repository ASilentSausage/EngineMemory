#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <vector>

namespace engine::memory {

class SmallPoolSystem;

// Callback handed to `T::trace(GcTracer&)` for every outgoing strong reference
// owned by a traced object. Each strong reference must be reported exactly
// once so that the collector can compute in-degrees.
class GcTracer {
public:
    explicit GcTracer(std::vector<void*>& edges) noexcept : edges_(edges) {}

    void edge(void* obj) {
        if (obj != nullptr) {
            edges_.push_back(obj);
        }
    }

    template <class T>
    void edge(T* obj) {
        edge(static_cast<void*>(obj));
    }

private:
    std::vector<void*>& edges_;
};

template <class T>
concept GcTraceable = requires(T& obj, GcTracer& tr) {
    { obj.trace(tr) };
};

struct GcConfig {
    // Objects must survive this many collection rounds before they are
    // eligible to be collected as cycle garbage.
    std::uint32_t promotionAge = 2;
    // Number of collection rounds a garbage cycle waits before finalization.
    // Setting this to 0 finalizes at the next pump/collection.
    std::uint32_t graceRounds = 1;
};

struct GcStats {
    std::uint64_t rounds = 0;
    std::uint64_t scannedObjects = 0;
    std::uint64_t collectedObjects = 0;
    std::uint64_t revivedObjects = 0;
    std::uint64_t pendingObjects = 0;
};

// Asynchronous cycle collector for reference-counted objects allocated from
// SmallPoolSystem. Only types satisfying GcTraceable are registered; all other
// objects are reclaimed purely by reference counting and are never scanned.
//
// Thread-safety / root model:
//  * Every traced object's external strong references show up as a surplus of
//    refCount over the number of traced incoming edges, so they act as roots
//    without an explicit root table.
//  * Threads that mutate traced objects must call registerMutatorThread() and
//    periodically call safepoint(). The collector pauses registered threads at
//    a safepoint only for the short snapshot window; marking runs on snapshot
//    data afterwards.
//  * collectNow() is stop-the-world (it pauses all other registered mutators)
//    and finalizes garbage before returning.
class GcWorld {
public:
    static GcWorld& instance();

    using TraceFn = void (*)(void*, GcTracer&);
    using RecycleFn = void (*)(void* owner, void* payload) noexcept;

    void registerObject(void* obj, TraceFn trace,
                        std::shared_ptr<void> owner, RecycleFn recycle);
    void unregisterObject(void* obj) noexcept;

    void registerMutatorThread();
    void unregisterMutatorThread() noexcept;
    void safepoint();

    // Stop-the-world full collection (snapshot + mark + finalize due garbage).
    GcStats collectNow();

    // Asynchronous collection on a background thread. The thread only builds
    // snapshots and queues garbage; destructors are always run by pumpGc() on
    // a mutator thread.
    void startBackground(std::chrono::milliseconds interval,
                         std::uint32_t graceRounds = 1);
    void stopBackground();

    // Finalizes garbage whose grace period has elapsed. Must be called from a
    // mutator/main thread. Pauses other registered mutators for the duration
    // of destructor execution and sweeping.
    std::size_t pumpGc();

    void setConfig(GcConfig cfg);
    GcConfig config() const;

    GcStats stats() const;
    std::size_t liveTracedObjects() const;
    std::size_t pendingFinalizeCount() const;

private:
    GcWorld();
    ~GcWorld();
    GcWorld(const GcWorld&) = delete;
    GcWorld& operator=(const GcWorld&) = delete;

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace engine::memory
