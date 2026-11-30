$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing

$iconDir = Join-Path $PSScriptRoot '..\assets\icons'
$sizes = 16,20,24,32,48,64,128,256
$traySizes = 16,20,24,32
$culture = [Globalization.CultureInfo]::InvariantCulture

# The source paths use only absolute M, C, L, H, V and Z commands.
# Parse that subset into GDI+ without a browser, keeping cubic curves and the eye's even-odd cutout.
function New-SvgPath([System.Xml.XmlElement]$node) {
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
            default { throw "Unsupported SVG path command: $_" }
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
        # Both layers come from preview.svg in its 24-unit coordinate space.
        $graphics.ScaleTransform($renderSize / 24, $renderSize / 24)
        $graphics.FillPath($badgeBrush, $badgePath)
        $graphics.TranslateTransform($glyphInset, $glyphInset)
        $graphics.ScaleTransform($glyphScale, $glyphScale)
        foreach ($path in $glyphPaths) { $graphics.FillPath($glyphBrush, $path) }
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

function ConvertTo-TrayDib([Drawing.Bitmap]$frame) {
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
                $pixel = $frame.GetPixel($x, $size - 1 - $row)
                if ($pixel.A -eq 0) {
                    $dib.Write([uint32]0)
                    $i = $row * $maskStride + ($x -shr 3)
                    $mask[$i] = $mask[$i] -bor (0x80 -shr ($x -band 7))
                } else {
                    $dib.Write($pixel.B)
                    $dib.Write($pixel.G)
                    $dib.Write($pixel.R)
                    $dib.Write($pixel.A)
                }
            }
        }
        $dib.Write($mask)
        return ,$stream.ToArray()
    } finally { $dib.Dispose() }
}

function ConvertTo-IconPng([Drawing.Bitmap]$frame) {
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

[xml]$source = [IO.File]::ReadAllText((Join-Path $iconDir 'preview.svg'))
$badgePath = New-SvgPath $source.svg.path
$glyphPaths = @($source.svg.g.path | ForEach-Object { New-SvgPath $_ })
$transform = [regex]::Match($source.svg.g.transform, '^translate\(([\d.]+) \1\) scale\(([\d.]+)\)$')
if (!$transform.Success) { throw 'Expected a centered translate/scale transform for the icon glyph.' }
$glyphInset = [single]::Parse($transform.Groups[1].Value, $culture)
$glyphScale = [single]::Parse($transform.Groups[2].Value, $culture)
$badgeBrush = [Drawing.SolidBrush]::new([Drawing.ColorTranslator]::FromHtml($source.svg.path.fill))
$glyphBrush = [Drawing.SolidBrush]::new([Drawing.ColorTranslator]::FromHtml($source.svg.g.fill))

try {
    $frames = @{}
    foreach ($size in $sizes) {
        $frame = New-IconFrame $size
        try {
            # Use BMP for the frames the tray loads through Win32, PNG for larger sizes.
            if ($size -in $traySizes) {
                $frames[$size] = ConvertTo-TrayDib $frame
            } else {
                $frames[$size] = ConvertTo-IconPng $frame
            }
        } finally { $frame.Dispose() }
    }
    [IO.File]::WriteAllBytes((Join-Path $iconDir 'preview-256.png'), $frames[256])
    Write-Ico (Join-Path $iconDir 'preview.ico') $sizes $frames
} finally {
    foreach ($item in ($glyphPaths + @($badgePath, $badgeBrush, $glyphBrush))) {
        $item.Dispose()
    }
}
