# ---------------------------------------------------------------------------
# GLFW 3.4.0（源码编译为 MSVC 静态库）
# 输出：external/glfw/include/GLFW/... + lib/glfw3.lib
# 用法：powershell -ExecutionPolicy Bypass -File tools/setup_glfw.ps1
# ---------------------------------------------------------------------------

. (Join-Path $PSScriptRoot "setup_common.ps1")

$archive = Get-DependencyFile `
    -Url "https://github.com/glfw/glfw/archive/refs/tags/3.4.zip" `
    -FileName "glfw-3.4.zip" `
    -Sha256 "a133ddc3d3c66143eba9035621db8e0bcf34dba1ee9514a9e23e96afd39fd57a"

$source = Expand-DependencyArchive -Archive $archive -Name "glfw-3.4"
$build = Join-Path $script:BuildRoot "glfw-3.4"

Write-SetupStep "编译 GLFW 3.4.0（静态库，Debug + Release）"
Invoke-DependencyCMake -SourceDir $source -BuildDir $build -Target "glfw" -Configs @("Release", "Debug") -Arguments @(
    "-DGLFW_BUILD_EXAMPLES=OFF",
    "-DGLFW_BUILD_TESTS=OFF",
    "-DGLFW_BUILD_DOCS=OFF",
    "-DGLFW_INSTALL=OFF",
    "-DBUILD_SHARED_LIBS=OFF"
)

$releaseLibrary = Find-BuiltArtifact -Root $build -Filter "glfw3.lib"
$debugLibrary = Get-ChildItem -LiteralPath $build -Recurse -File -Filter "glfw3.lib" |
    Where-Object { $_.FullName -match "[\\/]Debug[\\/]" } |
    Select-Object -First 1
if (-not $debugLibrary) {
    throw "未找到 GLFW Debug 静态库（搜索根目录 $build）"
}

$destination = Reset-ExternalDirectory -Name "glfw"
Copy-DirectoryContents -Source (Join-Path $source "include") -Destination (Join-Path $destination "include")
New-Item -ItemType Directory -Force -Path (Join-Path $destination "lib") | Out-Null
Copy-Item -LiteralPath $releaseLibrary -Destination (Join-Path $destination "lib/glfw3.lib") -Force
# GLFW 的 Debug/Release 同名，加 d 后缀区分，供 CMake 按配置选择。
Copy-Item -LiteralPath $debugLibrary.FullName -Destination (Join-Path $destination "lib/glfw3d.lib") -Force
Copy-Item -LiteralPath (Join-Path $source "LICENSE.md") -Destination $destination -Force

Assert-FileExists -Path (Join-Path $destination "include/GLFW/glfw3.h")
Assert-FileExists -Path (Join-Path $destination "lib/glfw3.lib")
Assert-FileExists -Path (Join-Path $destination "lib/glfw3d.lib")
Write-Host "    GLFW 就绪：external/glfw/include + external/glfw/lib/{glfw3,glfw3d}.lib" -ForegroundColor Green
