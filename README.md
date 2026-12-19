# EngineMemory (engine_memory)

[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)

一个面向游戏引擎与实时应用的轻量级 C++ 内存池库：

- **小池（SmallPoolSystem）**：管理 `<= 512 B`、16 字节对齐的对象。线程本地
  free-list 批量分配，引用计数即时回收，并提供可选的追踪式分代循环引用回收。
- **大池（LargePoolSystem）**：管理 `> 512 B` 的连续内存块。基于 Chunk / Slab
  的缓存与几何扩容，不参与引用计数，生命周期由上层系统显式管理。
- **ECS Chunk 辅助（EcsChunk）**：在大池 Chunk 内构建 SoA 连续布局，适合批量
  实体/组件遍历。
- 零外部依赖，仅需标准库与平台虚拟内存接口；静态库交付，可直接嵌入现有
  CMake 工程。

---

## 关于 AIGC

本项目初版主体部分由作者手动编写（ `/src` 文件夹下的所有内容），
基准测试、脚本、示例 均由 DeepSeek v4.1 flash 1214 辅助生成，并且对初版架构进行微调。
*（其实是我懒）*

---

## 目录

- [特性概览](#特性概览)
- [环境要求](#环境要求)
- [构建与测试](#构建与测试)
- [嵌入到你的项目](#嵌入到你的项目)
- [快速上手](#快速上手)
- [API 概览](#api-概览)
- [并发模型](#并发模型)
- [调试、统计与配置](#调试统计与配置)
- [设计说明](#设计说明)
- [已知限制与使用约定](#已知限制与使用约定)
- [测试与基准](#测试与基准)
- [目录结构](#目录结构)
- [许可证](#许可证)

---

## 特性概览

| 能力 | 说明 |
| --- | --- |
| 小对象固定分桶 | 块大小 32–528 B（含 16 B 对象头），覆盖 ≤512 B 用户请求，无外部碎片 |
| 线程本地缓存 | TLS 侵入式 free-list + 按 bin 的 bump 切块，命中路径内联、无锁、无原子 RMW；统计为线程私有普通计数器 |
| Arena 后备 | 64 KiB 对齐的 OS Arena（每个 Arena 专用于单一 bin），线程退出自动归还缓存与未切分余量 |
| 引用计数 | 构造后 `refCount = 1`，归零立即析构并回收；支持跨线程 `release` |
| 循环引用 GC（可选） | 类型通过 `trace(GcTracer&)` 加入追踪；分代晋升、后台快照标记、宽限期延迟销毁 |
| 大对象 Chunk / Slab | 64K/128K/256K 尺寸类缓存复用；更大请求独立分配；Slab 槽位 O(1) 复用 |
| ECS SoA | 组件在 Chunk 内连续排列，`std::span<T>` 线性迭代 |
| 调试能力 | Debug 填充模式（`0xCD` / `0xDD`）、重复释放与计数溢出断言、运行时统计 |
| 工程化 | CMake 静态库目标、安装与 `find_package` 导出、构建脚本、单元测试与基准 |

---

## 环境要求

- **CMake** ≥ 3.28
- **编译器**：支持 C++20 concepts 与 `std::span` 的现代 C++ 编译器；工程在 MSVC
  下使用 `/std:c++latest` 启用最新 C++ 语言模式（已在 Visual Studio 2026 /
  MSVC 14.51 x64 上验证）。
- **平台**：Windows 使用 `VirtualAlloc` / `VirtualFree`；其他平台使用
  `posix_memalign` / `free`。
- 无第三方依赖。

---

## 构建与测试

### 使用构建脚本（推荐）

Windows PowerShell：

```powershell
# Release 构建 + 运行测试
.\scripts\build.ps1

# Debug 构建
.\scripts\build.ps1 -Config Debug

# 启用 ASan、跳过基准目标、构建后运行基准
.\scripts\build.ps1 -Config Release -Asan -NoBench -RunBench

# 清理并重新构建、安装到指定前缀
.\scripts\build.ps1 -Config Release -Clean -Install -InstallPrefix C:\libs\engine_memory
```

Windows `cmd.exe`（参数转发给 `build.ps1`）：

```bat
scripts\build.bat -Config Release
```

Linux / macOS / Git Bash：

```bash
./scripts/build.sh                       # Release + tests
./scripts/build.sh --config Debug
./scripts/build.sh --asan --no-bench
./scripts/build.sh --clean --install --prefix /opt/engine_memory
./scripts/build.sh --run-bench
```

`build.ps1` / `build.sh` 支持的主要选项：

| PowerShell | Shell | 说明 |
| --- | --- | --- |
| `-Config` | `-c/--config` | `Debug` / `Release` / `RelWithDebInfo` / `MinSizeRel` |
| `-BuildDir` | `-b/--build-dir` | 构建目录，默认 `build` |
| `-Generator` | `-g/--generator` | 指定 CMake 生成器，例如 `"Visual Studio 18 2026"`、`Ninja` |
| `-Architecture` | `-a/--arch` | Visual Studio 生成器平台，默认 `x64` |
| `-Asan` | `--asan` | 开启 AddressSanitizer（MSVC 下自动移除 `/RTC1`） |
| `-NoTests` | `--no-tests` | 不构建/运行测试 |
| `-NoBench` | `--no-bench` | 不构建基准 |
| `-Clean` | `--clean` | 构建前删除构建目录 |
| `-Install` | `--install` | 构建后执行 `cmake --install` |
| `-InstallPrefix` | `-p/--prefix` | 安装前缀 |
| `-RunBench` | `--run-bench` | 构建后运行基准程序 |

### 手动构建

```bash
cmake -S . -B build
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
./build/Release/engine_memory_bench.exe   # 单配置生成器路径可能不同
```

CMake 选项：

| 选项 | 默认 | 说明 |
| --- | --- | --- |
| `ENGINE_MEMORY_BUILD_TESTS` | `ON` | 构建 `engine_memory_tests` 并注册 CTest |
| `ENGINE_MEMORY_BUILD_BENCH` | `ON` | 构建 `engine_memory_bench` |
| `ENGINE_MEMORY_ASAN` | `OFF` | 开启 AddressSanitizer |
| `ENGINE_MEMORY_INSTALL` | `ON` | 生成安装与 `find_package` 导出规则 |

MSVC 注意事项：

- 工程统一设置 `CMAKE_MSVC_RUNTIME_LIBRARY` 为 `/MD[d]`，避免 `/MT` 与 `/MD`
  混用导致跨模块释放问题。若宿主工程已有统一 CRT 配置，可在引入本库前设置该
  变量。
- `/RTC1` 与 `/fsanitize=address` 互斥；`-DENGINE_MEMORY_ASAN=ON` 会自动从
  Debug 标志中移除 `/RTC1`。使用 ASan 需安装对应架构的 MSVC ASan 运行时组件。

---

## 嵌入到你的项目

库以静态库 `engine_memory` 交付，导出目标别名为
`engine_memory::engine_memory`。注意：目标本身的编译标准不会强制传递给宿主，
请确保使用本库的翻译单元启用 C++20 concepts 支持（MSVC 推荐 `/std:c++latest`，
GCC/Clang 推荐 `-std=c++20` 或更高）。

### 方式一：`add_subdirectory`

```cmake
add_subdirectory(third_party/engine_memory)
target_link_libraries(my_engine PRIVATE engine_memory::engine_memory)
```

不想构建测试和基准时：

```cmake
set(ENGINE_MEMORY_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ENGINE_MEMORY_BUILD_BENCH OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/engine_memory)
```

### 方式二：`FetchContent`

```cmake
include(FetchContent)
FetchContent_Declare(
    engine_memory
    GIT_REPOSITORY https://example.com/your-org/engine_memory.git
    GIT_TAG v0.1.0
)
set(ENGINE_MEMORY_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ENGINE_MEMORY_BUILD_BENCH OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(engine_memory)

target_link_libraries(my_engine PRIVATE engine_memory::engine_memory)
```

### 方式三：安装后 `find_package`

```bash
cmake -S . -B build -DCMAKE_INSTALL_PREFIX=/path/to/prefix
cmake --build build --config Release --parallel
cmake --install build --config Release
```

```cmake
find_package(engine_memory CONFIG REQUIRED)
target_link_libraries(my_engine PRIVATE engine_memory::engine_memory)
```

可通过 `-DCMAKE_PREFIX_PATH=/path/to/prefix` 指定查找路径。仅需包含头文件时：

```cpp
#include <engine/memory/memory_pool.hpp>
```

---

## 快速上手

### 小池：原始分配与引用计数对象

```cpp
#include <engine/memory/small_pool.hpp>

using namespace engine::memory;

SmallPoolSystem pool;

// 原始块（<=512 B，对齐 <=16 B）；必须与 deallocate 配对，不调用析构
void* raw = pool.allocate(128);
pool.deallocate(raw);

struct ScriptObject {
    int id;
    explicit ScriptObject(int v) : id(v) {}
};

// 引用计数对象：构造完成时 refCount == 1
ScriptObject* obj = pool.create<ScriptObject>(42);
pool.addRef(obj);                          // 增加强引用
pool.release(obj);                          // 减一
pool.release(obj);                          // 归零：析构并回收块
```

### 小池：循环引用回收

只有提供 `trace(GcTracer&)` 的类型才会被纳入循环引用追踪；普通引用计数类型
完全不进入 GC 注册表，没有额外开销。

```cpp
#include <engine/memory/gc.hpp>
#include <engine/memory/small_pool.hpp>

using namespace engine::memory;

struct Node {
    Node* next = nullptr;
    void trace(GcTracer& tracer) {
        tracer.edge(next); // 每个对象持有的强引用都必须且只能报告一次
    }
};

SmallPoolSystem pool;
GcWorld& gc = GcWorld::instance();

// 使用追踪对象的工作线程需要注册，并在帧/任务安全点周期调用 safepoint()
gc.registerMutatorThread();

Node* a = pool.create<Node>();
Node* b = pool.create<Node>();
a->next = b; pool.addRef(b);
b->next = a; pool.addRef(a);
pool.release(a);
pool.release(b);        // 此时 a、b 构成环，refCount 均为 1

// 同步回收：内部会暂停其他已注册的 mutator，标记后立即销毁可达性判定为垃圾的环
gc.collectNow();

// 异步回收：后台线程周期快照并标记，主线程在安全点调用 pumpGc() 执行析构
gc.startBackground(std::chrono::milliseconds(100), /*graceRounds=*/1);
// ... 主循环中：
gc.safepoint();
gc.pumpGc();
gc.stopBackground();

gc.unregisterMutatorThread();
```

对象的 `trace` 应当遍历对象持有的所有强引用（例如 `Ref<T>` 或已 `addRef` 的
裸指针）。外部强引用体现为 `refCount` 大于被登记的入边数，GC 会自动将其视为
根，不会误回收；因此无需手工维护根表。

### 大池：Chunk、Slab 与 Bump

```cpp
#include <engine/memory/large_pool.hpp>

using namespace engine::memory;

LargePoolSystem large;

// 整块获取（连续内存，不构造对象）
LargeChunkHandle chunk = large.allocateChunk(64 * 1024, 64, ChunkKind::Raw);
void* p = large.bumpAlloc(chunk, 256, 64); // Chunk 内线性分配
large.resetChunk(chunk);                   // 复用前重置 bump 游标
large.freeChunk(chunk);                    // 由所有者显式归还

// Slab：分配固定大小槽位，按多线程独占 Chunk 的方式使用
LargeChunkHandle slab = large.allocateSlab(/*slotSize=*/64, /*align=*/64,
                                            /*minSlots=*/32);
while (void* slot = large.allocateSlot(slab)) {
    // 使用 slot ...
    large.freeSlot(slab, slot);
}
large.freeChunk(slab);
```

`allocateSlot/freeSlot/bumpAlloc/resetChunk` 针对已独占的 Chunk，不加锁；同一
Chunk 不应被多个线程同时修改。`allocateChunk/freeChunk/allocateSlab` 线程安全。

### ECS SoA Chunk

```cpp
#include <engine/memory/ecs_chunk.hpp>

using namespace engine::memory;

struct Position { float x, y, z, w; };
struct Velocity { float x, y, z, w; };

LargePoolSystem large;
std::vector<ComponentDesc> components = {
    {sizeof(Position), alignof(Position)},
    {sizeof(Velocity), alignof(Velocity)},
};

EcsChunk chunk(large, components, /*chunkBytes=*/64 * 1024);
while (chunk.push() != nullptr) {
    // 添加实体
}

auto positions = chunk.component<Position>(0);
auto velocities = chunk.component<Velocity>(1);
for (std::size_t i = 0; i < chunk.size(); ++i) {
    positions[i].x += velocities[i].x;
    // ...
}
```

组件数组连续存放且按组件对齐要求对齐，可直接使用 `std::span` 进行线性遍历或
按 Chunk 粒度切分并行任务。`EcsChunk` 析构时自动把 Chunk 归还给大池。

---

## API 概览

### `SmallPoolSystem`

```cpp
void* allocate(std::size_t size, std::size_t alignment = alignof(std::max_align_t));
void  deallocate(void* ptr) noexcept;

template <class T, class... Args>
T* create(Args&&... args);          // 分配 + 构造 + refCount=1（可选 GC 注册）

void addRef(void* ptr) noexcept;
void release(void* ptr) noexcept;
std::uint32_t refCount(const void* ptr) const noexcept;

bool owns(const void* ptr) const noexcept;
SmallPoolStats stats() const noexcept;
void flushCurrentThread();
```

约束：

- `size <= 512`，`alignment` 必须为 2 的幂且 `<= 16`；非法参数抛出
  `std::invalid_argument`，OS 分配失败抛出 `std::bad_alloc`。
- `deallocate` 仅用于 `allocate` 返回的指针，不调用析构函数，标记 `noexcept`。
- `create<T>` 要求 `sizeof(T) <= 512` 且 `alignof(T) <= 16`。

### `GcWorld`

```cpp
static GcWorld& instance();

void registerMutatorThread();
void unregisterMutatorThread() noexcept;
void safepoint();

GcStats collectNow();                         // 同步 STW 完整回收（含析构）
void startBackground(std::chrono::milliseconds interval,
                     std::uint32_t graceRounds = 1);
void stopBackground();
std::size_t pumpGc();                         // 主线程/安全点执行到期垃圾析构

void setConfig(GcConfig cfg);
GcConfig config() const;
GcStats stats() const;
std::size_t liveTracedObjects() const;
std::size_t pendingFinalizeCount() const;
```

`GcConfig`：

```cpp
struct GcConfig {
    std::uint32_t promotionAge = 2; // 存活多少轮后允许作为环垃圾回收
    std::uint32_t graceRounds = 1;  // 后台回收的宽限轮数
};
```

### `LargePoolSystem`

```cpp
LargeChunkHandle allocateChunk(std::size_t minBytes,
                               std::size_t alignment = 64,
                               ChunkKind kind = ChunkKind::Raw);
LargeChunkHandle allocateSlab(std::size_t slabObjectSize,
                              std::size_t alignment = 16,
                              std::size_t minSlots = 1,
                              std::size_t preferredChunkBytes = 64 * 1024);
void freeChunk(LargeChunkHandle handle) noexcept;

void* allocateSlot(LargeChunkHandle handle) noexcept;
void  freeSlot(LargeChunkHandle handle, void* slot) noexcept;
std::size_t slabFreeSlots(LargeChunkHandle handle) const noexcept;

void* bumpAlloc(LargeChunkHandle handle, std::size_t bytes,
                std::size_t alignment = 16) noexcept;
void resetChunk(LargeChunkHandle handle) noexcept;

std::size_t chunkCapacity(LargeChunkHandle handle) const noexcept;
LargePoolStats stats() const noexcept;
void releaseAll() noexcept;
```

`ChunkKind`：`Raw`（通用连续块）、`Slab`（等长槽位）、`Ecs`（SoA 用途）。
`LargeChunkHandle` 是轻量句柄，不拥有资源；生命周期由调用方管理。

### 统计结构

`SmallPoolStats` 包含：分配次数、释放次数、活动块数、峰值、Arena 块数、
TLS refill 次数、Central 批量搬运/回吐次数。

小池统计为线程私有普通计数器累加，在 `flushCurrentThread()`、线程退出、
`stats()` 或池析构时汇总进核心原子量；因此 `stats()` 对调用线程与已退出
线程精确，其他仍存活线程的未同步增量会在其下次同步时体现（峰值在并发下
为近似上界）。

`LargePoolStats` 包含：Chunk 获取/归还/复用次数、活动 Chunk 数与字节数、
OS 分配次数、Slab 槽位分配/释放次数。

`GcStats` 包含：回收轮次、扫描对象数、已回收对象数、resurrection 撤销次数、
待销毁队列长度。

---

## 并发模型

| 路径 | 同步策略 | 复杂度 |
| --- | --- | --- |
| 小池 TLS free-list 分配/释放 | 无锁（线程私有） | O(1) 内联 |
| 小池按 bin 的 Bump 切块 | 无锁（线程私有） | O(1) |
| TLS ↔ Central 批量搬运 | 每 bin 一把短临界区 `std::mutex`，整链 O(1) 拼接，低频 | 摊销 O(1) |
| Central → 新 Arena | 全局锁 + `VirtualAlloc`，极低频 | 摊销 O(1) |
| 引用计数 `addRef` / `release` | 原子操作（`relaxed` / `release` + 末次 `acquire` fence） | O(1) |
| GC 快照阶段 | 已注册 mutator 在安全点暂停 | 后台异步 |
| GC 标记阶段 | 对快照数据离线执行，与 mutator 并发 | 后台异步 |
| GC 析构/清扫 | 主线程 `pumpGc()` 内暂停其他已注册 mutator | 低频 |
| 大池 `allocateChunk`/`freeChunk` | 每尺寸类一把 `std::mutex` | O(1) 均摊 |
| 大池 Chunk 内操作（Slab/Bump） | 无锁，要求 Chunk 独占 | O(1) |
| ECS Chunk 遍历 | 无锁（独占或只读共享） | O(n) 连续访问 |

线程退出时，线程本地缓存的空闲块和 Bump 余量会自动归还 Central；销毁
`SmallPoolSystem` 时必须确保没有其他线程仍在使用该池。`GcWorld` 是进程级单例，
所有使用追踪对象的线程应先调用 `registerMutatorThread()`，并保证在 GC 启动时
能周期性到达 `safepoint()`（例如每帧/每个任务批次一次），否则暂停请求会等待到
超时后跳过该轮回收。

---

## 调试、统计与配置

- **Debug 构建**通过 `ENGINE_MEMORY_DEBUG=1` 启用块填充：新分配填充 `0xCD`，
  释放填充 `0xDD`，便于发现未初始化读取和 use-after-free。
- Release 构建默认关闭填充（`ENGINE_MEMORY_DEBUG=0`），热路径不写调试字节。
- 重复 `release`、引用计数溢出、对正在 finalize 的对象 `addRef` 在 Debug 下
  触发断言。
- `SmallPoolConfig` 可调整 TLS 批量 refill 大小与回吐阈值：

```cpp
SmallPoolConfig cfg;
cfg.refillBatch = 64;
cfg.flushThreshold = 512;
SmallPoolSystem pool(cfg);
```

- 所有统计接口返回快照，不阻塞分配热路径。

---

## 设计说明

### 小池

1. **分桶**：总块大小（包含 16 B 对象头）为
   `32, 48, 64, 80, 96, 128, 160, 192, 256, 320, 384, 448, 512, 528` 字节，
   覆盖 `<= 512 B` 请求。`sizeToBin` 使用 16 B 粒度的常量查表，一次读取完成
   映射。固定分桶没有外部碎片，内部碎片由请求大小与 bin 的差值决定。
2. **对象头**：16 字节，含类型擦除析构函数指针、`std::atomic<uint32_t>` 引用
   计数、bin 索引、代标记与标志位。块大小均为 16 的倍数，因此对象头之后的
   payload 始终 16 B 对齐。
3. **Arena 与 free-list 协同**：每个 bin 在线程本地独立维护 free-list 与
   bump 区间。分配热路径（内联）依次尝试：free-list 弹出 → bump 区间切块 →
   慢路径（从 Central 批量取块或申请新的 64 KiB Arena）。新内存直接推进
   bump 游标，不写 next 指针；切换 bin 不再 flush 整块 Arena。只有
   `flushCurrentThread()`、线程退出或池析构时，未切分余量才物化并整链归还
   Central。块从不直接归还 OS，而是跨线程/跨 Arena 复用。
4. **引用计数为主**：引用计数归零立即析构并回收，保证确定性的生命周期；GC
   仅作为循环引用的兜底。
5. **分代循环回收**：每轮存活对象晋升一代；只有晋升到阈值代数的不可达环才
   进入垃圾候选，以缩小扫描与销毁范围。GC 对象必须显式提供 `trace`，因此
   普通引用计数类型不承担任何 GC 成本。

### 大池

- Chunk 大小类为 64 KiB / 128 KiB / 256 KiB；每类维护空闲链表，空时按
  `1, 2, 4, 8` 几何批量向 OS 申请，后续直接复用。
- 超出 256 KiB 的请求分配独立 Chunk，`freeChunk` 时归还 OS 并停止追踪。
- Chunk 起始地址按 `max(alignment, 64 KiB)` 对齐，数据区偏移再按请求对齐，
  保证 SoA 各组件数组满足自身对齐要求。
- Slab 在数据区初始化侵入式 free-list；Raw/Ecs 使用 bump 游标。
- 大池不介入对象生命周期：谁申请 Chunk，谁负责在销毁实体/卸载资源/结束帧时
  调用 `freeChunk`。大池块不会进入小池的引用计数或 GC。

---

## 已知限制与使用约定

- **GC 的 trace 必须准确**：每个强引用恰好报告一次，且不能遗漏外部可达引用
  的边。若报告了不存在的入边，GC 会保守地视为不一致根而不回收。
- **GC 不保证即时性**：后台回收可能需要数轮检测才会回收环；对延迟敏感的
  对象应优先通过层级所有权、弱引用或显式断开环来管理生命周期。
- **GC 析构约束**：GC 触发的析构函数不得反向创建指向同一环内对象的强引用；
  析构执行期间会先暂停其他已注册 mutator。
- **快照与并发修改**：后台标记基于快照；快照后到销毁前如果 mutator 对图中
  引用做了净变化为零的重排，旧快照可能过期。若使用后台 GC，请在安全点驱动
  对象图变更，或在关键路径显式避免环。
- **线程注册**：使用追踪对象的线程必须注册为 mutator 并周期调用 `safepoint()`；
  未注册线程并发修改追踪对象图不受保护。未使用 GC 追踪类型的线程无需注册。
- **池生命周期**：`SmallPoolSystem` 析构前需确保其他线程不再使用该池；线程
  退出时会自动归还其 TLS 缓存。`LargePoolSystem::releaseAll()` 后所有旧句柄
  立即失效。
- **Chunk 独占**：同一大池 Chunk 的 `allocateSlot/freeSlot/bumpAlloc/resetChunk`
  不可跨线程并发调用；`allocateChunk/freeChunk` 本身线程安全。
- **小池对齐上限**：`alignof(T) > 16` 的类型请使用大池；`allocate`/`create`
  会拒绝超限请求。
- **Debug 填充与 GC**：填充仅作用于 payload；若你把对象指针放入追踪对象，
  请使用强引用语义（`addRef`），否则 GC 无法识别所有权。

---

## 测试与基准

测试目标 `engine_memory_tests` 覆盖：

- 小池各尺寸分配/释放往返、16 B 对齐、指针有效性、复用与统计
- 引用计数 `addRef/release`、恰好一次析构、构造异常安全
- 多线程并发分配释放、跨线程 release、TLS 缓存 flush 与配额回收
- GC 环回收、外部根保护、后台异步回收与 `pumpGc()` 宽限期流程
- 大池 Chunk 缓存复用、独立大块、Slab 槽位、bump/reset
- ECS SoA 偏移对齐、容量计算与连续遍历

基准目标 `engine_memory_bench` 报告（预热 + 多次取中位数、固定数组工作集）：

- 小池单线程分配/释放吞吐（稳态 churn 与 LIFO 热路径，与 `malloc/free` 对比）
- 小池跨 bin 混合尺寸分配/释放吞吐
- 小池多线程共享池扩展性（1/2/4/8/16 线程，与 `malloc/free` 对比）
- 大池 Slab 分配/释放延迟
- ECS Chunk 迭代带宽

本机 Release 示例（MSVC 14.51 x64，受主机负载影响仅作量级参考）：

```
small_pool churn (64 B):      ~15–17 ns/op (malloc/free ~60–80 ns/op, ~4–5x)
small_pool cross-bin:         ~15–18 ns/op
small_pool 8-thread shared:   ~120–270 Mops/s (malloc/free ~25–48 Mops/s)
large_pool slab alloc/free:   ~15–20 ns/op
ecs iteration:                ~9–18 GB/s (~9k entities / 256 KiB chunk)
```

---

## 目录结构

```
engine_memory/
├── CMakeLists.txt
├── LICENSE
├── README.md
├── cmake/
│   └── engine_memoryConfig.cmake.in
├── include/engine/memory/
│   ├── config.hpp          尺寸分桶、常量与对齐工具
│   ├── object_header.hpp   16 B 对象头与 free-list 节点
│   ├── platform.hpp        OS 内存分配抽象
│   ├── small_pool.hpp      小池与引用计数对象 API
│   ├── gc.hpp              GcWorld / GcTracer / GcTraceable
│   ├── large_pool.hpp      大池 Chunk / Slab / Bump API
│   ├── ecs_chunk.hpp       SoA ECS Chunk
│   └── memory_pool.hpp     汇总头
├── src/                    对应实现
├── tests/                  单元测试与多线程压力测试
├── bench/                  基准程序
└── scripts/
    ├── build.ps1           Windows PowerShell 构建脚本
    ├── build.bat           cmd.exe 包装脚本
    └── build.sh            Bash 构建脚本
```

---

## 许可证

本项目基于 [MIT License](LICENSE) 发布。你可以自由使用、修改、分发和再许可，
只需保留版权与许可声明。
