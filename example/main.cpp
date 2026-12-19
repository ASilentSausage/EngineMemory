// engine_memory 实际使用示例：一个微缩的“游戏运行时”
//
// 程序模拟一个实时应用中的四类典型需求：
//   1. 小池 + 引用计数 + 循环引用 GC：信号/场景图节点
//   2. 大池 Slab：固定大小的资源句柄缓存
//   3. 大池 Raw Chunk + Bump：每帧复用的临时顶点缓冲
//   4. ECS SoA Chunk：粒子系统的批量遍历
//
// 全部使用 engine::memory 的公开 API，无额外依赖。

#include <engine/memory/memory_pool.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <span>
#include <vector>

using namespace engine::memory;

namespace {

// ---------------------------------------------------------------------------
// 1. 小池：支持循环引用的信号节点
// ---------------------------------------------------------------------------
struct SignalNode {
    const char* name = "node";
    SignalNode* input = nullptr;  // 强引用（已 addRef）
    int ticks = 0;

    static inline int destroyed = 0;

    SignalNode() = default;
    explicit SignalNode(const char* n) : name(n) {}

    ~SignalNode() { ++destroyed; }

    // 报告对象持有的所有强引用，每个引用恰好报告一次。
    void trace(GcTracer& tracer) { tracer.edge(input); }

    void tick() { ++ticks; }
};

void runSmallPoolDemo() {
    std::cout << "== 1. SmallPoolSystem: refcount + cycle GC ==\n";

    SmallPoolSystem pool;
    GcWorld& gc = GcWorld::instance();
    gc.registerMutatorThread();

    // --- 原始小块分配：模拟一批临时小数组 ---
    std::vector<void*> scratch;
    for (int i = 0; i < 64; ++i) {
        void* p = pool.allocate(128, 16);
        std::memset(p, i, 128);
        scratch.push_back(p);
    }
    for (void* p : scratch) {
        pool.deallocate(p);  // 与 allocate 配对，不调用析构
    }
    std::cout << "  raw scratch blocks allocated/freed: " << scratch.size()
              << '\n';

    // --- 存活根节点（外部强引用，GC 不应回收）---
    SignalNode* root = pool.create<SignalNode>("root");
    pool.addRef(root);  // refCount = 2，模拟场景持有 + 临时引用
    pool.release(root); // refCount = 1

    // --- 一个孤立的循环引用：a -> b -> a ---
    SignalNode* a = pool.create<SignalNode>("a");
    SignalNode* b = pool.create<SignalNode>("b");
    a->input = b;
    pool.addRef(b);
    b->input = a;
    pool.addRef(a);

    pool.release(a);  // 丢掉外部引用，只剩环内的引用
    pool.release(b);
    std::cout << "  cycle created: refCount(a)=" << pool.refCount(a)
              << " refCount(b)=" << pool.refCount(b) << '\n';

    // 每帧推进：root 存活，孤环经过若干轮收集后被析构。
    int frame = 0;
    while (SignalNode::destroyed < 2 && frame < 8) {
        ++frame;
        gc.safepoint();
        const GcStats stats = gc.collectNow();
        root->tick();
        std::cout << "  frame " << frame
                  << ": collected=" << stats.collectedObjects
                  << " destroyed=" << SignalNode::destroyed
                  << " liveTraced=" << gc.liveTracedObjects() << '\n';
    }

    std::cout << "  root alive=" << (pool.owns(root) ? "yes" : "no")
              << " root.ticks=" << root->ticks << '\n';

    pool.release(root);
    std::cout << "  pools after cleanup: liveBlocks=" << pool.stats().liveBlocks
              << " destroyed=" << SignalNode::destroyed << '\n';

    gc.unregisterMutatorThread();
}

// ---------------------------------------------------------------------------
// 2. 大池 Slab：资源句柄缓存
// ---------------------------------------------------------------------------
struct AssetRecord {
    std::uint32_t id = 0;
    std::uint32_t kind = 0;
    std::size_t payloadBytes = 0;
    char name[24] = {};
};

void runSlabDemo() {
    std::cout << "\n== 2. LargePoolSystem: slab slots for asset records ==\n";

    LargePoolSystem large;
    LargeChunkHandle slab =
        large.allocateSlab(sizeof(AssetRecord), alignof(AssetRecord),
                           /*minSlots=*/16);
    const std::size_t totalSlots = large.slabFreeSlots(slab);

    // 模拟加载 12 个资源，占用 slab 槽位。
    std::vector<AssetRecord*> loaded;
    for (std::uint32_t i = 0; i < 12; ++i) {
        auto* rec = static_cast<AssetRecord*>(large.allocateSlot(slab));
        if (rec == nullptr) {
            break;
        }
        rec->id = 1000 + i;
        rec->kind = i % 3;
        rec->payloadBytes = (i + 1) * 4096;
        const char* s = (i % 2 == 0) ? "mesh" : "texture";
        std::size_t n = std::min(std::strlen(s), sizeof(rec->name) - 1);
        std::memcpy(rec->name, s, n);
        rec->name[n] = '\0';
        loaded.push_back(rec);
    }
    std::cout << "  slab total slots=" << totalSlots
              << " free after load=" << large.slabFreeSlots(slab) << '\n';

    // 卸载一半资源，再复用槽位。
    for (std::size_t i = 0; i < loaded.size(); i += 2) {
        large.freeSlot(slab, loaded[i]);
        loaded[i] = nullptr;
    }
    auto* reused = static_cast<AssetRecord*>(large.allocateSlot(slab));
    if (reused != nullptr) {
        reused->id = 9999;
        reused->kind = 1;
        reused->payloadBytes = 8192;
        const char* reusedName = "reused";
        std::memcpy(reused->name, reusedName, std::strlen(reusedName) + 1);
    }
    std::cout << "  free after half unload + reuse="
              << large.slabFreeSlots(slab) << '\n';

    for (AssetRecord* rec : loaded) {
        if (rec != nullptr) {
            large.freeSlot(slab, rec);
        }
    }
    if (reused != nullptr) {
        large.freeSlot(slab, reused);
    }
    large.freeChunk(slab);
    std::cout << "  slab released, liveChunks=" << large.stats().liveChunks
              << '\n';
}

// ---------------------------------------------------------------------------
// 3. 大池 Raw Chunk + Bump：每帧临时顶点缓冲
// ---------------------------------------------------------------------------
struct Vertex {
    float x, y, z;
    float u, v;
    std::uint32_t color;
};

void runBumpArenaDemo() {
    std::cout << "\n== 3. LargePoolSystem: per-frame bump arena ==\n";

    LargePoolSystem large;
    LargeChunkHandle arena =
        large.allocateChunk(128 * 1024, 64, ChunkKind::Raw);

    constexpr std::size_t kVerticesPerFrame = 2048;
    for (int frame = 0; frame < 4; ++frame) {
        large.resetChunk(arena);  // 每帧从同一 Chunk 起点复用

        auto* verts = static_cast<Vertex*>(
            large.bumpAlloc(arena, kVerticesPerFrame * sizeof(Vertex),
                            alignof(Vertex)));
        if (verts == nullptr) {
            std::cout << "  frame " << frame << ": out of arena space\n";
            break;
        }

        std::uint64_t hash = 1469598103934665603ull;
        for (std::size_t i = 0; i < kVerticesPerFrame; ++i) {
            const float t = static_cast<float>(i + frame) * 0.001f;
            verts[i] = Vertex{std::sin(t), std::cos(t), t,
                              static_cast<float>(i) * 0.01f, 0.5f,
                              0xFF000000u | static_cast<std::uint32_t>(i)};
            hash ^= verts[i].color;
            hash *= 1099511628211ull;
        }
        std::cout << "  frame " << frame << ": vertices=" << kVerticesPerFrame
                  << " hash=0x" << std::hex << hash << std::dec << '\n';
    }

    std::cout << "  arena capacity=" << large.chunkCapacity(arena)
              << " bytes, osAllocations=" << large.stats().osAllocations << '\n';
    large.freeChunk(arena);
}

// ---------------------------------------------------------------------------
// 4. ECS SoA Chunk：粒子系统
// ---------------------------------------------------------------------------
struct Position {
    float x, y, z;
};

struct Velocity {
    float x, y, z;
};

struct Particle {
    float age;
    float lifespan;
    std::uint32_t color;
};

std::uint32_t nextRandom(std::uint32_t& state) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

void runEcsDemo() {
    std::cout << "\n== 4. EcsChunk: SoA particle simulation ==\n";

    LargePoolSystem large;
    const std::vector<ComponentDesc> components = {
        {sizeof(Position), alignof(Position)},
        {sizeof(Velocity), alignof(Velocity)},
        {sizeof(Particle), alignof(Particle)},
    };

    EcsChunk chunk(large, components, 64 * 1024);
    std::cout << "  capacity=" << chunk.capacity()
              << " bytesPerEntity=" << chunk.layout().bytesPerEntity << '\n';

    std::uint32_t rng = 0x12345678u;
    while (chunk.push() != nullptr) {
        // push 后 count 已增加，用最后索引初始化各组件。
    }
    const std::size_t count = chunk.size();
    auto positions = chunk.component<Position>(0);
    auto velocities = chunk.component<Velocity>(1);
    auto particles = chunk.component<Particle>(2);

    for (std::size_t i = 0; i < count; ++i) {
        const float fx = static_cast<float>(nextRandom(rng) & 0xFFFFu) / 65535.0f;
        const float fy = static_cast<float>(nextRandom(rng) & 0xFFFFu) / 65535.0f;
        const float fz = static_cast<float>(nextRandom(rng) & 0xFFFFu) / 65535.0f;
        positions[i] = {fx * 20.0f - 10.0f, fy * 20.0f, fz * 20.0f - 10.0f};
        velocities[i] = {fx * 2.0f - 1.0f, fy * 3.0f + 0.5f, fz * 2.0f - 1.0f};
        particles[i] = {0.0f, 2.0f + fx * 2.0f, nextRandom(rng) | 0xFF000000u};
    }

    constexpr float kDt = 1.0f / 60.0f;
    constexpr int kSteps = 120;
    for (int step = 0; step < kSteps; ++step) {
        for (std::size_t i = 0; i < count; ++i) {
            auto& p = positions[i];
            auto& v = velocities[i];
            auto& part = particles[i];

            v.y -= 9.8f * kDt;      // 重力
            p.x += v.x * kDt;
            p.y += v.y * kDt;
            p.z += v.z * kDt;
            part.age += kDt;

            if (p.y < 0.0f) {       // 地面反弹
                p.y = 0.0f;
                v.y = -v.y * 0.6f;
                v.x *= 0.95f;
                v.z *= 0.95f;
            }
            if (part.age >= part.lifespan) {  // 简单重生
                part.age = 0.0f;
                p = {0.0f, 1.0f, 0.0f};
                v = {static_cast<float>(static_cast<int>(i % 7) - 3) * 0.3f,
                     2.5f, 0.1f};
            }
        }
    }

    double energy = 0.0;
    std::size_t alive = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const auto& v = velocities[i];
        energy += 0.5 * (v.x * v.x + v.y * v.y + v.z * v.z);
        if (particles[i].age < particles[i].lifespan) {
            ++alive;
        }
    }
    std::cout << "  entities=" << count << " alive=" << alive
              << " totalKineticEnergy=" << std::fixed << std::setprecision(2)
              << energy << '\n';
    std::cout << "  chunk bytes=" << chunk.chunkBytes()
              << " required=" << chunk.layout().requiredChunkBytes << '\n';
}

} // namespace

int main() {
    std::cout << "engine_memory example: mini game runtime\n\n";

    runSmallPoolDemo();
    runSlabDemo();
    runBumpArenaDemo();
    runEcsDemo();

    std::cout << "\ndone.\n";
    return 0;
}
