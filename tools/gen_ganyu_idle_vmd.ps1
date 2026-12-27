# 生成 assets/animations/ganyu_idle.vmd：一段自编的 4 秒循环 FK 演示动画，
# 供 model_loading 配合 D:/Study/game/models/甘雨_by_原神/甘雨.pmx 使用。
# 只驱动标准 MMD 上半身/手臂/头部的 FK 骨（不含 IK/物理/morph），骨名按
# Shift-JIS 写入 VMD，用来验证 VMD 日文骨名 -> PMX UTF-16 骨名的按名绑定。
# 输出确定性：同一脚本重复运行得到逐字节相同的 VMD，不依赖外部资源。
$ErrorActionPreference = "Stop"

$outDir = Join-Path $PSScriptRoot "..\assets\animations"
$outPath = Join-Path $outDir "ganyu_idle.vmd"
New-Item -ItemType Directory -Force -Path $outDir | Out-Null

$sjis = [Text.Encoding]::GetEncoding(932)
$ms = New-Object IO.MemoryStream
$bw = New-Object IO.BinaryWriter($ms)

function Write-ZeroPadding([int]$count) {
    if ($count -gt 0) { $bw.Write((New-Object byte[] $count)) }
}

function Write-AsciiField([string]$text, [int]$length) {
    $bytes = [Text.Encoding]::ASCII.GetBytes($text)
    if ($bytes.Length -gt $length) { throw "ASCII field too long: $text" }
    $bw.Write($bytes)
    Write-ZeroPadding ($length - $bytes.Length)
}

function Write-SjisField([string]$text, [int]$length) {
    $bytes = $sjis.GetBytes($text)
    if ($bytes.Length -gt $length) { throw "Shift-JIS field too long: $text ($($bytes.Length) > $length)" }
    $bw.Write($bytes)
    Write-ZeroPadding ($length - $bytes.Length)
}

function Write-U32([uint32]$value) { $bw.Write($value) }
function Write-F32([double]$value) { $bw.Write([single]$value) }

# 轴角四元数（返回 x, y, z, w；VMD 文件里的分量顺序就是 x, y, z, w）。
function New-Quat([double]$ax, [double]$ay, [double]$az, [double]$degrees) {
    $len = [Math]::Sqrt($ax * $ax + $ay * $ay + $az * $az)
    if ($len -le 0.0) { return @(0.0, 0.0, 0.0, 1.0) }
    $half = $degrees * [Math]::PI / 360.0
    $s = [Math]::Sin($half) / $len
    $qx = $ax * $s
    $qy = $ay * $s
    $qz = $az * $s
    $qw = [Math]::Cos($half)
    return @($qx, $qy, $qz, $qw)
}

# Hamilton 积 a * b（先 b 后 a）。
function Multiply-Quat($a, $b) {
    $ax = $a[0]; $ay = $a[1]; $az = $a[2]; $aw = $a[3]
    $bx = $b[0]; $by = $b[1]; $bz = $b[2]; $bw = $b[3]
    $qx = $aw * $bx + $ax * $bw + $ay * $bz - $az * $by
    $qy = $aw * $by - $ax * $bz + $ay * $bw + $az * $bx
    $qz = $aw * $bz + $ax * $by - $ay * $bx + $az * $bw
    $qw = $aw * $bw - $ax * $bx - $ay * $by - $az * $bz
    return @($qx, $qy, $qz, $qw)
}

# 线性插值曲线（MMD 默认控制点 20/20/107/107）：x、y 控制点相同，求值恒为 y=t。
$linearRow = New-Object byte[] 16
for ($i = 0; $i -lt 16; ++$i) {
    if ($i -lt 8) { $linearRow[$i] = 20 } else { $linearRow[$i] = 107 }
}
$interp = New-Object byte[] 64
for ($copy = 0; $copy -lt 4; ++$copy) {
    [Array]::Copy($linearRow, 0, $interp, $copy * 16, 16)
}

function New-Key([int]$frame, [double[]]$translation, [double[]]$rotation) {
    return @{ frame = $frame; t = $translation; q = $rotation }
}

$identity = @(0.0, 0.0, 0.0, 1.0)
$tracks = @()

# センター：轻微上下呼吸 + 左右摇摆（单位与模型一致，约 0.18）
$tracks += @{
    name = "センター"
    keys = @(
        (New-Key 0   @(0.00,  0.00, 0.0) $identity),
        (New-Key 30  @(0.06, -0.18, 0.0) $identity),
        (New-Key 60  @(0.00,  0.00, 0.0) $identity),
        (New-Key 90  @(-0.06, -0.18, 0.0) $identity),
        (New-Key 120 @(0.00,  0.00, 0.0) $identity)
    )
}

# 上半身：左右侧倾（Z）+ 轻微转身（Y）+ 呼吸前倾（X）
$tracks += @{
    name = "上半身"
    keys = @(
        (New-Key 0   @(0,0,0) $identity),
        (New-Key 30  @(0,0,0) (Multiply-Quat (New-Quat 0 1 0 2.0) (Multiply-Quat (New-Quat 0 0 1 -2.0) (New-Quat 1 0 0 1.5)))),
        (New-Key 60  @(0,0,0) $identity),
        (New-Key 90  @(0,0,0) (Multiply-Quat (New-Quat 0 1 0 -2.0) (Multiply-Quat (New-Quat 0 0 1 2.0) (New-Quat 1 0 0 1.5)))),
        (New-Key 120 @(0,0,0) $identity)
    )
}

# 上半身2：跟随上半身的次级摆动
$tracks += @{
    name = "上半身2"
    keys = @(
        (New-Key 0   @(0,0,0) $identity),
        (New-Key 30  @(0,0,0) (Multiply-Quat (New-Quat 0 0 1 -1.5) (New-Quat 1 0 0 -1.0))),
        (New-Key 60  @(0,0,0) $identity),
        (New-Key 90  @(0,0,0) (Multiply-Quat (New-Quat 0 0 1 1.5) (New-Quat 1 0 0 -1.0))),
        (New-Key 120 @(0,0,0) $identity)
    )
}

$tracks += @{
    name = "首"
    keys = @(
        (New-Key 0   @(0,0,0) $identity),
        (New-Key 30  @(0,0,0) (New-Quat 0 0 1 1.0)),
        (New-Key 60  @(0,0,0) $identity),
        (New-Key 90  @(0,0,0) (New-Quat 0 0 1 -1.0)),
        (New-Key 120 @(0,0,0) $identity)
    )
}

# 頭：点头 + 左右看
$tracks += @{
    name = "頭"
    keys = @(
        (New-Key 0   @(0,0,0) $identity),
        (New-Key 30  @(0,0,0) (Multiply-Quat (New-Quat 0 1 0 4.0) (Multiply-Quat (New-Quat 1 0 0 4.0) (New-Quat 0 0 1 2.0)))),
        (New-Key 60  @(0,0,0) $identity),
        (New-Key 90  @(0,0,0) (Multiply-Quat (New-Quat 0 1 0 -4.0) (Multiply-Quat (New-Quat 1 0 0 -2.0) (New-Quat 0 0 1 -2.0)))),
        (New-Key 120 @(0,0,0) $identity)
    )
}

# 左腕：抬起挥手（绕 Z 正方向把 +X 侧手臂抬高）
$tracks += @{
    name = "左腕"
    keys = @(
        (New-Key 0   @(0,0,0) $identity),
        (New-Key 30  @(0,0,0) (New-Quat 0 0 1 58.0)),
        (New-Key 60  @(0,0,0) (New-Quat 0 0 1 72.0)),
        (New-Key 90  @(0,0,0) (New-Quat 0 0 1 60.0)),
        (New-Key 120 @(0,0,0) $identity)
    )
}

$tracks += @{
    name = "左ひじ"
    keys = @(
        (New-Key 0   @(0,0,0) $identity),
        (New-Key 30  @(0,0,0) (New-Quat 0 0 1 22.0)),
        (New-Key 60  @(0,0,0) (New-Quat 0 0 1 34.0)),
        (New-Key 90  @(0,0,0) (New-Quat 0 0 1 24.0)),
        (New-Key 120 @(0,0,0) $identity)
    )
}

# 左手首：挥手时左右摆动
$tracks += @{
    name = "左手首"
    keys = @(
        (New-Key 0   @(0,0,0) $identity),
        (New-Key 30  @(0,0,0) (New-Quat 0 0 1 15.0)),
        (New-Key 45  @(0,0,0) (New-Quat 0 0 1 -12.0)),
        (New-Key 60  @(0,0,0) (New-Quat 0 0 1 15.0)),
        (New-Key 75  @(0,0,0) (New-Quat 0 0 1 -12.0)),
        (New-Key 90  @(0,0,0) (New-Quat 0 0 1 15.0)),
        (New-Key 120 @(0,0,0) $identity)
    )
}

# 右臂：随身体轻微摆动
$tracks += @{
    name = "右腕"
    keys = @(
        (New-Key 0   @(0,0,0) $identity),
        (New-Key 30  @(0,0,0) (New-Quat 0 0 1 -4.0)),
        (New-Key 60  @(0,0,0) (New-Quat 0 0 1 -2.0)),
        (New-Key 90  @(0,0,0) (New-Quat 0 0 1 -4.0)),
        (New-Key 120 @(0,0,0) $identity)
    )
}

$tracks += @{
    name = "右ひじ"
    keys = @(
        (New-Key 0   @(0,0,0) $identity),
        (New-Key 30  @(0,0,0) (New-Quat 0 0 1 -6.0)),
        (New-Key 60  @(0,0,0) (New-Quat 0 0 1 -8.0)),
        (New-Key 90  @(0,0,0) (New-Quat 0 0 1 -6.0)),
        (New-Key 120 @(0,0,0) $identity)
    )
}

$tracks += @{
    name = "下半身"
    keys = @(
        (New-Key 0   @(0,0,0) $identity),
        (New-Key 30  @(0,0,0) (New-Quat 0 0 1 0.8)),
        (New-Key 60  @(0,0,0) $identity),
        (New-Key 90  @(0,0,0) (New-Quat 0 0 1 -0.8)),
        (New-Key 120 @(0,0,0) $identity)
    )
}

$totalKeys = 0
foreach ($track in $tracks) { $totalKeys += $track.keys.Count }

# 头部：30 字节版本串 + 20 字节模型名。
Write-AsciiField "Vocaloid Motion Data 0002" 30
Write-AsciiField "Ganyu" 20
Write-U32 ([uint32]$totalKeys)

foreach ($track in $tracks) {
    foreach ($key in $track.keys) {
        Write-SjisField $track.name 15
        Write-U32 ([uint32]$key.frame)
        Write-F32 $key.t[0]; Write-F32 $key.t[1]; Write-F32 $key.t[2]
        Write-F32 $key.q[0]; Write-F32 $key.q[1]; Write-F32 $key.q[2]; Write-F32 $key.q[3]
        $bw.Write($interp)
    }
}

# 可选的 morph / camera / light / shadow / IK 段全部为空。
for ($i = 0; $i -lt 5; ++$i) { Write-U32 0 }

$bw.Flush()
[IO.File]::WriteAllBytes($outPath, $ms.ToArray())
Write-Host "wrote $outPath ($($ms.Length) bytes, $totalKeys keys, $($tracks.Count) tracks)"
