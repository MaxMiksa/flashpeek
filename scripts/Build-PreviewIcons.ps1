$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing

$iconDir = Join-Path $PSScriptRoot '..\assets\icons'
$trayDir = Join-Path $PSScriptRoot '..\windows\hotkey'
$light = '#1C274C'
$dark = '#DCE4F7'
$sizes = 16,24,32,48,64,128,256
$traySizes = 16,20,24,32
$culture = [Globalization.CultureInfo]::InvariantCulture
$utf8 = [Text.UTF8Encoding]::new($false)

function Write-Svg([string]$name, [string]$svg) {
    [IO.File]::WriteAllText((Join-Path $iconDir $name), $svg, $utf8)
}

# The canonical Solar paths use only absolute M, C, L, H, V and Z commands.
# Parse that subset into GDI+ without a browser, keeping cubic curves and the eye's even-odd cutout.
function New-SolarPath([System.Xml.XmlElement]$node) {
    $fillMode = if ($node.GetAttribute('fill-rule') -eq 'evenodd') { 'Alternate' } else { 'Winding' }
    $path = [Drawing.Drawing2D.GraphicsPath]::new([Drawing.Drawing2D.FillMode]$fillMode)
    foreach ($segment in [regex]::Matches($node.GetAttribute('d'), '([A-Za-z])([^A-Za-z]*)')) {
        $n = @([regex]::Matches($segment.Groups[2].Value, '-?(?:\d+(?:\.\d*)?|\.\d+)') |
            ForEach-Object { [single]::Parse($_.Value, $culture) })
        switch -CaseSensitive ($segment.Groups[1].Value) {
            'M' { $path.StartFigure(); $x = $n[0]; $y = $n[1]; $startX = $x; $startY = $y }
            'C' { $path.AddBezier($x, $y, $n[0], $n[1], $n[2], $n[3], $n[4], $n[5]); $x = $n[4]; $y = $n[5] }
            'L' { $path.AddLine($x, $y, $n[0], $n[1]); $x = $n[0]; $y = $n[1] }
            'H' { $path.AddLine($x, $y, $n[0], $y); $x = $n[0] }
            'V' { $path.AddLine($x, $y, $x, $n[0]); $y = $n[0] }
            'Z' { $path.CloseFigure(); $x = $startX; $y = $startY }
            default { throw "Unsupported Solar path command: $_" }
        }
    }
    return $path
}

function New-IconFrame([int]$size) {
    # Rasterize each frame independently with 8x supersampling for clean small edges.
    $renderSize = $size * 8
    $canvas = [Drawing.Bitmap]::new($renderSize, $renderSize, 'Format32bppPArgb')
    $frame = [Drawing.Bitmap]::new($size, $size, 'Format32bppArgb')
    $graphics = [Drawing.Graphics]::FromImage($canvas)
    $resampler = [Drawing.Graphics]::FromImage($frame)
    try {
        $graphics.Clear([Drawing.Color]::Transparent)
        $graphics.SmoothingMode = 'AntiAlias'
        # The original 1.25..22.75 bounds already fill about 90% of the 24-unit viewBox.
        $graphics.ScaleTransform($renderSize / 24, $renderSize / 24)
        foreach ($path in $cornerPaths) { $graphics.FillPath($cornerBrush, $path) }
        foreach ($path in $eyePaths) { $graphics.FillPath($eyeBrush, $path) }
        $resampler.CompositingMode = 'SourceCopy'
        $resampler.InterpolationMode = 'HighQualityBilinear'
        $resampler.PixelOffsetMode = 'Half'
        $resampler.DrawImage($canvas, 0, 0, $size, $size)
        return $frame
    } catch {
        $frame.Dispose()
        throw
    } finally {
        $resampler.Dispose()
        $graphics.Dispose()
        $canvas.Dispose()
    }
}

function ConvertTo-TrayDib([Drawing.Bitmap]$frame, [Drawing.Color]$color) {
    $size = $frame.Width
    $maskStride = [int][Math]::Ceiling($size / 32) * 4
    $stream = [IO.MemoryStream]::new()
    $dib = [IO.BinaryWriter]::new($stream)
    try {
        $dib.Write([uint32]40)            # BITMAPINFOHEADER
        $dib.Write([int]$size)
        $dib.Write([int](2 * $size))      # Combined XOR and AND heights
        $dib.Write([uint16]1)
        $dib.Write([uint16]32)
        $dib.Write([byte[]]::new(24))     # BI_RGB and unused header fields
        $mask = [byte[]]::new($maskStride * $size)
        for ($row = 0; $row -lt $size; $row++) {
            for ($x = 0; $x -lt $size; $x++) {
                $alpha = $frame.GetPixel($x, $size - 1 - $row).A
                if ($alpha -eq 0) {
                    $dib.Write([uint32]0)
                    $i = $row * $maskStride + ($x -shr 3)
                    $mask[$i] = $mask[$i] -bor (0x80 -shr ($x -band 7))
                } else {
                    $dib.Write($color.B)
                    $dib.Write($color.G)
                    $dib.Write($color.R)
                    $dib.Write($alpha)
                }
            }
        }
        $dib.Write($mask)
        return ,$stream.ToArray()
    } finally { $dib.Dispose() }
}

function ConvertTo-IconPng([Drawing.Bitmap]$frame, [Drawing.Color]$color) {
    # GDI+ resamples premultiplied pixels; restore the exact RGB while keeping the shared alpha silhouette.
    $rect = [Drawing.Rectangle]::new(0, 0, $frame.Width, $frame.Height)
    $bits = $frame.LockBits($rect, 'ReadWrite', 'Format32bppArgb')
    try {
        $pixels = [byte[]]::new($bits.Stride * $frame.Height)
        [Runtime.InteropServices.Marshal]::Copy($bits.Scan0, $pixels, 0, $pixels.Length)
        for ($i = 0; $i -lt $pixels.Length; $i += 4) {
            if ($pixels[$i + 3] -eq 0) { continue }
            $pixels[$i] = $color.B
            $pixels[$i + 1] = $color.G
            $pixels[$i + 2] = $color.R
        }
        [Runtime.InteropServices.Marshal]::Copy($pixels, 0, $bits.Scan0, $pixels.Length)
    } finally { $frame.UnlockBits($bits) }
    $stream = [IO.MemoryStream]::new()
    try {
        $frame.Save($stream, [Drawing.Imaging.ImageFormat]::Png)
        return ,$stream.ToArray()
    } finally { $stream.Dispose() }
}

function Write-Ico([string]$path, [int[]]$dimensions, [hashtable]$frames) {
    $ico = [IO.BinaryWriter]::new([IO.File]::Create($path))
    try {
        $ico.Write([uint16]0)             # Reserved
        $ico.Write([uint16]1)             # ICO, not CUR
        $ico.Write([uint16]$dimensions.Count)
        $offset = 6 + 16 * $dimensions.Count
        foreach ($size in $dimensions) {
            $dimension = [byte]($size % 256)
            $ico.Write([byte[]]@($dimension, $dimension, 0, 0))
            $ico.Write([uint16]1)         # Color planes
            $ico.Write([uint16]32)        # RGBA
            $ico.Write([uint32]$frames[$size].Length)
            $ico.Write([uint32]$offset)
            $offset += $frames[$size].Length
        }
        foreach ($size in $dimensions) { $ico.Write([byte[]]$frames[$size]) }
    } finally { $ico.Dispose() }
}

$svg = [IO.File]::ReadAllText((Join-Path $iconDir 'preview-light.svg')).Replace("`r`n", "`n")
$symbol = [regex]::Match($svg, '(?s)<svg[^>]*>\s*\n(.*)\n</svg>').Groups[1].Value
[xml]$source = $svg
$cornerPaths = @($source.svg.g.path | ForEach-Object { New-SolarPath $_ })
$eyePaths = @($source.svg.path | ForEach-Object { New-SolarPath $_ })
$cornerOpacity = [double]::Parse($source.svg.g.opacity, $culture)
$ink = [Drawing.ColorTranslator]::FromHtml($light)
$eyeBrush = [Drawing.SolidBrush]::new($ink)
$cornerBrush = [Drawing.SolidBrush]::new([Drawing.Color]::FromArgb([int](255 * $cornerOpacity), $ink))

try {
    Write-Svg 'preview-dark.svg' ($svg.Replace($light, $dark))
    $css = "  <style>`n    @media (prefers-color-scheme: dark) { .preview-adaptive-logo { fill: $dark; } }`n  </style>"
    Write-Svg 'preview-adaptive.svg' ($svg.Replace('<svg ', '<svg class="preview-adaptive-logo" ').Replace("`n$symbol", "`n$css`n$symbol"))

    $lightFrames = @{}
    $darkFrames = @{}
    $trayLightFrames = @{}
    $trayDarkFrames = @{}
    $darkInk = [Drawing.ColorTranslator]::FromHtml($dark)
    foreach ($size in ($sizes + $traySizes | Sort-Object -Unique)) {
        $frame = New-IconFrame $size
        try {
            if ($size -in $sizes) {
                $lightFrames[$size] = ConvertTo-IconPng $frame $ink
                $darkFrames[$size] = ConvertTo-IconPng $frame $darkInk
            }
            if ($size -in $traySizes) {
                $trayLightFrames[$size] = ConvertTo-TrayDib $frame $ink
                $trayDarkFrames[$size] = ConvertTo-TrayDib $frame $darkInk
            }
        } finally { $frame.Dispose() }
    }
    [IO.File]::WriteAllBytes((Join-Path $iconDir 'preview-light-256.png'), $lightFrames[256])
    [IO.File]::WriteAllBytes((Join-Path $iconDir 'preview-dark-256.png'), $darkFrames[256])
    Write-Ico (Join-Path $iconDir 'preview-light.ico') $sizes $lightFrames
    Write-Ico (Join-Path $iconDir 'preview-dark.ico') $sizes $darkFrames
    Copy-Item -LiteralPath (Join-Path $iconDir 'preview-light.ico') -Destination (Join-Path $iconDir 'preview.ico')
    Copy-Item -LiteralPath (Join-Path $iconDir 'preview-light-256.png') -Destination (Join-Path $iconDir 'preview-256.png')
    Write-Ico (Join-Path $trayDir 'preview-tray.ico') $traySizes $trayLightFrames
    Write-Ico (Join-Path $trayDir 'preview-tray-dark.ico') $traySizes $trayDarkFrames
} finally {
    foreach ($item in ($cornerPaths + $eyePaths + @($cornerBrush, $eyeBrush))) {
        $item.Dispose()
    }
}
