# ---------------------------------------------------------------------------
# Dear ImGui 1.65（UIOverlay 的构建期源码依赖）
# 输出：external/imgui 下的核心源码与头文件
# 说明：只取核心文件，不含 demo/backends；Roboto 字体已在 assets/fonts/ 入库，
#       本脚本不再从参考工程复制资源。
# 用法：powershell -ExecutionPolicy Bypass -File tools/setup_imgui.ps1
# ---------------------------------------------------------------------------

. (Join-Path $PSScriptRoot "setup_common.ps1")

$archive = Get-DependencyFile `
    -Url "https://github.com/ocornut/imgui/archive/refs/tags/v1.65.zip" `
    -FileName "imgui-v1.65.zip" `
    -Sha256 "29fcfc8c5c63c717b89e537610bb60bbbd84d9473d458fb17ae20925bf736f3a"

$source = Expand-DependencyArchive -Archive $archive -Name "imgui-1.65"

$header = Join-Path $source "imgui.h"
Assert-FileExists -Path $header
$versionLine = Select-String -LiteralPath $header -Pattern '#define\s+IMGUI_VERSION\s+"([^"]+)"' |
    Select-Object -First 1
if (-not $versionLine) {
    throw "无法从 $header 读取 IMGUI_VERSION"
}
$version = $versionLine.Matches[0].Groups[1].Value
if ($version -ne "1.65") {
    throw "期望 Dear ImGui 1.65，实际为 $version；UIOverlay 按 1.65 适配"
}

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

$destination = Reset-ExternalDirectory -Name "imgui"
Write-SetupStep "安装 Dear ImGui $version -> external/imgui"
foreach ($name in $required) {
    $from = Join-Path $source $name
    Assert-FileExists -Path $from
    Copy-Item -LiteralPath $from -Destination (Join-Path $destination $name) -Force
}

Write-Host "    ImGui 就绪：external/imgui（$($required.Count) 个文件）" -ForegroundColor Green
