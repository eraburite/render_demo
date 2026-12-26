#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include <vulkan/vulkan.hpp>

#include "ImageDump.h"

class Camera;

struct DeviceRequirement;

// ---------------------------------------------------------------------------
// Class-based example interface (see doc/examples-class-based-migration-guide.md).
//
// An example is a plain class that owns its scene resources and answers four
// questions: what camera (camera), what one-time Vulkan resources (setup), what
// to record this frame (record), and what to assert (verify).  Everything else
// -- window, device, swapchain, frame loop, dump/verify timing, CLI and exit
// codes -- belongs to examples::Run<E> + AppHost + FrameRunner + DumpService.
// ---------------------------------------------------------------------------

namespace examples {

class AppHost;
class CommandLine;
class VerifyContext;
struct RunOptions;

// Per-frame data handed to Example::record().  All fields are filled by
// FrameRunner from the live frame; examples must not cache them across frames.
struct FrameContext {
    uint32_t frameIndex = 0;    // 已成功 present 的帧数
    uint32_t frameInFlight = 0; // 当前 in-flight 槽（UBO 索引用）
    uint32_t imageIndex = 0;    // 当前交换链图像
    float time = 0.0f;          // 交互 = 墙钟；测试 = frameIndex * fixedDt
    float deltaTime = 0.0f;
    vk::Extent2D extent{};      // 本帧实时交换链 extent
    bool dumpRequested = false; // 本帧 submit 后是否会有 dump
};

class Example {
public:
    virtual ~Example() = default;

    // 纯 CPU 用例（例如 model_formats --self-test）：不创建窗口 / Vulkan，
    // 只调用 verify(nullptr, checks)。
    virtual bool cpuOnly() const
    {
        return false;
    }

    // 可选：在 CommandLine::parse() 之前注册示例私有开关。多值选项（如
    // csm 的 --light X Y Z）或需要 --help 文案的选项走这里；只有单个
    // 值的开关也可以走 configure() + RunOptions::get*()。
    virtual void defineOptions(CommandLine &) {}

    // 读取示例私有参数（RunOptions::custom / 公共字段），也可补默认值（如
    // csm/ssao 在未显式 --width/--height 时把窗口设为 1280x720）；
    // AppHost 构造前调用。
    virtual void configure(RunOptions &) {}

    // 设备能力要求（如 csm 的 geometryShader、ssao 的 swapchainFormat）；
    // AppHost 创建 RenderManager 前调用。
    virtual DeviceRequirement deviceRequirement() const;

    // AppHost 构造前调用；必须返回有效相机（或返回空让 AppHost 用默认相机）。
    virtual std::shared_ptr<Camera> camera() const;

    // 一次性资源：布局 / 顶点输入 / asset / pass / pipeline / 一次性上传。
    virtual void setup(AppHost &) {}

    // 每帧：只更新本帧数据并录制；beginRecording / endRecording / submit /
    // present 由 FrameRunner 负责。
    virtual void record(AppHost &, const FrameContext &) = 0;

    // submit 之后、present 之前（可选）。
    virtual void afterSubmit(AppHost &, const FrameContext &) {}

    // dump 目标：默认当前交换链；离屏示例返回附件请求。
    virtual std::vector<DumpRequest> captureRequests(AppHost &, const FrameContext &);

    // 在 host.waitIdle() 之后调用，可安全回读；cpuOnly 时 host 为空。
    virtual void verify(AppHost *, VerifyContext &) {}

    // 可选统计输出（--stats 时调用）。
    virtual void stats(AppHost &) {}

    // 可选：--dump/--capture 写出 PPM 之后调用，results 与 captureRequests()
    // 一一对应；用于打印示例特有的后处理统计（如 csm 的级联覆盖统计）。
    virtual void afterDump(const std::vector<DumpResult> &) {}
};

} // namespace examples
