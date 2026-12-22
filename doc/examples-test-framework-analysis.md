# examples 代码复用与统一测试框架——分析设计报告

> 范围：`examples/`（48 个示例，约 23,083 行 C++）、`examples/common/`、`extensions/`、顶层 CMake
> 方法：文件规模统计 + 入口/参数/循环/调试埋点的模式检索 + 代表性示例逐段阅读
> 日期：2026-12-21

---

## 0. 摘要

`examples/` 的**教学复杂度**是合理的，但**工程样板**高度重复，且已有大量手工调试钩子却没有任何自动执行层：

- 48 个 `testN.cpp` 共 **23,083 行**，其中 `breakout` 1,841 行、`csm` 884 行、`physically_based_bloom` 825 行；
- 48 个完全相同的 `main()`（try/catch → `test(argc, argv)`）、**30 个 `Options` 结构体、32 份 `parseOptions`**；
- 48 处 `RenderManager::Create` + `DrawFrameSequence`、47 处 `while (!window.shouldClose())` 手写帧循环；
- 35 个示例使用 `ImageDump`，`--dump` / `--verify` / `--stats` / `--resize-after` 等标志出现 176 次，但 **`add_test` / `enable_testing` 为 0**；
- 共享的 `DebugCaptureOptions`（`extensions/debug/ImageDump.h`）只有 **2 个示例**在用；
- 47 个示例使用墙钟时间（`glfwGetTime` 经 `processInputEvents(float&)`），测试不可复现。

结论：**缺的不是调试能力，而是「统一的宿主 + 参数 + 执行 + 断言 + 回归」层**。建议分三层落地：`examples/common` 提供宿主 / CLI / 帧循环，`extensions/debug` 提供图像比较与报告，`src/` 只做一处小而真实的核心增强（验证层错误计数）。

---

## 1. 现状量化

### 1.1 规模分布（`wc -l examples/*/test*.cpp`）

| 区间 | 示例 |
|---|---|
| >800 行 | breakout(1841)、csm(884)、physically_based_bloom(825) |
| 600–800 | skeletal_animation(712)、heightmap_terrain(659)、raytracing_reflections(653)、shadow_mapping(645)、point_shadow(622)、ssao(608)、ray_query(607)、pipeline_statistics(603)、text_rendering(597) |
| 400–600 | raytracing_sbtdata(574)、scene_graph(559)、bloom(550)、model_formats(548)、raytracing_callable(546)、raytracing_shadows(534)、model_loading(533)、subpasses(525)、raytracing_basic(515)、raw2rgb(513) |
| 200–400 | 其余 20 个 |
| <200 | simplest(138)、geometryshader(203)、texture(207)、texturearray(209) |

### 1.2 重复模式统计

| 模式 | 数量 | 说明 |
|---|---|---|
| `int main` try/catch → `test` | 48/48 | 每份约 10 行，形态完全一致 |
| `struct Options` | 30 | 字段高度相似：`dump/dumpAfter/frames/verify/stats/resizeAfter/...` |
| `parseOptions` | 32 | 各自手写 `for (i = 1..argc)`，无共享解析器 |
| `RenderManager::Create` | 48 | 生命周期入口统一，但宿主代码重复 |
| `DrawFrameSequence` | 48 | 循环结构一致 |
| `while (!window.shouldClose())` | 47 | 例外是 compute-only 的 `compute_raytracing` |
| 使用 `ImageDump` | 35 | dump 编排各写各的 |
| `--dump` / `--verify` / `--stats` / ... 引用 | 176 | 语义、默认值、退出行为不一致 |
| `--verify` 示例 | 17 | 断言风格各异（counter / readback / 像素 / 区域均值） |
| `--resize-after` | 6 | 脚本化 resize 未普及 |
| `DebugCaptureOptions` 用户 | 2 | 共享选项已存在但采用率极低 |
| 墙钟时间 | 47 | 动画 / 相机依赖 `glfwGetTime`，回归不可复现 |
| `add_test` / `enable_testing` | **0** | 没有任何 CTest 集成 |

### 1.3 已存在的共享设施（说明「能复用」不是空想）

| 层 | 内容 |
|---|---|
| `examples/common` | `Geometry.h`、`RenderCommon.h`、`AttachmentDetailConfig.h`、`DescriptorLayoutConfig.h`、`VertexInputStateConfig.h`、`ComputeLayoutConfig.h`、`DebugViewMode.h`、`Frustum.h`、`UIOverlay.h`、`TextLayout.h`、`FontAtlas.*`、`GLFWwindow.*` |
| `extensions/` | `debug/ImageDump`、`interaction/{Input,Camera,CameraController}`、`model/*`、`texture/*`、`raytracing/*` |
| CMake | `vulkan_compile_shader`（175 次调用）、`add_render_example`、单一 `example_common` 静态库、`frameworkExtensions` |
| 核心 | `EventManager`、`LoopSequence`、`IRenderPass` / `BasicRenderPass`、`ImageReadback`、`GraphicsDebugger` |

> 结论：**底层复用已经做得不错，重复集中在「示例宿主层」**——入口、选项、帧循环、dump/verify 编排。

---

## 2. 示例的共性解剖

### 2.1 目标功能分类

| 类别 | 示例 | 测试关注点 |
|---|---|---|
| 基础渲染 | simplest、texture*、multi-lighting、instancing、gamma | 能否跑通、像素语义 |
| 多 pass / 延迟 | gbuffer、deferred、ssao、hdr、bloom、pbr_bloom、oit、subpasses、stencil | 中间目标内容、跨 pass 一致性、resize 重建 |
| 阴影 / 地形 | shadow_mapping、point_shadow、csm、heightmap_terrain、terraintessellation | 深度 / 级联层、几何正确性 |
| 模型 / 动画 | gltf*、model_loading、model_formats、skeletal_animation、scene_graph | CPU 解析、VBO 回读、骨骼边界 |
| 计算 | particle、compute_shader、compute_raytracing | SSBO / 存储图像回读、屏障 |
| 查询 / 统计 | occlusion_query、pipeline_statistics | 计数器精确值 |
| 光追 | raytracing_*、ray_query | 能力探测、像素探针、阴影 / 反射开关差分 |
| 交互 / 游戏 | breakout、text_rendering、pipeline_statistics UI | 输入快照、确定性、文字布局 |

### 2.2 数据准备

| 方式 | 示例 | 可复用点 |
|---|---|---|
| 程序化几何 | 多数基础示例（`Geometry.h`） | 已共享 |
| 模型文件 | gltf / model_loading / model_formats / skeletal / scene_graph | `ModelLoader` 注册表 + `assets/` 根路径 |
| 纹理 / KTX | texture*、parallax、oit | `TextureLoader` / `KtxLoader` |
| 字体 | text_rendering、pipeline_statistics UI | `FontAtlas`（FreeType 可选） |
| 运行时生成 | particle、breakout 关卡 | 固定种子即可确定 |

数据侧的缺口只有两个：**资产清单没有声明**（示例各自拼接 `assets/...` 路径），以及**能力依赖没有统一门控**（FreeType / assimp / 光追扩展）。

### 2.3 绘制流程（48 个示例的共同骨架）

```
GLFWwindow(w, h, camera)
→ RenderManager::Create(window, MAX_FRAMES_IN_FLIGHT)
→ 创建 layout / asset / pipeline / render pass
→ sequence = mgr->DrawFrameSequence()
→ while (!window.shouldClose()) {
    window.processInputEvents(currentTime)      // 墙钟
    frames[frame].wait / reset
    sequence.beginFrame(imageIndex)
    recordPass(...) / compute dispatch
    sequence.submitFrame()
    if (!sequence.presentFrame()) continue      // resize / out-of-date
    window.swapBuffers()
}
```

共同点：生命周期、录制、提交、present、resize 处理完全同构；差异只在「录制什么」。

### 2.4 调试埋点（已有能力）

| 埋点 | 实现 | 采用 |
|---|---|---|
| Debug View | `DebugViewMode.h` + 各 shader push constant | 多 pass 示例 |
| PPM dump | `extensions/debug/ImageDump` + `ImageReadback` | 35 个 |
| `--verify` | 各示例手写断言 | 17 个 |
| `--stats` | 打印计数器 / 帧数 / 状态 | 少量 |
| `--resize-after` | 脚本化 `window.resize()` | 6 个 |
| `--capture/--view` | `DebugCaptureOptions` | 2 个 |
| Validation Layer | `GraphicsDebugger` 只打印，不计数 | 全部 |

**核心问题**：这些钩子没有统一的触发时机、退出码和结果汇总，CI 无法使用；`DebugCaptureOptions` 已经示范了共享 CLI 的形态，但没有被推广。

---

## 3. 可复用性分析

### 3.1 仍重复的样板（按收益排序）

| # | 重复块 | 出现 | 估算行数 | 风险 |
|---|---|---|---|---|
| 1 | `main()` try/catch 包装 | 48 | ~480 | 低 |
| 2 | `Options` + `parseOptions` | 30/32 | ~1,500 | 中：默认值 / 错误信息不一致 |
| 3 | dump/verify/stats 编排 | ~35 | ~1,000–1,400 | 中：语义已分叉（如默认帧数 bug） |
| 4 | 帧循环 + present/resize 处理 | 48 | ~1,000 | 中：`continue` / `break` 时序易错 |
| 5 | 窗口 / 相机 / 初始 resize 设置 | 48 | ~300 | 低 |
| 6 | 调试按键（0–9、P）分发 | 多 pass 示例 | ~300 | 低 |
| 7 | 资产路径拼接与存在性检查 | 24 | ~200 | 中：违反 Stop & Ask 规范的风险 |

保守估计可消除 **3,500–4,500 行**（15–20%），且更重要的是**语义统一**，而不是行数。

### 3.2 为什么历史上没有复用

1. 示例是从不同来源逐个迁移的（LearnOpenGL / SaschaWillems / Vulkan-Samples / guest2022），每次都「先把画面跑出来」；
2. 没有测试约束，重复代码不会立刻付出代价；
3. 每个示例的调试需求不同，复制最快；
4. 缺少一个「示例宿主」层——`examples/common` 目前只有数据 / 配置工具，没有执行工具。

### 3.3 可复用的边界

**应该复用**：入口、CLI、帧循环骨架、dump/verify 编排、退出码、测试报告、资产清单、能力门控。

**不应复用**：Vulkan 资源创建顺序、pass 的录制内容、shader 绑定、教学注释——这些是示例的价值所在。

---

## 4. 统一测试框架设计

### 4.1 设计原则

1. **不隐藏 Vulkan**：宿主只接管生命周期与样板，示例仍显式写 setup / record；
2. **确定性优先**：固定时间步、固定帧数、固定种子、隐藏窗口、脚本化输入；
3. **钩子可选**：compute-only / 光追 / 游戏循环都能接；
4. **失败可定位**：每条断言输出 `[verify] name...PASS/FAIL`，退出码可被 CI 消费；
5. **能力可跳过**：缺 RT / 几何 / 细分 / FreeType / assimp 时返回 skip 而不是 fail；
6. **零三方依赖**：测试框架只依赖 std + 现有 `extensions`。

### 4.2 分层架构

```
examples/common/          ← 示例宿主（新增）
  ExampleHarness.h/.cpp   // Run(argc, argv, factory)：入口、异常、退出码
  CommandLine.h/.cpp      // 共享 + 自定义参数解析
  FrameRunner.h/.cpp      // 帧循环、resize/present、固定步长
  VerifyContext.h         // check/区间/像素/回读/计数器断言
  CapabilityGate.h        // 设备/扩展/资产可用性 → skip

extensions/debug/         ← 比较与报告（新增，零三方）
  ImageCompare.h/.cpp     // PPM/字节比较、均值/最大差、ROI、哈希
  TestReport.h/.cpp       // 控制台 + JSON/JUnit

src/                      ← 仅一处核心增强
  GraphicsDebugger        // validation 错误/警告计数与查询

cmake/render_test.cmake   // add_render_test(...) → add_test + 标签
```

### 4.3 CLI 规范（共享标志）

| 标志 | 语义 | 默认 |
|---|---|---|
| `--frames N` | 有界运行帧数（与 `--verify/--dump/--stats` 任一组合时有界） | 交互 |
| `--width/--height` | 窗口 / 交换链尺寸 | 800×600 |
| `--hidden` | 隐藏窗口（仍需 surface） | 关闭 |
| `--fixed-dt S` | 固定时间步（替代 `glfwGetTime`） | 关闭 |
| `--seed N` | 随机种子 | 0 |
| `--resize-after N --resize WxH` | 脚本化 resize | 关闭 |
| `--dump --dump-after N --dump-dir D` | dump 指定帧并退出 | 关闭 |
| `--capture N --view I` | 吸收现有 `DebugCaptureOptions` | 关闭 |
| `--verify` | 运行断言，失败返回 1 | 关闭 |
| `--stats` | 打印 `[stats] k=v` | 关闭 |
| `--golden DIR [--tolerance T] [--update-golden]` | 金图比较 | 关闭 |
| `--strict-validation` | 有任何 validation error 即失败 | 测试模式默认开 |
| `--json PATH` | 机器可读报告 | 关闭 |

解析器提供 `onCustom(name, handler)`，示例只注册自己的标志（如 `--lights`、`--model`），不再各写 `for / else if`。

### 4.4 宿主与钩子接口（草案）

```cpp
namespace examples {

struct RunOptions {
    uint32_t width = 800, height = 600;
    uint32_t frames = 0;                // 0 = 交互
    bool hidden = false, verify = false, dump = false;
    float fixedDt = 0.0f;               // >0 时启用确定性时钟
    uint32_t seed = 0;
    std::optional<std::pair<uint32_t, uint32_t>> resizeAfter;
    std::filesystem::path dumpDir = "dump";
};

class Example {
public:
    virtual ~Example() = default;
    virtual void setup(AppContext &app) = 0;                  // 建 mgr / 资源 / pass
    virtual void frame(AppContext &app, uint32_t frameIndex) = 0; // 录制一帧
    virtual void capture(DumpSink &sink) {}                   // 默认：交换链
    virtual void verify(VerifyContext &v) {}                  // 断言
    virtual void stats(StatsSink &sink) {}
};

int Run(int argc, char **argv,
        std::unique_ptr<Example> (*factory)(const RunOptions &));

} // namespace examples
```

迁移可以渐进：先提供 `Run(argc, argv, testFn)` 兼容现有 `void test(int, char**)`，再逐步类化。

宿主负责：

- 异常 → stderr + 退出码 1；
- `SkipError` → 退出码 77（CTest `SKIP_RETURN_CODE`）；
- 固定步长时用 `frameIndex * fixedDt` 覆盖 `processInputEvents(float&)` 的输出；
- 帧末统一处理 `presentFrame()` 返回 false（resize / out-of-date）；
- 到达 `frames` / dump / capture 条件后退出，避免各示例自写 `boundedRun`；
- 测试模式下汇总 validation 计数，>0 判失败。

### 4.5 确定性策略

| 维度 | 当前 | 目标 |
|---|---|---|
| 时间 | `glfwGetTime()` | `--fixed-dt` / `--frames` 推导 |
| 输入 | 实时键鼠 | 测试模式忽略，或 `--script` 回放 |
| 尺寸 | 启动尺寸 + 手动 resize | 固定尺寸 + `--resize-after` 脚本 |
| 随机 | breakout 固定种子，其余无 | 全局 `--seed` |

### 4.6 测试分级（金图 L4）

| 层级 | 内容 | 现状 | 目标 | 说明 |
|---|---|---|---|---|
| L4 金图 | PPM 基线比较 | 无 | `ImageCompare` + `--golden` | L4 不应覆盖全部示例：优先选择确定性强的（simplest、offscreen、gbuffer、deferred、compute_shader、pipeline_statistics），并对跨 GPU 差异使用 tolerance + ROI + 分厂商基线 |

### 4.7 CTest/CI 集成

```cmake
enable_testing()
function(add_render_test target)
    add_test(NAME ${target}_smoke
             COMMAND ${target} --frames 3 --verify --strict-validation)
    set_tests_properties(${target}_smoke PROPERTIES
        LABELS "smoke" TIMEOUT 120 SKIP_RETURN_CODE 77)
endfunction()
```

- 标签：`smoke` / `cpu` / `gpu` / `golden` / `raytracing`；
- 资源锁：`RESOURCE_LOCK gpu` 防止并行抢 GPU；
- 资产：测试清单声明所需文件，缺失时 skip 并给出 Stop & Ask 提示；
- 光追示例在无扩展设备上返回 77；
- `--json` 输出供 CI 汇总，失败时打印 `[verify]` 明细。

### 4.8 资产与能力清单

```json
{
  "example": "model_loading",
  "args": ["--frames", "3", "--verify", "--model", "assets/models/backpack/backpack.obj"],
  "assets": ["assets/models/backpack/backpack.obj", "assets/models/backpack/diffuse.jpg"],
  "capabilities": ["assimp"],
  "golden": "tests/golden/model_loading/frame0.ppm"
}
```

清单放在 `examples/<name>/tests.json` 或集中到 `tests/manifest.json`，由 CMake 生成 `add_test`。

---

## 5. 哪些能力值得提升到核心 / 扩展层

| 能力 | 建议位置 | 理由 | 风险 |
|---|---|---|---|
| validation 错误 / 警告计数 | **`src/GraphicsDebugger`** | 实例创建已由核心拥有；测试需要「零 validation error」的机器可读结果 | 低：新增查询 API，不改行为 |
| 图像比较（均值 / 最大差 / ROI / 哈希） | `extensions/debug` | 零三方、纯 CPU，已有 `DumpResult::rgb8` | 低 |
| 测试报告（JSON / JUnit） | `extensions/debug` | 无 Vulkan 依赖 | 低 |
| 宿主 / CLI / 帧循环 | `examples/common` | 依赖 GLFW 与示例约定，不属于核心 | 中：接口要允许变体 |
| 能力门控 | `examples/common` | 依赖具体示例能力 | 低 |
| 确定性时钟 | `examples/common`（包装） | 不应污染 `IUnifiedWindow` 核心接口 | 低 |
| `add_render_test` | `cmake/` | 构建系统职责 | 低 |
| 资产根 / 清单 | 复用 `root_directory.h` | 已有机制 | 低 |

**不建议**放进 `src/` 的：CLI、test flags、golden 比较、帧数控制——这些是宿主策略，不是渲染核心能力。核心只增加「可观测性」（validation 计数）这一项真实缺口。

---

## 6. 分阶段落地路线

| 阶段 | 内容 | 覆盖 | 风险 |
|---|---|---|---|
| **P0**（1–2 天） | `examples::RunMain` 统一入口 + `CommandLine` 共享标志 + `add_test` 冒烟（6 个简单示例） | main 480 行、部分 CLI | 低 |
| **P1**（3–5 天） | `AppHost` / `FrameRunner` 抽取帧循环与 present/resize；迁移 10 个代表示例 | 循环 1,000 行 | 中 |
| **P2**（3–5 天） | `VerifyContext` + `ImageCompare` + 确定性模式 + `--json`；把现有 17 个 `--verify` 迁到统一接口 | dump/verify 1,400 行 | 中 |
| **P3** | 金图基线、能力门控、CI 矩阵、`GraphicsDebugger` 计数提升 | 回归体系 | 中 |

迁移顺序建议：simplest → offscreen → gbuffer → deferred → texture → instancing → oit → pipeline_statistics → model_loading → raytracing_basic。每迁一个，跑 `--frames 3 --verify` + 原有 `--dump` 对拍。

---

## 7. 风险与反模式

1. **过度抽象**：把示例变成「框架配置」，失去教学价值。宿主只接管样板，录制仍显式。
2. **语义分叉**：`--dump` 在不同示例里「停一帧 / 继续跑 / dump 附件」，统一时必须先定义清楚并保留兼容别名。
3. **跨 GPU 金图不稳定**：浮点 / 驱动差异 → tolerance、ROI、按厂商 / 后端分基线；CI 上优先进 L0–L3。
4. **无 GPU 的 CI**：隐藏窗口仍需要 surface / ICD；无设备时返回 skip（77），不要伪装成 pass。
5. **资产缺失**：清单前置检查，缺失时按 CLAUDE.md 的 Stop & Ask 规范输出路径并 skip。
6. **能力缺失**：RT / 几何 / 细分 / FreeType / assimp 通过 `CapabilityGate` 统一判定，避免每个示例自行 try/catch。
7. **时间源污染**：确定性时钟只存在于宿主，不修改 `IUnifiedWindow` 的语义。
8. **测试变成「只跑不验」**：没有断言的 `--frames 3` 只是冒烟；L2/L3 断言才是价值所在。

---

## 8. 结论

`examples/` 的重复不在 Vulkan 资源代码，而在**宿主样板**：入口、参数、帧循环、dump/verify 编排。现有共享设施（`Geometry`、`RenderCommon`、`AttachmentDetailConfig`、`ImageDump`、`Camera/Input`、`ModelLoader`、CMake shader helper）证明「抽取」是可行的；`DebugCaptureOptions` 只有 2 个用户则说明**缺的是统一宿主与采用机制**。

建议的落点是：

- **`examples/common`**：`Run` / `CommandLine` / `FrameRunner` / `VerifyContext` / `CapabilityGate`；
- **`extensions/debug`**：`ImageCompare` / `TestReport`；
- **`src/GraphicsDebugger`**：validation 错误计数（唯一值得进核心的缺口）；
- **CMake**：`add_render_test` + CTest 标签 + skip code。

先做 P0/P1 能消掉约 1,500–2,000 行样板并让 48 个示例共享同一套退出语义；P2/P3 再把已有的手工 `--verify` / `--dump` 升级为可回归的 CI 资产。这样既保留了示例的教学价值，又让「跑一遍全部示例」从人工操作变成一条 `ctest` 命令。

---

## 9. 落地状态（2026-12-21，完整 P0–P3）

设计书中的全部阶段已落地，正文描述保留为设计依据；实际交付与设计草案的差异如下（详见 `DESIGN.md` 33）：

| 阶段 | 实际落地 | 说明 |
|---|---|---|
| P0 | `examples/common/{CommandLine,ExampleHarness,VerifyContext,CapabilityGate}.{h,cpp}`、`extensions/debug/{TestReport,ImageCompare}.{h,cpp}`、`src/GraphicsDebugger` validation 计数、`cmake/render_test.cmake` | 名称与草案一致；`Run` 最终命名为 `examples::RunMain`，宿主通过 `ExampleHarness` 注入 |
| P1 | `examples/common/FrameRunner.{h,cpp}`；48 个示例全部改为 `RunMain` + `FrameRunner`，旧 `parseOptions(int,char**)` 已全部移除 | 示例保留显式录制；`RunOptions` 增加 `widthSet/heightSet/seedSet/dumpAfterSet` 以保住各示例原默认值 |
| P2 | 17 个原有 `--verify` 手工断言迁入 `VerifyContext`，其余示例补充通用断言（presented frames / capture written 等）；`--json PATH` 与 `.xml` JUnit 由 `TestReport` 输出 | `[verify]` 行格式统一为 `[verify] <name> ... PASS\|FAIL (detail)` |
| P3 | L4 金图：`examples/common/GoldenCheck.{h,cpp}` + `tests/golden/`（5 个示例 12 张 PPM，约 2.3 MB）+ `add_render_golden_test`；清单：`tests/manifest.json` + `tests/check_manifest.cmake`（CTest `manifest_check`，标签 `cpu`） | gbuffer 因 2048×2048×4 基线约 50 MB 不入库，仅保留本地 `--golden/--update-golden` 能力；能力门控由 `CapabilityGate`（skip=77）覆盖光追/FreeType |

实测（Windows Debug）：全量构建 0 error；`ctest -L smoke` **48/48**（real 100.23 s）；`ctest -L golden` **5/5**（real 5.63 s）；`ctest -R manifest_check` **1/1**（48 examples / 58 assets / 8 golden baselines OK）。`--json` 正常报告 `passed/exitCode/validationErrors/validationWarnings/checks`，缺基线时返回 1 且 `passed=false`；`.xml` 产出 JUnit `<testsuite>`。未实现项：CI 分厂商金图目录与 `--script` 输入回放（保留为后续）。

---

## 10. 后续整理（2026-12-22）：源文件语义化命名与文档归档

- 48 个示例入口由 `test1.cpp..test48.cpp` 统一 `git mv` 为 `examples/<name>/<name>.cpp`（`multi-lighting` → `multi_lighting.cpp`），CMake 目标与 CTest 测试名不变；`tests/manifest.json` 仅引用目录名/标签/资产/金图，无需改动。
- 文档归档到 `doc/`：`doc/DESIGN.md`（含第 33 章落地记录与第 33.6 节新旧文件名对照表）、`doc/examples-test-framework-analysis.md`（本文件）。
- 已验证：Debug 全量构建 0 error；`ctest --test-dir build_vs -C Debug` 54/54 通过（48 smoke + 5 golden + 1 manifest_check）。

