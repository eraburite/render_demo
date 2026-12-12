# ---------------------------------------------------------------------------
# FreeType 2.10.2（源码编译为静态库）
# 输出：external/freetype/include/... + lib/freetype.lib
# 说明：关闭所有可选外部依赖（zlib/bzip2/png/harfbuzz/brotli），
#       使用 FreeType 自带的内置 zlib，保证脚本在干净机器上可直接编译。
# 用法：powershell -ExecutionPolicy Bypass -File tools/setup_freetype.ps1
# ---------------------------------------------------------------------------

. (Join-Path $PSScriptRoot "setup_common.ps1")

$archive = Get-DependencyFile `
    -Url "https://github.com/freetype/freetype/archive/refs/tags/VER-2-10-2.zip" `
    -FileName "freetype-2.10.2.zip" `
    -Sha256 "30f0fc5a7e4bd8a48d71bfdfb5de4f9deb0c3e0e9c9c1e0e03a8c9ac3a0ab7cc"

$source = Expand-DependencyArchive -Archive $archive -Name "freetype-2.10.2"
$build = Join-Path $script:BuildRoot "freetype-2.10.2"

Write-SetupStep "编译 FreeType 2.10.2（静态库，内置 zlib，Debug + Release）"
Invoke-DependencyCMake -SourceDir $source -BuildDir $build -Target "freetype" -Configs @("Release", "Debug") -Arguments @(
    "-DBUILD_SHARED_LIBS=OFF",
    # FreeType 2.10.2 仍声明 CMake < 3.5 的最低版本；CMake 4.x 默认拒绝，
    # 这里显式把策略下限抬到 3.5（只影响策略检查，不改变编译产物）。
    "-DCMAKE_POLICY_VERSION_MINIMUM=3.5",
    "-DCMAKE_DISABLE_FIND_PACKAGE_ZLIB=TRUE",
    "-DCMAKE_DISABLE_FIND_PACKAGE_BZip2=TRUE",
    "-DCMAKE_DISABLE_FIND_PACKAGE_PNG=TRUE",
    "-DCMAKE_DISABLE_FIND_PACKAGE_HarfBuzz=TRUE",
    "-DCMAKE_DISABLE_FIND_PACKAGE_BrotliDec=TRUE"
)

# 项目同时构建 Debug / Release；两个配置各留一份静态库，避免在 Debug 链接
# Release CRT 产物时触发 LNK4098。FreeType 的 Debug 库带 postfix d。
$releaseLibrary = Find-BuiltArtifact -Root $build -Filter "freetype.lib"
$debugLibrary = Find-BuiltArtifact -Root $build -Filter "freetyped.lib"
$destination = Reset-ExternalDirectory -Name "freetype"
Copy-DirectoryContents -Source (Join-Path $source "include") -Destination (Join-Path $destination "include")
New-Item -ItemType Directory -Force -Path (Join-Path $destination "lib") | Out-Null
Copy-Item -LiteralPath $releaseLibrary -Destination (Join-Path $destination "lib/freetype.lib") -Force
Copy-Item -LiteralPath $debugLibrary -Destination (Join-Path $destination "lib/freetyped.lib") -Force
Copy-Item -LiteralPath (Join-Path $source "docs/FTL.TXT") -Destination (Join-Path $destination "LICENSE.TXT") -Force

Assert-FileExists -Path (Join-Path $destination "include/ft2build.h")
Assert-FileExists -Path (Join-Path $destination "include/freetype/freetype.h")
Assert-FileExists -Path (Join-Path $destination "lib/freetype.lib")
Assert-FileExists -Path (Join-Path $destination "lib/freetyped.lib")
Write-Host "    FreeType 就绪：external/freetype/include + external/freetype/lib/{freetype,freetyped}.lib" -ForegroundColor Green
