# ---------------------------------------------------------------------------
# stb_image v2.21（header-only）
# 固定到上游提交 c963e409：该版本与仓库原先入库的 stb_image.h 逐字节一致，
# 保证纹理 / 模型贴图解码结果不发生漂移。
# 输出：external/stb_image.h
# 用法：powershell -ExecutionPolicy Bypass -File tools/setup_stb_image.ps1
# ---------------------------------------------------------------------------

. (Join-Path $PSScriptRoot "setup_common.ps1")

$header = Get-DependencyFile `
    -Url "https://raw.githubusercontent.com/nothings/stb/c963e40972825ca2165464dfba32dae44b59a45c/stb_image.h" `
    -FileName "stb_image-2.21.h" `
    -Sha256 "599c64066c333d9b125d65f3394de642a42cf4888c3626535dcf62fcfaee1227"

if (-not (Select-String -LiteralPath $header -Pattern "stb_image - v2\.21" -Quiet)) {
    throw "stb_image.h 版本不是 v2.21：$header"
}

New-Item -ItemType Directory -Force -Path $script:ExternalRoot | Out-Null
Write-SetupStep "安装 stb_image v2.21 -> external/stb_image.h"
Copy-Item -LiteralPath $header -Destination (Join-Path $script:ExternalRoot "stb_image.h") -Force

Write-Host "    stb_image 就绪：external/stb_image.h" -ForegroundColor Green
