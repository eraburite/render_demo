# ---------------------------------------------------------------------------
# assimp 5.4.3（源码编译共享库；加载器在运行期用 LoadLibraryW 动态绑定）
# 输出：external/assimp/include/assimp/... + external/assimp/bin/assimp-*.dll
# 说明：头文件与 DLL 来自同一次构建，避免 aiScene ABI 错配；头文件是编译期
#       必需，DLL 缺失只让 assimp 格式降级，不影响其余示例。
# 用法：powershell -ExecutionPolicy Bypass -File tools/setup_assimp.ps1
# ---------------------------------------------------------------------------

. (Join-Path $PSScriptRoot "setup_common.ps1")

$archive = Get-DependencyFile `
    -Url "https://github.com/assimp/assimp/archive/refs/tags/v5.4.3.zip" `
    -FileName "assimp-5.4.3.zip" `
    -Sha256 "795c29716f4ac123b403e53b677e9f32a8605c4a7b2d9904bfaae3f4053b506d"

$source = Expand-DependencyArchive -Archive $archive -Name "assimp-5.4.3"
$build = Join-Path $script:BuildRoot "assimp-5.4.3"

Write-SetupStep "编译 assimp 5.4.3（共享库，内置 zlib）"
Invoke-DependencyCMake -SourceDir $source -BuildDir $build -Target "assimp" -Arguments @(
    "-DBUILD_SHARED_LIBS=ON",
    "-DASSIMP_BUILD_TESTS=OFF",
    "-DASSIMP_BUILD_ASSIMP_TOOLS=OFF",
    "-DASSIMP_BUILD_SAMPLES=OFF",
    "-DASSIMP_INSTALL=OFF",
    "-DASSIMP_BUILD_ZLIB=ON",
    "-DASSIMP_IGNORE_GIT_HASH=ON",
    "-DASSIMP_WARNINGS_AS_ERRORS=OFF"
)

$dll = Find-BuiltArtifact -Root $build -Filter "assimp-*.dll"
$destination = Reset-ExternalDirectory -Name "assimp"
$includeDestination = Join-Path $destination "include/assimp"
Copy-DirectoryContents -Source (Join-Path $source "include/assimp") -Destination $includeDestination

# config.h / revision.h 由 CMake 从 *.in 生成，安装时一并覆盖到源码头目录。
$generated = Join-Path $build "include/assimp"
if (Test-Path -LiteralPath $generated) {
    Copy-DirectoryContents -Source $generated -Destination $includeDestination
}

New-Item -ItemType Directory -Force -Path (Join-Path $destination "bin") | Out-Null
Copy-Item -LiteralPath $dll -Destination (Join-Path $destination "bin") -Force
Copy-Item -LiteralPath (Join-Path $source "LICENSE") -Destination $destination -Force

Assert-FileExists -Path (Join-Path $includeDestination "scene.h")
Assert-FileExists -Path (Join-Path $includeDestination "config.h")
Write-Host "    assimp 就绪：external/assimp/include + external/assimp/bin/$(Split-Path -Leaf $dll)" -ForegroundColor Green
