# ---------------------------------------------------------------------------
# 一键准备 external/ 下的全部三方依赖（下载 + SHA256 校验 + 按需编译）
#
# 用法：
#   powershell -ExecutionPolicy Bypass -File tools/setup_external.ps1
#   powershell -ExecutionPolicy Bypass -File tools/setup_external.ps1 -Libraries glm,glfw
#   powershell -ExecutionPolicy Bypass -File tools/setup_external.ps1 -Clean
#
# -Clean 会先删除整个 external/ 再重建（该目录已由 .gitignore 整体忽略）。
# 下载缓存在 %TEMP%\render_demo-deps，重复执行不会重复下载。
# ---------------------------------------------------------------------------

param(
    [string[]]$Libraries = @("all"),
    [switch]$Clean
)

$ErrorActionPreference = "Stop"
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$externalRoot = Join-Path $repoRoot "external"

# 固定顺序：先装 header-only，再编译体积较大的二进制依赖。
$order = @("glm", "glfw", "freetype", "assimp", "imgui", "tinygltf", "tinyobjloader", "stb_image")

# -File 调用时逗号不会自动拆成数组（例如 -Libraries glm,glfw 会作为单个字符串），
# 所以这里同时接受逗号/分号分隔与重复 -Libraries。
$requested = @()
foreach ($item in $Libraries) {
    foreach ($part in ($item -split "[,;]+")) {
        $name = $part.Trim()
        if ($name) { $requested += $name }
    }
}
$unknown = @($requested | Where-Object { $_ -ne "all" -and $order -notcontains $_ })
if ($unknown.Count -gt 0) {
    throw "未知依赖名：$($unknown -join ', ')；可选：all、$($order -join '、')"
}
if ($requested -contains "all") {
    $selected = $order
} else {
    $selected = @($order | Where-Object { $requested -contains $_ })
}
if ($selected.Count -eq 0) {
    throw "没有匹配的依赖名：$($requested -join ', ')"
}

if ($Clean -and (Test-Path -LiteralPath $externalRoot)) {
    Write-Host "==> 清理 external/" -ForegroundColor Yellow
    Remove-Item -LiteralPath $externalRoot -Recurse -Force
}

Write-Host ""
Write-Host "将准备：$($selected -join ', ')" -ForegroundColor Cyan
foreach ($name in $selected) {
    $script = Join-Path $PSScriptRoot "setup_$name.ps1"
    if (-not (Test-Path -LiteralPath $script)) {
        throw "缺少依赖脚本：$script"
    }
    # 子脚本内部的 native 命令各自检查退出码；异常会以 Stop 语义向上抛出。
    & $script
}

Write-Host ""
Write-Host "全部依赖已就绪（external/ 不入 Git）。" -ForegroundColor Green
Write-Host "下一步：cmake -S . -B build_vs 然后 cmake --build build_vs --config Release" -ForegroundColor Green
