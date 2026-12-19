#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <thread>
#include <vector>

#include "engine/memory/ecs_chunk.hpp"
#include "engine/memory/large_pool.hpp"
#include "engine/memory/small_pool.hpp"

namespace {

using Clock = std::chrono::steady_clock;

#if defined(_MSC_VER)
#define BENCH_NOINLINE __declspec(noinline)
#else
#define BENCH_NOINLINE __attribute__((noinline))
#endif

struct Position {
    float x, y, z, w;
};

// Kept out-of-line so the compiler always auto-vectorizes the inner loop,
// independently of how the timing helper invokes its lambda.
BENCH_NOINLINE void ecsIterate(Position* __restrict pos,
                               const Position* __restrict vel,
                               std::size_t count, int iters) noexcept {
    for (int it = 0; it < iters; ++it) {
        for (std::size_t i = 0; i < count; ++i) {
            pos[i].x += vel[i].x;
            pos[i].y += vel[i].y;
            pos[i].z += vel[i].z;
            pos[i].w += vel[i].w;
        }
    }
}

// Prevents the optimizer from eliding allocation/deallocation pairs while
// touching the returned memory so the measured path is realistic.
inline void touch(void* p, std::uint64_t v) noexcept {
    *static_cast<volatile unsigned char*>(p) =
        static_cast<unsigned char>(v);
}

template <class Fn>
double measureMedianNsPerOp(std::size_t ops, int runs, Fn&& fn) {
    fn(); // warm-up (also defeats cold-start throttling)
    std::vector<double> samples;
    samples.reserve(static_cast<std::size_t>(runs));
    for (int r = 0; r < runs; ++r) {
        const auto start = Clock::now();
        fn();
        const auto end = Clock::now();
        const double ns =
            std::chrono::duration<double, std::nano>(end - start).count();
        samples.push_back(ns / static_cast<double>(ops));
    }
    std::sort(samples.begin(), samples.end());
    return samples[samples.size() / 2];
}

// Runs `fn` with `warmups` warm-up passes and `runs` timed passes, returning
// the median nanoseconds for the whole pass.
template <class Fn>
double measureMedianNs(int runs, Fn&& fn) {
    fn();
    std::vector<double> samples;
    samples.reserve(static_cast<std::size_t>(runs));
    for (int r = 0; r < runs; ++r) {
        const auto start = Clock::now();
        fn();
        const auto end = Clock::now();
        const double ns =
            std::chrono::duration<double, std::nano>(end - start).count();
        samples.push_back(ns);
    }
    std::sort(samples.begin(), samples.end());
    return samples[samples.size() / 2];
}

// Fixed-array steady-state churn: keeps kWorkingSet blocks live and does one
// free + one alloc per iteration. No container overhead on the hot path.
template <std::size_t kWorkingSet, class AllocFn, class FreeFn>
double measureChurnNs(std::size_t ops, int runs, AllocFn alloc, FreeFn freeFn) {
    void* buf[kWorkingSet];
    for (std::size_t i = 0; i < kWorkingSet; ++i) {
        buf[i] = alloc();
    }
    const double ns = measureMedianNsPerOp(ops, runs, [&] {
        for (std::size_t i = 0; i < ops; ++i) {
            const std::size_t slot = i & (kWorkingSet - 1);
            freeFn(buf[slot]);
            buf[slot] = alloc();
            touch(buf[slot], i);
        }
    });
    for (std::size_t i = 0; i < kWorkingSet; ++i) {
        freeFn(buf[i]);
    }
    return ns;
}

// Single-block LIFO hot path (best case for the allocator).
template <class AllocFn, class FreeFn>
double measureLifoNs(std::size_t ops, int runs, AllocFn alloc, FreeFn freeFn) {
    void* p = alloc();
    const double ns = measureMedianNsPerOp(ops, runs, [&] {
        for (std::size_t i = 0; i < ops; ++i) {
            freeFn(p);
            p = alloc();
            touch(p, i);
        }
    });
    freeFn(p);
    return ns;
}

// Aggregate throughput (M ops/s) with `threadCount` threads sharing one
// allocator. Each thread keeps 256 blocks live in a fixed array.
template <class AllocFn, class FreeFn>
double measureThreadedMops(int threadCount, std::size_t opsPerThread,
                           int repeats, AllocFn alloc, FreeFn freeFn) {
    constexpr std::size_t kPerThreadWorkingSet = 256;
    double bestMops = 0.0;

    for (int rep = 0; rep < repeats; ++rep) {
        std::atomic<int> ready{0};
        std::atomic<bool> go{false};
        std::vector<std::thread> threads;
        threads.reserve(static_cast<std::size_t>(threadCount));

        for (int t = 0; t < threadCount; ++t) {
            threads.emplace_back([&, t] {
                void* buf[kPerThreadWorkingSet];
                for (std::size_t j = 0; j < kPerThreadWorkingSet; ++j) {
                    buf[j] = alloc();
                }
                ready.fetch_add(1, std::memory_order_release);
                while (!go.load(std::memory_order_acquire)) {
                    std::this_thread::yield();
                }
                for (std::size_t i = 0; i < opsPerThread; ++i) {
                    const std::size_t slot = i & (kPerThreadWorkingSet - 1);
                    freeFn(buf[slot]);
                    buf[slot] = alloc();
                    touch(buf[slot], i ^ static_cast<std::size_t>(t));
                }
                for (std::size_t j = 0; j < kPerThreadWorkingSet; ++j) {
                    freeFn(buf[j]);
                }
            });
        }

        while (ready.load(std::memory_order_acquire) < threadCount) {
            std::this_thread::yield();
        }
        const auto start = Clock::now();
        go.store(true, std::memory_order_release);
        for (auto& th : threads) {
            th.join();
        }
        const auto end = Clock::now();
        const double sec =
            std::chrono::duration<double>(end - start).count();
        const double totalOps =
            static_cast<double>(threadCount) *
            static_cast<double>(opsPerThread);
        bestMops = std::max(bestMops, totalOps / sec / 1e6);
    }
    return bestMops;
}

void printRow(const char* name, double nsPerOp, double refNs = -1.0) {
    std::cout << "  " << std::left << std::setw(42) << name << std::right
              << std::setw(9) << std::fixed << std::setprecision(2) << nsPerOp
              << " ns/op";
    if (refNs >= 0.0) {
        std::cout << "   (" << std::setw(6) << refNs << " ns/op, "
                  << std::setprecision(2) << (refNs / nsPerOp) << "x)";
    }
    std::cout << '\n';
}

} // namespace

int main() {
    using namespace engine::memory;

    const unsigned hwThreads = std::max(1u, std::thread::hardware_concurrency());
    std::cout << "engine_memory benchmark (Release, " << hwThreads
              << " logical cores)\n";
    std::cout << "median of repeated runs, fixed-array working sets, "
                 "no container overhead\n\n";

    // -----------------------------------------------------------------------
    // 1. SmallPool single-thread throughput
    // -----------------------------------------------------------------------
    std::cout << "[1] SmallPool single-thread (size = 64 bytes)\n";
    {
        SmallPoolSystem pool;
        constexpr std::size_t ops = 2'000'000;
        constexpr std::size_t kWorkingSet = 2048; // power of two

        const double poolChurn = measureChurnNs<kWorkingSet>(
            ops, 5, [&] { return pool.allocate(64); },
            [&](void* p) { pool.deallocate(p); });
        const double mallocChurn = measureChurnNs<kWorkingSet>(
            ops, 5, [] { return std::malloc(64); },
            [](void* p) { std::free(p); });
        printRow("churn 2048 live (free+alloc pair)", poolChurn, mallocChurn);

        const double poolLifo = measureLifoNs(
            ops, 5, [&] { return pool.allocate(64); },
            [&](void* p) { pool.deallocate(p); });
        const double mallocLifo = measureLifoNs(
            ops, 5, [] { return std::malloc(64); },
            [](void* p) { std::free(p); });
        printRow("LIFO 1 live (free+alloc pair)", poolLifo, mallocLifo);

        const auto st = pool.stats();
        std::cout << "  stats: allocs=" << st.allocations
                  << " frees=" << st.frees << " live=" << st.liveBlocks
                  << " peak=" << st.peakLiveBlocks
                  << " arenas=" << st.arenaBlocks
                  << " tlsRefills=" << st.tlsRefills
                  << " centralBatches=" << st.centralBatches
                  << " centralFlushes=" << st.centralFlushes << "\n\n";
    }

    // -----------------------------------------------------------------------
    // 2. SmallPool cross-bin allocation (exercises refill / bump flush)
    // -----------------------------------------------------------------------
    std::cout << "[2] SmallPool cross-bin churn (alloc 64, free 64 per bin)\n";
    {
        SmallPoolSystem pool;
        constexpr std::array<std::size_t, 6> kSizes = {16, 32, 64,
                                                       128, 256, 512};
        constexpr std::size_t kBatch = 64;
        constexpr std::size_t kCycles = 2000;
        constexpr std::size_t ops = kSizes.size() * kBatch * kCycles;
        void* batch[kBatch];

        const double ns = measureMedianNsPerOp(ops, 5, [&] {
            for (std::size_t c = 0; c < kCycles; ++c) {
                for (std::size_t sz : kSizes) {
                    for (std::size_t j = 0; j < kBatch; ++j) {
                        batch[j] = pool.allocate(sz);
                        touch(batch[j], j);
                    }
                    for (std::size_t j = 0; j < kBatch; ++j) {
                        pool.deallocate(batch[j]);
                    }
                }
            }
        });
        printRow("mixed 16..512B (batch 64 per bin)", ns);
        const auto st = pool.stats();
        std::cout << "  stats: arenas=" << st.arenaBlocks
                  << " tlsRefills=" << st.tlsRefills
                  << " centralFlushes=" << st.centralFlushes << "\n\n";
    }

    // -----------------------------------------------------------------------
    // 3. SmallPool multi-thread scaling on a shared pool
    // -----------------------------------------------------------------------
    std::cout << "[3] SmallPool multi-thread scaling (shared pool, 64 bytes)\n";
    {
        std::array<int, 5> configs = {1, 2, 4, 8, 16};
        constexpr std::size_t opsPerThread = 500'000;
        for (int tc : configs) {
            if (static_cast<unsigned>(tc) > hwThreads && tc != 1) {
                // Still show oversubscription for 2x hw only.
                if (tc > static_cast<int>(hwThreads) * 2) {
                    break;
                }
            }
            SmallPoolSystem pool;
            const double poolMops = measureThreadedMops(
                tc, opsPerThread, 2, [&] { return pool.allocate(64); },
                [&](void* p) { pool.deallocate(p); });
            const double mallocMops = measureThreadedMops(
                tc, opsPerThread, 2, [] { return std::malloc(64); },
                [](void* p) { std::free(p); });
            std::cout << "  threads=" << std::setw(2) << tc << "  pool="
                      << std::fixed << std::setprecision(2)
                      << std::setw(7) << poolMops << " Mops/s  malloc="
                      << std::setw(7) << mallocMops << " Mops/s  speedup="
                      << (poolMops / mallocMops) << "x\n";
        }
        std::cout << '\n';
    }

    // -----------------------------------------------------------------------
    // 4. LargePool slab churn
    // -----------------------------------------------------------------------
    std::cout << "[4] LargePool slab alloc/free (1 slot live)\n";
    {
        LargePoolSystem pool;
        auto slab = pool.allocateSlab(64, 64, 64);
        constexpr std::size_t ops = 2'000'000;
        const double ns = measureMedianNsPerOp(ops, 5, [&] {
            for (std::size_t i = 0; i < ops; ++i) {
                void* s = pool.allocateSlot(slab);
                touch(s, i);
                pool.freeSlot(slab, s);
            }
        });
        printRow("slab alloc/free", ns);

        const auto st = pool.stats();
        std::cout << "  stats: slabSlotsAllocated=" << st.slabSlotsAllocated
                  << " slabSlotsFreed=" << st.slabSlotsFreed << "\n";
        pool.freeChunk(slab);
        std::cout << '\n';
    }

    // -----------------------------------------------------------------------
    // 5. ECS chunk iteration bandwidth
    // -----------------------------------------------------------------------
    std::cout << "[5] ECS chunk iteration bandwidth\n";
    {
        LargePoolSystem pool;
        std::vector<ComponentDesc> descs = {
            {sizeof(Position), alignof(Position)},
            {sizeof(Position), alignof(Position)},
        };
        EcsChunk chunk(pool, descs, 256 * 1024);
        while (chunk.push() != nullptr) {
        }
        auto pos = chunk.component<Position>(0);
        auto vel = chunk.component<Position>(1);
        for (std::size_t i = 0; i < pos.size(); ++i) {
            pos[i] = {1.0f, 2.0f, 3.0f, 4.0f};
            vel[i] = {0.5f, 0.25f, 0.125f, 0.0625f};
        }
        constexpr int iters = 1000;
        const double totalNs = measureMedianNs(5, [&] {
            ecsIterate(pos.data(), vel.data(), pos.size(), iters);
        });
        const double nsPerIter = totalNs / iters;
        const double bytesPerIter =
            static_cast<double>(pos.size()) * sizeof(Position) * 2.0;
        const double gbPerSec = bytesPerIter / nsPerIter; // bytes/ns == GB/s
        std::cout << "  median: " << std::fixed << std::setprecision(2)
                  << nsPerIter << " ns/iter, " << gbPerSec << " GB/s ("
                  << pos.size() << " entities/chunk)\n";
    }

    return 0;
}
