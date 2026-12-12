# ---------------------------------------------------------------------------
# tinygltf v2.4.2（header-only）
# 固定到上游提交 3639a232（该提交的 tiny_gltf.h 版本注释为 v2.4.2，
# 仓库当前使用的 json.hpp / LICENSE 与该提交逐字节一致）。
# 输出：external/tinygltf/{tiny_gltf.h, json.hpp, LICENSE}
# 用法：powershell -ExecutionPolicy Bypass -File tools/setup_tinygltf.ps1
# ---------------------------------------------------------------------------

. (Join-Path $PSScriptRoot "setup_common.ps1")

$commit = "3639a23222afc0d26a1ede76d48033241c06ed89"
$base = "https://raw.githubusercontent.com/syoyo/tinygltf/$commit"

$header = Get-DependencyFile -Url "$base/tiny_gltf.h" -FileName "tinygltf-tiny_gltf.h" `
    -Sha256 "b4cfb7000de255d39ccd105e1cecbfa4aaef7b452ddf403a40c5edc2cd1030a6"
$json = Get-DependencyFile -Url "$base/json.hpp" -FileName "tinygltf-json.hpp" `
    -Sha256 "8a6dbf3bf01156f438d0ca7e78c2971bca50eec4ca6f0cf59adf3464c43bb9d5"
$license = Get-DependencyFile -Url "$base/LICENSE" -FileName "tinygltf-LICENSE" `
    -Sha256 "2ae461f8c8b78ed77c14e9c3b7e353ba277e44cb3dbfb5a6d380f76f2ae081a2"

if (-not (Select-String -LiteralPath $header -Pattern "v2\.4\.2" -Quiet)) {
    throw "tiny_gltf.h 版本注释不是 v2.4.2：$header"
}

$destination = Reset-ExternalDirectory -Name "tinygltf"
Write-SetupStep "安装 tinygltf v2.4.2 -> external/tinygltf"
Copy-Item -LiteralPath $header -Destination (Join-Path $destination "tiny_gltf.h") -Force
Copy-Item -LiteralPath $json -Destination (Join-Path $destination "json.hpp") -Force
Copy-Item -LiteralPath $license -Destination (Join-Path $destination "LICENSE") -Force

Write-Host "    tinygltf 就绪：external/tinygltf" -ForegroundColor Green
