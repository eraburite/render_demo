# 类式示例迁移指南——以 `Simplest` 的迁移推演为例

> 场景：假设 `examples/simplest/simplest.cpp` 目前仍是函数式 `test()` 写法，准备迁移到 `examples::Run<Simplest>`。
> 目的：先列出 `Example` 接口，再按「盘点 → 拆分 → 迁移 → 复盘」的顺序推演整个改造过程。
> 框架代码：`examples/common/harness/`
> 日期：2026-12-22

---

## 1. 迁移目标

把一个函数式示例：

```cpp
void test()
{
    auto camera = std::make_shared<Camera>(...);
    GLFWwindow window(800, 600, camera);
    auto mgr = RenderManager::Create(window, MAX_FRAMES_IN_FLIGHT);
    // ... 资源创建 ...
    auto sequence = mgr->DrawFrameSequence();

    while (!window.shouldClose()) {
        window.poolEvents();
        window.processInputEvents(currentTime);
        if (!sequence->prepareFrame())
            continue;
        // ... 更新 UBO / 录制 ...
        sequence->beginRecording();
        // ... record ...
        sequence->endRecording();
        sequence->submitFrame();
        if (!sequence->presentFrame())
            continue;
    }
}

int main()
{
    try {
        test();
        return 0;
    } catch (...) {
        return 1;
    }
}
```

改造成：

```cpp
class Simplest final : public examples::Example {
    // setup / record / verify ...
};

int main(int argc, char **argv)
{
    return examples::Run<Simplest>(argc, argv, "simplest");
}
```

目标不是「换一种写法」，而是把职责重新划分：

- **示例类**：场景资源、每帧录制、断言；
- **AppHost**：窗口 / 设备 / 交换链 / 帧序列；
- **FrameRunner**：帧循环、时间、resize、present、帧计数；
- **Run\<E\>**：CLI、dump/verify 时序、异常与退出码。

---

## 2. `Example` 主要接口

迁移前先把接口列全，后面的每一步都对应到其中一个虚函数。

```cpp
namespace examples {

struct FrameContext {
    uint32_t frameIndex = 0;    // 已成功 present 的帧数
    uint32_t frameInFlight = 0; // 当前 in-flight 槽（UBO 索引用）
    uint32_t imageIndex = 0;    // 当前交换链图像
    float time = 0.0f;          // 交互 = 墙钟；测试 = frameIndex * fixedDt
    float deltaTime = 0.0f;
    vk::Extent2D extent{};      // 本帧实时交换链 extent
    bool dumpRequested = false; // 示例可置位（如按 P）
};

class Example {
public:
    virtual ~Example() = default;

    // 纯 CPU 用例（例如 model_formats --self-test）：不创建窗口 / Vulkan。
    virtual bool cpuOnly() const { return false; }

    // 可选：CommandLine::parse() 之前注册私有开关（多值选项 / 需要 --help 文案）。
    virtual void defineOptions(CommandLine &) {}

    // 读取示例私有参数（RunOptions::custom），也可补默认值（如默认窗口尺寸）。
    virtual void configure(RunOptions &) {}

    // 设备能力要求（geometryShader / swapchainFormat / RT ...）；AppHost 建 manager 前调用。
    virtual DeviceRequirement deviceRequirement() const;

    // AppHost 构造前调用；必须返回有效相机（或返回空让 AppHost 用默认相机）。
    virtual std::shared_ptr<Camera> camera() const;

    // 一次性资源：布局 / asset / pass / pipeline / 上传。
    virtual void setup(AppHost &) {}

    // 每帧：只更新本帧数据并录制；begin/end/submit/present 由 runner 负责。
    virtual void record(AppHost &, const FrameContext &) = 0;

    // submit 之后、present 之前（可选）。
    virtual void afterSubmit(AppHost &, const FrameContext &) {}

    // dump 目标：默认当前交换链；离屏示例返回附件请求。
    virtual std::vector<DumpRequest> captureRequests(AppHost &, const FrameContext &);

    // 在 waitIdle 之后调用，可安全回读。
    virtual void verify(AppHost *, VerifyContext &) {}

    // 可选统计输出（--stats 时调用）。
    virtual void stats(AppHost &) {}

    // 可选：--dump/--capture 写出 PPM 之后调用（results 与 captureRequests 一一对应）。
    virtual void afterDump(const std::vector<DumpResult> &) {}
};

} // namespace examples
```

### 2.1 接口与旧代码块的对应关系

| 旧 `test()` 中的块 | 迁往 |
| --- | --- |
| 相机创建 | 构造函数 / 成员初始化（`camera()` 之前） |
| `GLFWwindow` / `RenderManager::Create` / `DrawFrameSequence` | 删除，交给 `AppHost` |
| `while(!shouldClose)` + `prepareFrame/presentFrame` | 删除，交给 `FrameRunner` |
| 布局 / 顶点输入 / asset / pass / pipeline / 一次性上传 | `setup()` |
| 每帧 UBO / push constant 更新 + `recordPass/record` | `record()` |
| dump 请求构造 | `captureRequests()`（默认交换链） |
| `--verify` 回读与断言 | `verify()` |
| `main()` 的 try/catch | `Run<Simplest>` |
| 手写 `--frames/--dump/--resize-after` | `RunOptions` + `FrameRunner` |
| 示例私有 CLI 开关 | `defineOptions(cli)`（多值/带 help）或 `configure()` + `options.get*()`（单值/布尔） |
| 默认窗口尺寸等参数默认值 | `configure(RunOptions &)` 中按 `widthSet/heightSet` 补 |
| `DeviceRequirement`（geometryShader / swapchainFormat 等） | `deviceRequirement()` |
| dump 后的示例统计（如 csm 级联覆盖） | `afterDump(results)` |

### 2.2 `Run<E>` 的执行顺序

迁移时必须按这个顺序理解生命周期：

```
cli.setCollectUnknown(true) → example.defineOptions(cli) → RunOptions options = cli.parse()
        ↓
example.configure(options)                   ← 读私有开关 / 补默认窗口尺寸
        ↓
example.cpuOnly() ? → 只调用 verify(nullptr, checks) 并返回
        ↓
AppHost host(options, example.camera(), example.deviceRequirement())
        ↓
example.setup(host)                          ← 一次性 Vulkan 资源
        ↓
DumpService dumps(host, options, "<name>", checks)
FrameRunner runner(host, dumps, options); runner.run(example)
        ↓
host.waitIdle()
        ↓
example.verify(&host, checks); example.stats(host)
        ↓
Finish(report, options) → 退出码 0/1/2/77
```

> 实现细节：`Run<E>`（`examples/common/harness/Run.h`）复用 `RunMain` 的出口汇总（`--json` / strict validation / 退出码映射），
> 因此 `Finish` 的职责仍由 `ExampleHarness` 承担；`UsageError`（含 `CommandLineError`）→ 2。

---

## 3. 迁移前的盘点

假设 `simplest.cpp` 还是旧写法，先把它拆成七块：

1. **相机**：`std::make_shared<Camera>(vec3(0, 0, 3))`；
2. **宿主**：`GLFWwindow`、`RenderManager::Create`、`DrawFrameSequence`；
3. **一次性资源**：`DescriptorLayoutAtlas`、`VertexInputAtlas`、`ShaderAssetGroup`、`SimpleAttachmentDetail`、`CreatePipeline`、`UploadSequence`；
4. **每帧更新**：`MakeCameraMatrix`、`MakeSpinningModel`、`OnUpdateRawData`；
5. **帧循环**：`poolEvents / processInputEvents / prepareFrame / beginRecording / recordPass / endRecording / submitFrame / presentFrame`；
6. **调试 / 测试**：`--dump`、`--verify`（如果有）；
7. **入口**：`main()` 的 try/catch。

迁移的动作就是：**第 1 块进构造函数，第 3 块进 `setup`，第 4 块进 `record`，第 2/5/7 块删掉，第 6 块按需进 `captureRequests/verify`。**

---

## 4. 迁移推演（假设现在开始改）

### 4.1 第一步：决定相机何时创建

迁移时会自然想「相机也是资源，放进 `setup`」。但 `Run<E>` 的调用顺序是：

```cpp
AppHost host(options, example.camera()); // 先要相机
example.setup(host);                     // 后建资源
```

**结论**：相机必须在 `camera()` 被调用之前就有效，也就是构造函数 / 成员初始化阶段：

```cpp
Simplest()
    : m_camera(std::make_shared<Camera>(glm::vec3(0.0f, 0.0f, 3.0f)))
{
}

std::shared_ptr<Camera> camera() const override { return m_camera; }
```

如果放到 `setup` 里，`AppHost` 会拿到空指针并使用它自己的默认相机，出现「鼠标控制的是另一个相机」的隐蔽问题——迁移复盘时这是第一个要检查的点。

### 4.2 第二步：把一次性资源搬进 `setup`

迁移时只保留「资源怎么建」，删除所有宿主创建：

```cpp
void setup(examples::AppHost &host) override
{
    RenderManager &mgr = host.manager(); // 不创建 manager

    // 布局 / 顶点输入 / asset / pass / pipeline / 上传
    // 需要跨帧的对象保存为成员
}
```

三个注意点：

1. **不要 `mgr->DrawFrameSequence()`**：`AppHost` 已经创建了唯一的 `LoopSequence`，通过 `host.sequence()` 使用；
2. **先 `CreatePipeline`，再 `UploadSequence`**：`CreatePipeline` 可能创建 / 替换输入缓冲，反过来上传会被覆盖；
3. `layout/vertexInput/texture/vertices` 只在 setup 用，可以是局部变量；`asset/pass/pipeline/命令对象` 需要跨帧，必须是成员。

### 4.3 第三步：把每帧逻辑搬进 `record`

旧循环里 `beginRecording` 之后的那段代码，整体搬进 `record`，但要做三处替换：

| 旧代码 | 迁移后 |
| --- | --- |
| `window.processInputEvents(currentTime)` | 用 `frame.time` / `frame.deltaTime` |
| `sequence->getImageIndex()` / 手写帧计数 | 用 `frame.imageIndex` / `frame.frameInFlight` |
| `mgr`（局部 `RenderManager&`）/ `sequence`（局部帧序列） | `host.manager()` / `host.sequence()` |

```cpp
void record(examples::AppHost &host, const examples::FrameContext &frame) override
{
    LoopSequence &sequence = host.sequence();
    const uint32_t slot = frame.frameInFlight;
    // 更新 slot 对应的 UBO / push constant
    m_drawOp->OnUpdateRawData(ResourceId(1, 0), slot, MakeCameraMatrix(*m_camera, frame.extent));
    m_drawOp->OnUpdateRawData(ResourceTypes::ePushConst, slot, MakeSpinningModel(frame.time));

    sequence.record(m_frameSync);
    sequence.recordPass(m_renderPass, [&]() { sequence.record(m_drawOp); });
}
```

迁移时要刻意删掉这些：

- `beginRecording/endRecording`；
- `submitFrame`；
- `presentFrame`；
- `prepareFrame`；
- 帧计数。

它们全部由 `FrameRunner` 在 `record` 前后完成。

### 4.4 第四步：处理 dump/verify（如果有）

迁移时先问两个问题：

1. dump 的目标是不是交换链？
   - 是：不用重写 `captureRequests`，默认实现返回 `DumpService::swapChainTarget(host, frame.imageIndex)`（label = `frame`）；
   - 否：重写 `captureRequests`，返回自己的 `DumpRequest`（附件 image/format/extent/layout），如 offscreen 的 `offscreen-color`、gbuffer 的 4 张 G-Buffer 通道。
   - `--dump` / `--capture` / `P` 键与 `--golden` 共用同一份 `captureRequests`，由 `DumpService::captureAfterSubmit()` 在 submit 之后、present 之前统一写入与判定。
2. verify 需要回读什么？
   - 在 `verify(AppHost*, VerifyContext&)` 里回读并 `checks.check/require`，最后 `checks.finish()`；
   - `verify` 在 `waitIdle` 之后调用，不需要自己同步；
   - 失败不要手写 `throw`/`std::cout` 混用，统一交给 `TestReport`。
3. 设备或 CLI 有特殊要求？
   - 需要 `geometryShader` / 非 sRGB `swapchainFormat` 等：重写 `deviceRequirement()`；
   - 多值选项（`--light X Y Z`）或想进 `--help` 的开关：重写 `defineOptions(cli)`；
   - 需要默认 1280x720 之类的窗口尺寸：在 `configure(RunOptions &)` 里补；
   - dump 之后要打印示例特有统计：重写 `afterDump(results)`（results 与 `captureRequests` 一一对应）。

### 4.5 第五步：替换入口

```cpp
int main(int argc, char **argv)
{
    return examples::Run<Simplest>(argc, argv, "simplest");
}
```

旧 `main()` 的 try/catch 删除；`Run` 统一处理：

| 异常 | 退出码 |
| --- | --- |
| `std::exception` | 1 |
| `UsageError` | 2 |
| `SkipError` | 77 |

### 4.6 第六步：构建与测试

```cmake
add_render_test(simplest ARGS --frames 3 --hidden LABELS "smoke;gpu")
```

迁移后的自检顺序建议：

1. 编译 `simplest`；
2. `simplest --frames 3 --hidden`（有界、不抢焦点）；
3. 对比迁移前后同一帧的 dump（如果原示例支持）；
4. `ctest -L smoke` 确认入口 / 退出码正确。

---

## 5. 复盘：如果重新做一次，先检查什么

下面是从这次迁移中总结出的、**下次迁移前就应该逐条确认**的要点。

### 5.1 生命周期与所有权

- 相机在构造期创建，`camera()` 返回它；
- 不保存 `AppHost&` 成员：`record/verify` 每次都会传入；
- `Run` 中对象析构顺序是 `runner → dumps → host → example`，所以**宿主的设备 / 交换链先于示例成员销毁**；示例成员必须自己持有 `shared_ptr<vk::Device>` / allocator，不能只存裸 `RenderManager*`。

### 5.2 三阶段分离

| 阶段 | 可以做什么 | 不能做什么 |
| --- | --- | --- |
| `setup` | 建资源、一次性上传 | 录制命令、读帧上下文 |
| `record` | 更新本帧数据、`recordPass/record/recordRaw` | submit/present、begin/end recording、等 fence |
| `verify` | `waitIdle` 后回读、断言 | 改渲染状态、再提交 |

`afterSubmit` 是唯一允许在 `submitFrame` 后、`presentFrame` 前做事的钩子（例如读取本帧刚提交的数据）。

### 5.3 `FrameContext` 的语义

| 字段 | 常见误用 |
| --- | --- |
| `frameInFlight` | 用 `frameIndex` 索引 UBO，导致写错槽位 |
| `extent` | 缓存启动时的 extent，resize 后投影拉伸 |
| `time/deltaTime` | 继续调用 `glfwGetTime`，导致测试不可复现 |
| `imageIndex` | 手动选 framebuffer；应交给 `recordPass` |
| `dumpRequested` | 在 `record` 里自己 dump；应置位让 runner 统一执行 |

### 5.4 上传顺序

`CreatePipeline` 会创建 / 替换输入缓冲。迁移顺序必须是：

```
布局 → 顶点输入 → asset → render pass → CreatePipeline → UploadSequence → 保存命令对象
```

反过来的症状是：IA/VS 计数正常，但画面消失或索引全 0。

### 5.5 不要重建宿主

迁移时最容易「顺手」写出：

```cpp
auto mgr = RenderManager::Create(window, ...);   // ❌ 已有 AppHost
auto sequence = mgr->DrawFrameSequence();        // ❌ 已有 host.sequence()
while (!window.shouldClose()) { ... }            // ❌ runner 已负责
```

这三件事一旦出现，就会出现双序列、双同步对象、帧计数错乱。

### 5.6 dump/verify 的默认行为

- 默认 dump 抓交换链；离屏示例必须重写 `captureRequests`，否则会 dump 错目标；
- dump 在 submit 后、present 前执行，不要在 `record` 里自己做；
- `verify` 在 `waitIdle` 后执行，失败用 `require` 或 `check + finish`，不要自己抛裸异常。

### 5.7 错误与测试

- 普通异常 → 1；用法错误 → 2；能力 / 资产缺失 → 77（`CapabilityGate`）；
- 测试加 `--hidden`，否则 CTest 会抢焦点；
- `--frames` 保证有界；`--verify` 触发断言；dump 类测试用 `--capture` / `--dump-after`。

---

## 6. 迁移后的目标骨架

```cpp
class Foo final : public examples::Example {
public:
    Foo()
        : m_camera(std::make_shared<Camera>(glm::vec3(0.0f, 0.0f, 3.0f)))
    {
    }

    std::shared_ptr<Camera> camera() const override { return m_camera; }

    DeviceRequirement deviceRequirement() const override
    {
        DeviceRequirement requirement;
        // 按需：requirement.geometryShader = true / swapchainFormat = ...
        return requirement;
    }

    void configure(examples::RunOptions &options) override
    {
        m_foo = options.getU32("--foo", 1);
        m_seed = options.seed;
    }

    void setup(examples::AppHost &host) override
    {
        auto &mgr = host.manager();
        // 1. 布局 / 顶点输入 / asset
        // 2. 先 CreatePipeline
        // 3. 再 UploadSequence
        // 4. 保存跨帧对象
    }

    void record(examples::AppHost &host, const examples::FrameContext &frame) override
    {
        auto &seq = host.sequence();
        // 更新 frame.frameInFlight 对应的 UBO / push constant
        seq.record(m_frameSync);
        seq.recordPass(m_pass, [&] { seq.record(m_drawOp); });
    }

    void verify(examples::AppHost *host, examples::VerifyContext &checks) override
    {
        checks.check("foo.metric", /* ... */);
        checks.finish();
    }

private:
    std::shared_ptr<Camera> m_camera;
    uint32_t m_foo = 1;
    uint32_t m_seed = 0;
    std::shared_ptr<ShaderAssetGroup> m_asset;
    std::shared_ptr<IRenderPass> m_pass;
    std::shared_ptr<CmdOpDrawFrame> m_drawOp;
    std::shared_ptr<CmdSyncDevice> m_frameSync;
};

int main(int argc, char **argv)
{
    return examples::Run<Foo>(argc, argv, "foo");
}
```

---

## 7. 常见错误与症状（迁移前先对照）

| 错误 | 症状 |
| --- | --- |
| 相机在 `setup` 里才创建 | `AppHost` 用了默认相机，鼠标控制错对象 |
| 自己 `DrawFrameSequence()` | 双同步对象 / 双命令池，帧计数与 present 错乱 |
| 在 `record` 里 `beginRecording/submitFrame` | 嵌套 begin、Validation Error、帧提交两次 |
| UBO 用 `frameIndex` 而不是 `frameInFlight` | 写错 in-flight 槽，偶发花屏 / 旧数据 |
| 缓存启动时的 extent / projection | resize 后画面拉伸或裁剪错误 |
| 先上传再 `CreatePipeline` | 输入缓冲被替换为空，绘制消失 |
| `captureRequests` 未 override | 离屏示例 dump 到交换链而不是目标附件 |
| `verify` 里自己 `waitIdle` / 提交 | 与 runner 时序重复，可能读到未完成数据 |
| 示例成员保存 `AppHost&` | 析构顺序导致悬垂引用 |

---

## 8. 迁移检查清单

1. 相机在构造期创建，`camera()` 返回它；
2. 删除 `GLFWwindow` / `RenderManager` / `DrawFrameSequence` / 手写循环；
3. `setup` 只做一次性资源与上传；
4. `record` 只更新本帧数据并录制，不 submit/present；
5. UBO / push constant 使用 `frameInFlight`；
6. 投影使用 `frame.extent`，不缓存；
7. 时间使用 `frame.time/deltaTime`；
8. 先 `CreatePipeline`，再 `UploadSequence`；
9. 离屏 dump 重写 `captureRequests`；
10. verify 使用 `VerifyContext`，失败交给 `finish()`；
11. 可选能力用 `CapabilityGate`（返回 77）；
12. 在 `examples/CMakeLists.txt` 注册 `add_render_test`。

---

> 当前仓库中的 `simplest`、`offscreen`、`gbuffer`、`csm`、`ssao`、`hdr`、`breakout` 已按上述步骤迁移为 `Simplest` / `Offscreen` / `GBuffer` / `CSM` / `SSAO` / `HDR` / `Breakout`；本文从「迁移前」视角描述过程，便于下一个示例复盘与照做。其余 41 个示例仍使用 `RunMain` + 旧式 `FrameRunner` 逐帧循环，可按本指南逐步迁移。

---

## 9. 框架文件与落地状态（2026-12-26）

`examples/common/harness/` 已按本文实现：

| 文件 | 内容 |
| --- | --- |
| `Example.h/.cpp` | `FrameContext` 与 `Example` 接口及默认实现（`camera()` 返回空、`deviceRequirement()` 返回默认设备、`captureRequests()` 返回交换链目标、`defineOptions/afterDump` 空实现） |
| `AppHost.h/.cpp` | 构造 `GLFWwindow` + `RenderManager::Create(window, MAX_FRAMES_IN_FLIGHT, requirement)` + 唯一 `LoopSequence` + 惰性 `ImageReadback`；`framesPresented()` / `dumpsWritten()` 供 `verify` 读取 |
| `DumpService.h/.cpp` | `swapChainTarget()` 与 `captureAfterSubmit()`：`--dump/--capture/P` 写 `dumpDir` 并输出 `[dump]` 行，随后调用 `Example::afterDump(results)`；`--golden` 交给 `GoldenCheck`；`P` 键触发跨跳帧保留 |
| `FrameRunner.h/.cpp` | 同一个 `examples::FrameRunner`：类式 `FrameRunner(host, dumps, options).run(example)` 与旧式逐帧 helper；`examples/common/FrameRunner.h` 为转发头 |
| `Run.h` | `examples::Run<E>(argc, argv, name)` 生命周期模板：`setCollectUnknown → defineOptions → parse → configure(RunOptions&) → cpuOnly? → AppHost(options, camera(), deviceRequirement()) → setup → DumpService+FrameRunner.run → waitIdle → verify → stats → Finish` |

迁移目标（7 个）：

- `examples/simplest/simplest.cpp` → `Simplest`（默认交换链捕获 `frame`，新增 `--dump/--capture` 能力）；
- `examples/offscreen/offscreen.cpp` → `Offscreen`（`captureRequests()` 返回 512×512 `offscreen-color`）；
- `examples/gbuffer/gbuffer.cpp` → `GBuffer`（`captureRequests()` 返回 `gbuffer-albedo/normal/position/linear-depth` 4 张）；
- `examples/csm/csm.cpp` → `CSM`（`deviceRequirement().geometryShader = true`；`defineOptions()` 注册 `--debug-*/--no-shadow/--shadow-res/--far/--light X Y Z`；`configure()` 补默认 1280×720；`captureRequests()` 返回交换链帧 + `shadow-layer0..4` 5 层；`afterDump()` 用 `results[1..5].rgb8` 打印每级联 `slice/covered/meanDepth`）；
- `examples/ssao/ssao.cpp` → `SSAO`（`deviceRequirement().swapchainFormat = eB8G8R8A8Unorm`；`defineOptions()` 注册 `--no-ssao/--no-blur/--ssao-only/--no-ui`；`configure()` 补默认 1280×720；`setup()` 建 UIOverlay 并保持采样器成员存活；`record()` 保留 F1/UI 面板实时改开关；`captureRequests()` 返回 `frame*` + `ssao-raw/ssao-blur/ssao-position/ssao-normal/ssao-albedo` 6 张）。
- `examples/hdr/hdr.cpp` → `HDR`（`defineOptions()` 注册 `--exposure F`（clamp 0..100）/`--no-hdr`/`--debug-raw`；`configure()` 补默认 1280×720；`setup()` 建 RGBA16F 离屏 pass + 交换链 pass，线性采样器由成员 `m_sampler` 持有；`captureRequests()` 返回交换链帧（标签 `frame` / `frame-no-hdr` / `frame-raw`）+ `hdr-color`（`eToneMap`）；主帧输出与迁移前逐字节一致）。
- `examples/breakout/breakout.cpp` → `Breakout`（不覆盖 `camera()`（2D 游戏无相机）；`defineOptions()` 注册 `--demo/--self-test/--no-blend/--msaa N/--level N/--effect NAME`，非法 `--effect` 抛 `UsageError`→退出码 2；`configure()` 保留原默认：1280×720、seed 20221127、`--dump` 默认第 120 帧、`--demo` 默认 600 帧；`cpuOnly()` 返回 `--self-test`，`verify(nullptr, …)` 跑纯 CPU 自检；`record()` 逐帧推进 `Game` 状态机、重建精灵/粒子/文字实例并发起上传与 probe 回读；`captureRequests()` 返回交换链帧（`frame`/`frame-effect`）+ `scene`；采样器由成员 `m_sampler` 持有。通用 2D 件（碰撞几何、`ParticlePool<Capacity>`、`Rng`、`TileMap::loadTileGrid`）已抽到 `extensions/gameplay/`，示例只留 `GameObject::aabb()`/`Ball::circle()` 适配与 Breakout 规则）。

`extensions/gameplay/`（2026-12-27 新增，纯 CPU、仅 GLM + stdlib）：`Collision2D.{h,cpp}`（`Aabb`/`Circle`/`CollisionInfo`/`vectorDirection`/`overlaps`/`intersect`）、`ParticlePool.h`（固定容量对象池）、`Rng.{h,cpp}`（确定性随机）、`TileMap.{h,cpp}`（`loadTileGrid` 整数网格读取）。任何 2D 示例可直接 `#include "Collision2D.h"` 等短名头文件，不依赖 Vulkan。

CLI 补充：`CommandLine::setCollectUnknown(true)`（仅 `Run<E>` 启用）把未识别开关收进 `RunOptions::custom`，`configure()` 通过 `getU32/getI32/getFloat/getString/getFlag` 读取；需要多值（`--light X Y Z`）或需要出现在 `--help` 的开关用 `defineOptions(cli)` 注册（解析错误同样经 `UsageError` / `CommandLineError` 映射退出码 2）。`RunOptions` 在 `parse()` 后按值交给 `configure(RunOptions &)`，因此示例可在未显式传 `--width/--height` 时补自己的默认尺寸。

> 采样器/着色器资产的生命周期：`setup()` 结束时局部对象会析构，而 `TextureSamplerCombine` / descriptor set 只持有裸 `VkSampler` 时，采样器必须由成员或 combine 的 deleter 持有（`ssao` 用成员 `m_sampler`，`csm` 在 combine deleter 捕获 `shadowSampler`，`gbuffer/offscreen` 在 deleter 捕获 `sampler`）。

