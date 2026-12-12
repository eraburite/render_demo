# 一键准备 pipeline_statistics 的 UIOverlay 依赖：
#   * Dear ImGui 1.65 核心源码 -> external/imgui（external/ 不入 Git）
#   * 参考 UI 字体 Roboto-Medium.ttf 与 Apache 2.0 许可 -> assets/fonts/
#
# 参考实现：D:/Vulkan-samples/base/VulkanUIOverlay.* + external/imgui。
# 本脚本只复制核心文件（不含 demo/backends），渲染器与输入适配由
# extensions/ui/UIOverlay 自行实现。
#
# 用法：
#   powershell -ExecutionPolicy Bypass -File tools/setup_imgui.ps1
# 可选参数：
#   -Source <imgui 源码目录>  -FontSource <Roboto-Medium.ttf>

param(
    [string]$Source = "D:/Vulkan-samples/external/imgui",
    [string]$Dest = (Join-Path $PSScriptRoot "..\external\imgui"),
    [string]$FontSource = "D:/Vulkan-samples/data/Roboto-Medium.ttf",
    [string]$FontDest = (Join-Path $PSScriptRoot "..\assets\fonts\Roboto-Medium.ttf"),
    [string]$FontLicenseSource = "D:/Vulkan-samples/data/Robot-Medium-license.txt",
    [string]$FontLicenseDest = (Join-Path $PSScriptRoot "..\assets\fonts\Roboto-Medium-license.txt")
)

$ErrorActionPreference = "Stop"

$required = @(
    "imgui.cpp",
    "imgui.h",
    "imgui_draw.cpp",
    "imgui_internal.h",
    "imgui_widgets.cpp",
    "imconfig.h",
    "imstb_rectpack.h",
    "imstb_textedit.h",
    "imstb_truetype.h",
    "LICENSE.txt"
)

$header = Join-Path $Source "imgui.h"
if (-not (Test-Path -LiteralPath $header)) {
    throw "找不到 ImGui 源码：$Source（期望 imgui.h）"
}

$versionLine = Select-String -LiteralPath $header -Pattern '#define\s+IMGUI_VERSION\s+"([^"]+)"' |
    Select-Object -First 1
if (-not $versionLine) {
    throw "无法从 $header 读取 IMGUI_VERSION"
}
$version = $versionLine.Matches[0].Groups[1].Value
if ($version -ne "1.65") {
    throw "期望 Dear ImGui 1.65，实际为 $version；参考 UIOverlay 按 1.65 适配"
}

New-Item -ItemType Directory -Force -Path $Dest | Out-Null
foreach ($name in $required) {
    $from = Join-Path $Source $name
    if (-not (Test-Path -LiteralPath $from)) {
        throw "缺少文件：$from"
    }
    Copy-Item -LiteralPath $from -Destination (Join-Path $Dest $name) -Force
}

if (-not (Test-Path -LiteralPath $FontSource)) {
    throw "找不到参考 UI 字体：$FontSource"
}
if (-not (Test-Path -LiteralPath $FontLicenseSource)) {
    throw "找不到 Roboto 许可文件：$FontLicenseSource"
}
$fontDir = Split-Path -Parent $FontDest
New-Item -ItemType Directory -Force -Path $fontDir | Out-Null
Copy-Item -LiteralPath $FontSource -Destination $FontDest -Force
Copy-Item -LiteralPath $FontLicenseSource -Destination $FontLicenseDest -Force

Write-Host "ImGui $version -> $Dest"
Write-Host "Roboto-Medium.ttf -> $FontDest"
Write-Host "Roboto license -> $FontLicenseDest"
Write-Host "完成。请确认后继续实现 extensions/ui/UIOverlay 与 pipeline_statistics 面板。"
