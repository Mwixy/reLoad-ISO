# Generates res\reload.ico (build-time asset only; the app itself is pure C++/Win32).
param([string]$Out = (Join-Path $PSScriptRoot "..\res\reload.ico"))
Add-Type -AssemblyName System.Drawing
$sizes = 16, 20, 24, 32, 40, 48, 64, 128, 256
$images = @()
foreach ($s in $sizes) {
    $bmp = New-Object System.Drawing.Bitmap $s, $s, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = 'AntiAlias'; $g.PixelOffsetMode = 'HighQuality'
    $g.Clear([System.Drawing.Color]::Transparent)
    $r = $s * 0.24; $d = $r * 2; $w = $s - 1
    $p = New-Object System.Drawing.Drawing2D.GraphicsPath
    $p.AddArc(0, 0, $d, $d, 180, 90); $p.AddArc($w - $d, 0, $d, $d, 270, 90)
    $p.AddArc($w - $d, $w - $d, $d, $d, 0, 90); $p.AddArc(0, $w - $d, $d, $d, 90, 90); $p.CloseFigure()
    $c1 = [System.Drawing.Color]::FromArgb(59, 130, 246); $c2 = [System.Drawing.Color]::FromArgb(139, 92, 246)
    $br = New-Object System.Drawing.Drawing2D.LinearGradientBrush ([System.Drawing.PointF]::new(0, 0)), ([System.Drawing.PointF]::new($s, $s)), $c1, $c2
    $g.FillPath($br, $p)
    $m = $s * 0.25; $dd = $s - 2 * $m; $cx = $s / 2; $cy = $s / 2; $rad = $dd / 2
    $pen = New-Object System.Drawing.Pen ([System.Drawing.Color]::White), ([Math]::Max(1.3, $s * 0.085))
    $pen.StartCap = 'Round'; $pen.EndCap = 'Round'
    $g.DrawArc($pen, [single]$m, [single]$m, [single]$dd, [single]$dd, -50, 290)
    $a = (240.0) * [Math]::PI / 180.0
    $ex = $cx + $rad * [Math]::Cos($a); $ey = $cy + $rad * [Math]::Sin($a)
    $tx = - [Math]::Sin($a); $ty = [Math]::Cos($a); $nx = [Math]::Cos($a); $ny = [Math]::Sin($a); $L = $s * 0.16
    $pts = [System.Drawing.PointF[]]@(
        [System.Drawing.PointF]::new($ex + $tx * $L, $ey + $ty * $L),
        [System.Drawing.PointF]::new($ex + $nx * $L * 0.75, $ey + $ny * $L * 0.75),
        [System.Drawing.PointF]::new($ex - $nx * $L * 0.75, $ey - $ny * $L * 0.75))
    $g.FillPolygon([System.Drawing.Brushes]::White, $pts)
    $dot = $s * 0.14
    $g.FillEllipse([System.Drawing.Brushes]::White, [single]($cx - $dot / 2), [single]($cy - $dot / 2), [single]$dot, [single]$dot)
    $g.Dispose()
    $ms = New-Object System.IO.MemoryStream
    $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
    $images += , @{ Size = $s; Data = $ms.ToArray() }
    $bmp.Dispose()
}
$fs = New-Object System.IO.MemoryStream
$bw = New-Object System.IO.BinaryWriter $fs
$bw.Write([UInt16]0); $bw.Write([UInt16]1); $bw.Write([UInt16]$images.Count)
$offset = 6 + 16 * $images.Count
foreach ($img in $images) {
    $dim = if ($img.Size -ge 256) { 0 } else { $img.Size }
    $bw.Write([byte]$dim); $bw.Write([byte]$dim); $bw.Write([byte]0); $bw.Write([byte]0)
    $bw.Write([UInt16]1); $bw.Write([UInt16]32); $bw.Write([UInt32]$img.Data.Length); $bw.Write([UInt32]$offset)
    $offset += $img.Data.Length
}
foreach ($img in $images) { $bw.Write($img.Data) }
$bw.Flush()
[System.IO.File]::WriteAllBytes((Resolve-Path (Split-Path $Out)).Path + "\" + (Split-Path $Out -Leaf), $fs.ToArray())
Write-Host "Wrote $Out"
