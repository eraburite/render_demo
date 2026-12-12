# ---------------------------------------------------------------------------
# 三方依赖脚本公共层（由 tools/setup_*.ps1 点源引用，不直接执行）
#
# 约定：
#   * 下载缓存位于 $env:TEMP\render_demo-deps，按 SHA256 校验，校验失败自动重下；
#   * 源码解压到缓存目录，编译产物统一安装到仓库 external/<库名>；
#   * GitHub 在本机走 schannel 时吊销检查会失败，因此 curl 固定带
#     --ssl-no-revoke；没有 curl.exe 时回退到 Invoke-WebRequest；
#   * 调用 MSBuild 前清除 http_proxy / https_proxy：Windows 环境变量名
#     大小写不敏感，同时存在两种写法会让 MSBuild 报 MSB6001（见 DESIGN.md 26.5）。
# ---------------------------------------------------------------------------

$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest

$script:RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$script:ExternalRoot = Join-Path $script:RepoRoot "external"
$script:DownloadRoot = Join-Path $env:TEMP "render_demo-deps"
$script:SourceRoot = Join-Path $script:DownloadRoot "src"
$script:BuildRoot = Join-Path $script:DownloadRoot "build"

function Write-SetupStep {
    param([Parameter(Mandatory)][string]$Message)
    Write-Host ""
    Write-Host "==> $Message" -ForegroundColor Cyan
}

function Reset-Directory {
    param([Parameter(Mandatory)][string]$Path)
    if (Test-Path -LiteralPath $Path) {
        Remove-Item -LiteralPath $Path -Recurse -Force
    }
    New-Item -ItemType Directory -Force -Path $Path | Out-Null
}

function Reset-ExternalDirectory {
    # 只清理并重建 external/<库名>，绝不触碰 external/ 下的其他目录。
    param([Parameter(Mandatory)][string]$Name)
    $path = Join-Path $script:ExternalRoot $Name
    Reset-Directory -Path $path
    return $path
}

function Get-DependencyFile {
    # 下载并校验一个文件；已缓存且哈希一致时直接复用。
    param(
        [Parameter(Mandatory)][string]$Url,
        [Parameter(Mandatory)][string]$FileName,
        [Parameter(Mandatory)][string]$Sha256
    )

    New-Item -ItemType Directory -Force -Path $script:DownloadRoot | Out-Null
    $destination = Join-Path $script:DownloadRoot $FileName
    $expected = $Sha256.ToLowerInvariant()

    if (Test-Path -LiteralPath $destination) {
        $actual = (Get-FileHash -LiteralPath $destination -Algorithm SHA256).Hash.ToLowerInvariant()
        if ($actual -eq $expected) {
            Write-Host "    使用缓存 $destination"
            return $destination
        }
        Write-Host "    缓存哈希不匹配，重新下载 $FileName" -ForegroundColor Yellow
        Remove-Item -LiteralPath $destination -Force
    }

    Write-Host "    下载 $Url"
    $curl = Get-Command curl.exe -ErrorAction SilentlyContinue
    if ($curl) {
        & $curl.Source --ssl-no-revoke --location --fail --retry 5 --retry-delay 5 `
            --output $destination $Url
        if ($LASTEXITCODE -ne 0) {
            throw "下载失败（curl 退出码 $LASTEXITCODE）：$Url"
        }
    } else {
        Invoke-WebRequest -UseBasicParsing -Uri $Url -OutFile $destination
    }

    $actual = (Get-FileHash -LiteralPath $destination -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($actual -ne $expected) {
        Remove-Item -LiteralPath $destination -Force
        throw "SHA256 校验失败：$FileName`n  期望 $expected`n  实际 $actual"
    }
    return $destination
}

function Expand-DependencyArchive {
    # 解压到缓存下的独立目录，返回压缩包内唯一的顶层目录。
    param(
        [Parameter(Mandatory)][string]$Archive,
        [Parameter(Mandatory)][string]$Name
    )

    $destination = Join-Path $script:SourceRoot $Name
    Reset-Directory -Path $destination
    Expand-Archive -LiteralPath $Archive -DestinationPath $destination -Force

    $directories = @(Get-ChildItem -LiteralPath $destination -Directory)
    if ($directories.Count -eq 1) {
        return $directories[0].FullName
    }
    return $destination
}

function Clear-ProxyEnvironment {
    # MSBuild 对大小写不敏感的环境变量名会重复添加而报 MSB6001。
    foreach ($name in @("http_proxy", "https_proxy", "all_proxy")) {
        Remove-Item -LiteralPath "Env:$name" -ErrorAction SilentlyContinue
    }
}

function Invoke-DependencyCMake {
    # 一次 configure，按需构建多个配置（多配置生成器下共享同一个构建目录）；
    # 生成器默认交给 CMake 选择（Windows 上即本机最新 Visual Studio），
    # 可用 CMAKE_GENERATOR 覆盖。
    param(
        [Parameter(Mandatory)][string]$SourceDir,
        [Parameter(Mandatory)][string]$BuildDir,
        [string[]]$Arguments = @(),
        [string]$Target = "",
        [string[]]$Configs = @("Release")
    )

    Reset-Directory -Path $BuildDir
    $configure = @("-S", $SourceDir, "-B", $BuildDir, "-DCMAKE_BUILD_TYPE=$($Configs[0])")
    if ($env:CMAKE_GENERATOR) {
        $configure = @("-G", $env:CMAKE_GENERATOR) + $configure
    }
    $configure += $Arguments

    Clear-ProxyEnvironment
    Write-Host "    cmake $($configure -join ' ')"
    & cmake @configure
    if ($LASTEXITCODE -ne 0) {
        throw "CMake 配置失败：$SourceDir"
    }

    foreach ($config in $Configs) {
        $build = @("--build", $BuildDir, "--config", $config)
        if ($Target) {
            $build += @("--target", $Target)
        }
        Write-Host "    cmake $($build -join ' ')"
        & cmake @build
        if ($LASTEXITCODE -ne 0) {
            throw "CMake 构建失败：$Target（$config）"
        }
    }
}

function Find-BuiltArtifact {
    # 在构建目录里找指定文件，优先 Release 子目录，避免误选 Debug 产物。
    param(
        [Parameter(Mandatory)][string]$Root,
        [Parameter(Mandatory)][string]$Filter
    )

    $matches = @(Get-ChildItem -LiteralPath $Root -Recurse -File -Filter $Filter -ErrorAction SilentlyContinue)
    if ($matches.Count -eq 0) {
        throw "未找到构建产物 $Filter（搜索根目录 $Root）"
    }
    $release = @($matches | Where-Object { $_.FullName -match "[\\/]Release[\\/]" })
    if ($release.Count -gt 0) {
        return $release[0].FullName
    }
    return $matches[0].FullName
}

function Copy-DirectoryContents {
    # Copy-Item -Recurse 在目标已存在时会多套一层目录，这里显式保证语义。
    param(
        [Parameter(Mandatory)][string]$Source,
        [Parameter(Mandatory)][string]$Destination
    )
    New-Item -ItemType Directory -Force -Path $Destination | Out-Null
    Copy-Item -Path (Join-Path $Source "*") -Destination $Destination -Recurse -Force
}

function Assert-FileExists {
    param(
        [Parameter(Mandatory)][string]$Path,
        [string]$Hint = ""
    )
    if (-not (Test-Path -LiteralPath $Path)) {
        $message = "缺少文件：$Path"
        if ($Hint) { $message += "`n$Hint" }
        throw $message
    }
}
