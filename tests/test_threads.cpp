#include "test_framework.hpp"

#include <atomic>
#include <thread>
#include <vector>

#include "engine/memory/small_pool.hpp"

namespace {

struct Payload {
    std::uint64_t a = 0;
    std::uint64_t b = 0;
    std::uint64_t c = 0;
};

} // namespace

void test_small_pool_threads() {
    using namespace engine::memory;
    SmallPoolSystem pool;

    constexpr int threadCount = 8;
    constexpr int iterations = 20000;
    std::atomic<std::uint64_t> checksum{0};
    std::atomic<int> failures{0};

    std::vector<std::thread> threads;
    threads.reserve(threadCount);
    for (int t = 0; t < threadCount; ++t) {
        threads.emplace_back([&, t] {
            std::vector<Payload*> live;
            live.reserve(256);
            for (int i = 0; i < iterations; ++i) {
                const int action = i % 5;
                if (action == 0 && live.size() < 256) {
                    auto* p = pool.create<Payload>();
                    p->a = static_cast<std::uint64_t>(t);
                    p->b = static_cast<std::uint64_t>(i);
                    p->c = p->a ^ p->b;
                    live.push_back(p);
                } else if (action == 1 && !live.empty()) {
                    Payload* p = live.back();
                    live.pop_back();
                    if (p->c != (p->a ^ p->b)) {
                        failures.fetch_add(1);
                    }
                    checksum.fetch_add(p->c, std::memory_order_relaxed);
                    // Cross-thread style release: add a temporary ref and drop both.
                    pool.addRef(p);
                    pool.release(p);
                    pool.release(p);
                } else if (action == 2) {
                    void* raw = pool.allocate(16 + (i % 200));
                    if ((reinterpret_cast<std::uintptr_t>(raw) % 16) != 0) {
                        failures.fetch_add(1);
                    }
                    pool.deallocate(raw);
                } else if (action == 3 && !live.empty()) {
                    // Transfer ownership through release/addRef on this thread.
                    Payload* p = live.back();
                    live.pop_back();
                    pool.addRef(p);
                    pool.release(p);
                    live.push_back(p);
                } else if (action == 4 && live.size() > 32) {
                    // Occasionally flush TLS cache by chunk churn.
                    pool.flushCurrentThread();
                }
            }
            for (Payload* p : live) {
                pool.release(p);
            }
        });
    }
    for (auto& th : threads) {
        th.join();
    }

    CHECK(failures.load() == 0);
    CHECK(pool.stats().liveBlocks == 0);
    CHECK(pool.stats().allocations == pool.stats().frees);
    CHECK(pool.stats().allocations > 0);
}
