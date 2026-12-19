#include "test_framework.hpp"

#include <atomic>
#include <chrono>
#include <thread>

#include "engine/memory/gc.hpp"
#include "engine/memory/small_pool.hpp"

namespace {

struct GcNode {
    int id = 0;
    GcNode* next = nullptr;
    int* destroyedCounter = nullptr;

    GcNode() = default;
    GcNode(int i, int* counter) : id(i), destroyedCounter(counter) {}
    ~GcNode() {
        if (destroyedCounter != nullptr) {
            ++(*destroyedCounter);
        }
    }

    void trace(engine::memory::GcTracer& tracer) {
        tracer.edge(next);
    }
};

void resetGcWorld() {
    using namespace engine::memory;
    GcWorld& gc = GcWorld::instance();
    gc.stopBackground();
    gc.pumpGc();
    // Drain any leftovers by collecting a few rounds.
    for (int i = 0; i < 4; ++i) {
        gc.collectNow();
    }
}

} // namespace

void test_gc_cycle_reclaimed() {
    using namespace engine::memory;
    resetGcWorld();
    SmallPoolSystem pool;
    GcWorld& gc = GcWorld::instance();
    gc.registerMutatorThread();

    int destroyed = 0;
    GcNode* a = pool.create<GcNode>(1, &destroyed);
    GcNode* b = pool.create<GcNode>(2, &destroyed);
    REQUIRE(a != nullptr && b != nullptr);
    CHECK(pool.refCount(a) == 1);
    CHECK(pool.refCount(b) == 1);

    // Build a strong cycle: a -> b -> a.
    a->next = b;
    pool.addRef(b);
    b->next = a;
    pool.addRef(a);
    CHECK(pool.refCount(a) == 2);
    CHECK(pool.refCount(b) == 2);

    // Drop the external references.
    pool.release(a);
    pool.release(b);
    CHECK(pool.refCount(a) == 1);
    CHECK(pool.refCount(b) == 1);
    CHECK(destroyed == 0);

    // Round 1: gen 0 -> 1, round 2: 1 -> 2, round 3: collected (age 2).
    gc.collectNow();
    CHECK(destroyed == 0);
    gc.collectNow();
    CHECK(destroyed == 0);
    GcStats stats = gc.collectNow();
    CHECK(destroyed == 2);
    CHECK(stats.collectedObjects >= 2);
    CHECK(pool.stats().liveBlocks == 0);
    CHECK(gc.liveTracedObjects() == 0);

    gc.unregisterMutatorThread();
}

void test_gc_root_not_reclaimed() {
    using namespace engine::memory;
    resetGcWorld();
    SmallPoolSystem pool;
    GcWorld& gc = GcWorld::instance();
    gc.registerMutatorThread();

    int destroyed = 0;
    GcNode* root = pool.create<GcNode>(7, &destroyed);
    REQUIRE(root != nullptr);

    // Even after many rounds, an object with an external reference (refCount
    // surplus over traced in-degree) is a root and must survive.
    for (int i = 0; i < 5; ++i) {
        gc.collectNow();
    }
    CHECK(destroyed == 0);
    CHECK(pool.refCount(root) == 1);
    CHECK(pool.owns(root));

    pool.release(root);
    CHECK(destroyed == 1);
    CHECK(pool.stats().liveBlocks == 0);

    gc.unregisterMutatorThread();
}

void test_gc_background() {
    using namespace engine::memory;
    resetGcWorld();
    SmallPoolSystem pool;
    GcWorld& gc = GcWorld::instance();
    gc.registerMutatorThread();

    int destroyed = 0;
    GcNode* a = pool.create<GcNode>(10, &destroyed);
    GcNode* b = pool.create<GcNode>(11, &destroyed);
    a->next = b;
    pool.addRef(b);
    b->next = a;
    pool.addRef(a);
    pool.release(a);
    pool.release(b);

    gc.startBackground(std::chrono::milliseconds(5), /*graceRounds=*/1);

    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (destroyed < 2 && std::chrono::steady_clock::now() < deadline) {
        gc.safepoint();
        gc.pumpGc();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    gc.stopBackground();
    gc.pumpGc();

    CHECK(destroyed == 2);
    CHECK(pool.stats().liveBlocks == 0);

    gc.unregisterMutatorThread();
}
