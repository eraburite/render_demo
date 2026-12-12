# ---------------------------------------------------------------------------
# tinyobjloader v1.0.6（header-only）
# 输出：external/tiny_obj_loader.h
# 用法：powershell -ExecutionPolicy Bypass -File tools/setup_tinyobjloader.ps1
# ---------------------------------------------------------------------------

. (Join-Path $PSScriptRoot "setup_common.ps1")

$header = Get-DependencyFile `
    -Url "https://raw.githubusercontent.com/tinyobjloader/tinyobjloader/v1.0.6/tiny_obj_loader.h" `
    -FileName "tiny_obj_loader-1.0.6.h" `
    -Sha256 "740c4e262a6ac56940852671bbe3e5e162cba7325c59ef57f3d9efdba2c5244c"

if (-not (Select-String -LiteralPath $header -Pattern "version 1\.0\.6" -Quiet)) {
    throw "tiny_obj_loader.h 版本注释不是 1.0.6：$header"
}

New-Item -ItemType Directory -Force -Path $script:ExternalRoot | Out-Null
Write-SetupStep "安装 tinyobjloader v1.0.6 -> external/tiny_obj_loader.h"
Copy-Item -LiteralPath $header -Destination (Join-Path $script:ExternalRoot "tiny_obj_loader.h") -Force

Write-Host "    tinyobjloader 就绪：external/tiny_obj_loader.h" -ForegroundColor Green
