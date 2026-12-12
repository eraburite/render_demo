# ---------------------------------------------------------------------------
# GLM 1.0.2（header-only）
# 输出：external/glm/include/glm/... + copying.txt / readme.md
# 用法：powershell -ExecutionPolicy Bypass -File tools/setup_glm.ps1
# ---------------------------------------------------------------------------

. (Join-Path $PSScriptRoot "setup_common.ps1")

$archive = Get-DependencyFile `
    -Url "https://github.com/g-truc/glm/archive/refs/tags/1.0.2.zip" `
    -FileName "glm-1.0.2.zip" `
    -Sha256 "be64032585415ca7dbea0d614915bb8eec012adf7b4d4fea7ff6b5bd3e0b906a"

$source = Expand-DependencyArchive -Archive $archive -Name "glm-1.0.2"
$destination = Reset-ExternalDirectory -Name "glm"

Write-SetupStep "安装 GLM 1.0.2 -> external/glm"
Copy-DirectoryContents -Source (Join-Path $source "glm") -Destination (Join-Path $destination "include/glm")
Copy-Item -LiteralPath (Join-Path $source "copying.txt") -Destination $destination -Force
Copy-Item -LiteralPath (Join-Path $source "readme.md") -Destination $destination -Force

Assert-FileExists -Path (Join-Path $destination "include/glm/glm.hpp")
Write-Host "    GLM 就绪：external/glm/include/glm" -ForegroundColor Green
