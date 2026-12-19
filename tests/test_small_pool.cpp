#include "test_framework.hpp"

#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <vector>

#include "engine/memory/small_pool.hpp"

namespace {

struct Counted {
    static inline int alive = 0;
    int value = 0;
    explicit Counted(int v = 0) : value(v) { ++alive; }
    ~Counted() { --alive; }
};

struct Throws {
    Throws() { throw std::runtime_error("ctor failure"); }
};

} // namespace

void test_small_pool_basic() {
    using namespace engine::memory;
    SmallPoolSystem pool;

    std::vector<void*> ptrs;
    const std::size_t sizes[] = {1, 8, 16, 17, 64, 128, 257, 512};
    for (int round = 0; round < 3; ++round) {
        for (std::size_t s : sizes) {
            for (int i = 0; i < 100; ++i) {
                void* p = pool.allocate(s);
                REQUIRE(p != nullptr);
                REQUIRE((reinterpret_cast<std::uintptr_t>(p) % 16) == 0);
                REQUIRE(pool.owns(p));
                std::memset(p, static_cast<int>(i & 0xFF), s);
                ptrs.push_back(p);
            }
        }
        for (void* p : ptrs) {
            pool.deallocate(p);
        }
        ptrs.clear();
    }

    // Reuse: after freeing everything, another allocation should come from the
    // pool's free-list without growing the number of arena blocks.
    const auto before = pool.stats();
    for (int i = 0; i < 1000; ++i) {
        void* p = pool.allocate(64);
        REQUIRE(p != nullptr);
        pool.deallocate(p);
    }
    const auto after = pool.stats();
    CHECK(after.allocations == before.allocations + 1000);
    CHECK(after.frees == before.frees + 1000);
    CHECK(after.arenaBlocks == before.arenaBlocks);
    CHECK(after.liveBlocks == 0);
    CHECK(after.peakLiveBlocks > 0);

    // Invalid arguments.
    bool threw = false;
    try {
        (void)pool.allocate(513);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);

    threw = false;
    try {
        (void)pool.allocate(16, 32);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}

void test_small_pool_refcount() {
    using namespace engine::memory;
    SmallPoolSystem pool;

    Counted::alive = 0;
    Counted* obj = pool.create<Counted>(42);
    REQUIRE(obj != nullptr);
    REQUIRE(Counted::alive == 1);
    CHECK(obj->value == 42);
    CHECK(pool.refCount(obj) == 1);

    pool.addRef(obj);
    CHECK(pool.refCount(obj) == 2);
    pool.release(obj);
    CHECK(Counted::alive == 1);
    CHECK(pool.refCount(obj) == 1);
    pool.release(obj);
    CHECK(Counted::alive == 0);
    CHECK(pool.stats().liveBlocks == 0);

    // Exactly-once destruction over many iterations.
    Counted::alive = 0;
    for (int i = 0; i < 1000; ++i) {
        auto* o = pool.create<Counted>(i);
        pool.addRef(o);
        pool.release(o);
        pool.release(o);
    }
    CHECK(Counted::alive == 0);
    CHECK(pool.stats().liveBlocks == 0);

    // Constructor exception must return the block and leave stats clean.
    const auto beforeLive = pool.stats().liveBlocks;
    bool threw = false;
    try {
        (void)pool.create<Throws>();
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw);
    CHECK(pool.stats().liveBlocks == beforeLive);
}
