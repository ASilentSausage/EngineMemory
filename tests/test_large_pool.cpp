#include "test_framework.hpp"

#include <cstdint>
#include <cstring>
#include <vector>

#include "engine/memory/ecs_chunk.hpp"
#include "engine/memory/large_pool.hpp"

void test_large_pool_chunks() {
    using namespace engine::memory;
    LargePoolSystem pool;

    LargeChunkHandle c1 = pool.allocateChunk(1024, 64, ChunkKind::Raw);
    REQUIRE(static_cast<bool>(c1));
    REQUIRE(c1.data != nullptr);
    REQUIRE((reinterpret_cast<std::uintptr_t>(c1.data) % 64) == 0);
    CHECK(pool.chunkCapacity(c1) >= 1024);
    std::memset(c1.data, 0xAB, 1024);
    CHECK(static_cast<std::uint8_t*>(c1.data)[1023] == 0xAB);

    // Bump allocation + reset.
    void* p1 = pool.bumpAlloc(c1, 128, 64);
    REQUIRE(p1 != nullptr);
    REQUIRE((reinterpret_cast<std::uintptr_t>(p1) % 64) == 0);
    void* p2 = pool.bumpAlloc(c1, 256, 64);
    REQUIRE(p2 != nullptr);
    CHECK(static_cast<std::uint8_t*>(p2) >= static_cast<std::uint8_t*>(p1) + 128);
    pool.resetChunk(c1);
    void* p3 = pool.bumpAlloc(c1, 128, 64);
    CHECK(p3 == p1);

    const auto before = pool.stats();
    pool.freeChunk(c1);
    // Reuse cached chunk (no new OS allocation).
    LargeChunkHandle c2 = pool.allocateChunk(1024, 64, ChunkKind::Raw);
    REQUIRE(static_cast<bool>(c2));
    const auto after = pool.stats();
    CHECK(after.osAllocations == before.osAllocations);
    CHECK(after.chunksReused > before.chunksReused);
    pool.freeChunk(c2);

    // Independent chunks must not overlap.
    LargeChunkHandle a = pool.allocateChunk(4096, 64, ChunkKind::Raw);
    LargeChunkHandle b = pool.allocateChunk(4096, 64, ChunkKind::Raw);
    REQUIRE(static_cast<bool>(a) && static_cast<bool>(b));
    CHECK(a.data != b.data);
    pool.freeChunk(a);
    pool.freeChunk(b);

    // Large standalone chunk (> 256 KiB).
    LargeChunkHandle big = pool.allocateChunk(512 * 1024, 64, ChunkKind::Raw);
    REQUIRE(static_cast<bool>(big));
    CHECK(pool.chunkCapacity(big) >= 512 * 1024);
    pool.freeChunk(big);
}

void test_large_pool_slab() {
    using namespace engine::memory;
    LargePoolSystem pool;

    LargeChunkHandle slab = pool.allocateSlab(64, 64, 16);
    REQUIRE(static_cast<bool>(slab));
    const std::size_t freeInitial = pool.slabFreeSlots(slab);
    REQUIRE(freeInitial >= 16);

    std::vector<void*> slots;
    while (void* slot = pool.allocateSlot(slab)) {
        REQUIRE((reinterpret_cast<std::uintptr_t>(slot) % 64) == 0);
        slots.push_back(slot);
    }
    CHECK(slots.size() == freeInitial);
    CHECK(pool.slabFreeSlots(slab) == 0);
    CHECK(pool.allocateSlot(slab) == nullptr);

    for (void* slot : slots) {
        pool.freeSlot(slab, slot);
    }
    CHECK(pool.slabFreeSlots(slab) == freeInitial);
    void* again = pool.allocateSlot(slab);
    REQUIRE(again != nullptr);

    pool.freeSlot(slab, again);
    pool.freeChunk(slab);
}

void test_ecs_chunk() {
    using namespace engine::memory;
    LargePoolSystem pool;
    struct Position {
        float x, y;
    };
    struct Velocity {
        float dx, dy;
    };
    std::vector<ComponentDesc> descs = {
        {sizeof(Position), alignof(Position)},
        {sizeof(Velocity), alignof(Velocity)},
    };

    EcsChunk chunk(pool, descs, 64 * 1024);
    REQUIRE(chunk.capacity() > 0);
    CHECK((chunk.layout().componentOffsets[0] % alignof(Position)) == 0);
    CHECK((chunk.layout().componentOffsets[1] % alignof(Velocity)) == 0);

    const std::size_t n = std::min<std::size_t>(chunk.capacity(), 64);
    for (std::size_t i = 0; i < n; ++i) {
        REQUIRE(chunk.push() != nullptr);
    }
    CHECK(chunk.size() == n);
    auto positions = chunk.component<Position>(0);
    auto velocities = chunk.component<Velocity>(1);
    REQUIRE(positions.size() == n);
    REQUIRE(velocities.size() == n);
    for (std::size_t i = 0; i < n; ++i) {
        positions[i] = {static_cast<float>(i), 0.0f};
        velocities[i] = {1.0f, 2.0f};
    }
    float sum = 0.0f;
    for (const auto& p : chunk.component<Position>(0)) {
        sum += p.x;
    }
    CHECK(sum == static_cast<float>(n * (n - 1) / 2));
    chunk.clear();
    CHECK(chunk.size() == 0);
}
