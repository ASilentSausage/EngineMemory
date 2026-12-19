#include "test_framework.hpp"

void test_small_pool_basic();
void test_small_pool_refcount();
void test_small_pool_threads();
void test_gc_cycle_reclaimed();
void test_gc_root_not_reclaimed();
void test_gc_background();
void test_large_pool_chunks();
void test_large_pool_slab();
void test_ecs_chunk();

int main() {
    test::run("small_pool_basic", &test_small_pool_basic);
    test::run("small_pool_refcount", &test_small_pool_refcount);
    test::run("small_pool_threads", &test_small_pool_threads);
    test::run("gc_cycle_reclaimed", &test_gc_cycle_reclaimed);
    test::run("gc_root_not_reclaimed", &test_gc_root_not_reclaimed);
    test::run("gc_background", &test_gc_background);
    test::run("large_pool_chunks", &test_large_pool_chunks);
    test::run("large_pool_slab", &test_large_pool_slab);
    test::run("ecs_chunk", &test_ecs_chunk);

    std::cout << "\nChecks: " << test::g_checks
              << ", Failures: " << test::g_failures << "\n";
    return test::g_failures == 0 ? 0 : 1;
}
