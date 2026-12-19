# engine_memory 示例程序

`main.cpp` 是一个模拟游戏运行时的实际程序，演示：

1. **SmallPoolSystem**：引用计数对象、原始块分配、追踪式循环引用回收（`GcWorld`）。
2. **LargePoolSystem Slab**：固定大小槽位的资源记录分配与复用。
3. **LargePoolSystem Raw Chunk + Bump**：每帧 `resetChunk` 复用的顶点缓冲。
4. **EcsChunk**：SoA 布局的粒子批量模拟。

## 构建与运行

在仓库根目录执行（默认已开启 `ENGINE_MEMORY_BUILD_EXAMPLES=ON`）：

```bash
cmake -S . -B build
cmake --build build --config Release --parallel
./build/Release/engine_memory_example   # 单配置生成器通常在 build/engine_memory_example
```

Windows PowerShell 也可以：

```powershell
.\scripts\build.ps1 -Config Release
.\build\Release\engine_memory_example.exe
```
