# Draws res\app.ico: a dark rounded square holding a small treemap of four colored blocks (the
# page's first category colors), as PNG images from 16 to 256 px. Rerun after changing the design,
# then rebuild.
#   powershell -ExecutionPolicy Bypass -File tools\make-icon.ps1
# ASCII-only on purpose: PowerShell 5.1 reads a BOM-less .ps1 as the ANSI codepage.
Add-Type -AssemblyName System.Drawing
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$sizes = 16, 20, 24, 32, 40, 48, 64, 256
$pngs = New-Object 'System.Collections.Generic.List[byte[]]'

function Fill-Round($g, $brush, [single]$x, [single]$y, [single]$w, [single]$h, [single]$r) {
    $path = New-Object System.Drawing.Drawing2D.GraphicsPath
    if ($r -lt 0.5) {
        $path.AddRectangle((New-Object System.Drawing.RectangleF $x, $y, $w, $h))
    } else {
        $d = 2 * $r
        $path.AddArc($x, $y, $d, $d, 180, 90)
        $path.AddArc($x + $w - $d, $y, $d, $d, 270, 90)
        $path.AddArc($x + $w - $d, $y + $h - $d, $d, $d, 0, 90)
        $path.AddArc($x, $y + $h - $d, $d, $d, 90, 90)
        $path.CloseFigure()
    }
    $g.FillPath($brush, $path)
}

function Color($hex) {
    return [System.Drawing.Color]::FromArgb(255, [Convert]::ToInt32($hex.Substring(0, 2), 16),
        [Convert]::ToInt32($hex.Substring(2, 2), 16), [Convert]::ToInt32($hex.Substring(4, 2), 16))
}

foreach ($s in $sizes) {
    $bmp = New-Object System.Drawing.Bitmap $s, $s, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality

    # Background: a dark rounded square, corner radius ~23%.
    $w = [single]$s
    $bg = New-Object System.Drawing.SolidBrush (Color '23272f')
    Fill-Round $g $bg 0 0 $w $w ($w * 0.23)

    # The treemap: inset, with a gap between blocks that stays at least one pixel.
    $pad = [math]::Max(2, [math]::Round($w * 0.16))
    $gap = [math]::Max(1, [math]::Round($w * 0.045))
    $r = [math]::Max(0, $w * 0.035)
    $inner = $w - 2 * $pad
    $leftW = [math]::Round($inner * 0.56)
    $rightX = $pad + $leftW + $gap
    $rightW = $w - $pad - $rightX
    $topH = [math]::Round($inner * 0.55)
    $botY = $pad + $topH + $gap
    $botH = $w - $pad - $botY
    $botLeftW = [math]::Round(($rightW - $gap) * 0.55)

    Fill-Round $g (New-Object System.Drawing.SolidBrush (Color '338ced')) $pad $pad $leftW $inner $r
    Fill-Round $g (New-Object System.Drawing.SolidBrush (Color 'e76624')) $rightX $pad $rightW $topH $r
    Fill-Round $g (New-Object System.Drawing.SolidBrush (Color '00a888')) $rightX $botY $botLeftW $botH $r
    Fill-Round $g (New-Object System.Drawing.SolidBrush (Color 'd28e05')) ($rightX + $botLeftW + $gap) $botY ($rightW - $botLeftW - $gap) $botH $r

    $g.Dispose()
    $ms = New-Object System.IO.MemoryStream
    $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
    $bmp.Dispose()
    $pngs.Add($ms.ToArray())
}

# ICO: header, one 16-byte entry per image, then the PNG data.
$out = New-Object System.IO.MemoryStream
$bw = New-Object System.IO.BinaryWriter $out
$bw.Write([uint16]0); $bw.Write([uint16]1); $bw.Write([uint16]$sizes.Count)
$offset = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) {
    $px = [byte]($sizes[$i] % 256)   # 256 is written as 0
    $bw.Write($px); $bw.Write($px); $bw.Write([byte]0); $bw.Write([byte]0)
    $bw.Write([uint16]1); $bw.Write([uint16]32)
    $bw.Write([uint32]$pngs[$i].Length); $bw.Write([uint32]$offset)
    $offset += $pngs[$i].Length
}
foreach ($p in $pngs) { $bw.Write($p) }
$bw.Flush()
$ico = Join-Path $root "res\app.ico"
[System.IO.File]::WriteAllBytes($ico, $out.ToArray())
Write-Host "Wrote $ico ($([math]::Round($out.Length / 1KB)) KB)"
