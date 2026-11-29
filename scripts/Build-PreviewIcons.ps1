$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing

$iconDir = Join-Path $PSScriptRoot '..\assets\icons'
$light = '#1C274C'
$dark = '#DCE4F7'
$sizes = 16,24,32,48,64,128,256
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
    $stream = [IO.MemoryStream]::new()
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
        $frame.Save($stream, [Drawing.Imaging.ImageFormat]::Png)
        return ,$stream.ToArray()
    } finally {
        $stream.Dispose()
        $resampler.Dispose()
        $graphics.Dispose()
        $frame.Dispose()
        $canvas.Dispose()
    }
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

    $frames = @{}
    foreach ($size in $sizes) { $frames[$size] = New-IconFrame $size }
    [IO.File]::WriteAllBytes((Join-Path $iconDir 'preview-256.png'), $frames[256])
    $ico = [IO.BinaryWriter]::new([IO.File]::Create((Join-Path $iconDir 'preview.ico')))
    try {
        $ico.Write([uint16]0)             # Reserved
        $ico.Write([uint16]1)             # ICO, not CUR
        $ico.Write([uint16]$sizes.Count)
        $offset = 6 + 16 * $sizes.Count
        foreach ($size in $sizes) {
            $dimension = [byte]($size % 256)
            $ico.Write([byte[]]@($dimension, $dimension, 0, 0))
            $ico.Write([uint16]1)         # Color planes
            $ico.Write([uint16]32)        # RGBA
            $ico.Write([uint32]$frames[$size].Length)
            $ico.Write([uint32]$offset)
            $offset += $frames[$size].Length
        }
        foreach ($size in $sizes) { $ico.Write([byte[]]$frames[$size]) }
    } finally { $ico.Dispose() }
} finally {
    foreach ($item in ($cornerPaths + $eyePaths + @($cornerBrush, $eyeBrush))) {
        $item.Dispose()
    }
}
