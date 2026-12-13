# Generates the shared, high-DPI Project 5.1 application icon using PowerShell + System.Drawing.
# CMake invokes this before the Win32 resource compiler compiles app.rc.
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing

function New-Vac3RoundedPath(
    [single]$X,[single]$Y,[single]$Width,[single]$Height,[single]$Radius
) {
    $path = [System.Drawing.Drawing2D.GraphicsPath]::new()
    $d = 2.0 * $Radius
    [void]$path.AddArc($X,$Y,$d,$d,180.0,90.0)
    [void]$path.AddArc(($X+$Width-$d),$Y,$d,$d,270.0,90.0)
    [void]$path.AddArc(($X+$Width-$d),($Y+$Height-$d),$d,$d,0.0,90.0)
    [void]$path.AddArc($X,($Y+$Height-$d),$d,$d,90.0,90.0)
    $path.CloseFigure()
    return ,$path
}

function New-Vac3Png([int]$Size) {
    $bitmap = [System.Drawing.Bitmap]::new(
        $Size,$Size,[System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
    $stream = [System.IO.MemoryStream]::new()
    $resources = [System.Collections.ArrayList]::new()
    try {
        $graphics.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
        $graphics.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
        $graphics.CompositingQuality = [System.Drawing.Drawing2D.CompositingQuality]::HighQuality
        $graphics.Clear([System.Drawing.Color]::Transparent)

        $u = $Size / 256.0
        $x = 18.0*$u; $y = 16.0*$u; $w = 220.0*$u; $h = 220.0*$u
        $shadowPath = New-Vac3RoundedPath ($x+1.5*$u) ($y+3*$u) $w $h (56*$u)
        $null = $resources.Add($shadowPath)
        $shadowBrush = [System.Drawing.SolidBrush]::new(
            [System.Drawing.Color]::FromArgb(22,69,89,145))
        $null = $resources.Add($shadowBrush)
        $graphics.FillPath($shadowBrush,$shadowPath)

        $box = [System.Drawing.RectangleF]::new($x,$y,$w,$h)
        $boxPath = New-Vac3RoundedPath $x $y $w $h (56*$u)
        $null = $resources.Add($boxPath)
        $background = [System.Drawing.Drawing2D.LinearGradientBrush]::new(
            $box,
            [System.Drawing.Color]::FromArgb(252,253,255),
            [System.Drawing.Color]::FromArgb(224,233,255),
            90.0
        )
        $null = $resources.Add($background)
        $edge = [System.Drawing.Pen]::new(
            [System.Drawing.Color]::FromArgb(245,255,255,255),1.5*$u)
        $null = $resources.Add($edge)
        $graphics.FillPath($background,$boxPath)
        $graphics.DrawPath($edge,$boxPath)

        $heights = @(40.0,64.0,92.0,64.0,40.0)
        $offsets = @(-53.0,-26.5,0.0,26.5,53.0)
        $center = $Size*0.5
        $barWidth = 19.5*$u
        for($i=0;$i -lt 5;$i++) {
            $barHeight = $heights[$i]*$u
            $barX = $center+$offsets[$i]*$u-$barWidth*0.5
            $barY = $center-$barHeight*0.5
            $barRect = [System.Drawing.RectangleF]::new($barX,$barY,$barWidth,$barHeight)
            $barPath = New-Vac3RoundedPath $barX $barY $barWidth $barHeight ($barWidth*0.5)
            $null = $resources.Add($barPath)
            $barBrush = [System.Drawing.Drawing2D.LinearGradientBrush]::new(
                $barRect,
                [System.Drawing.Color]::FromArgb(39,166,255),
                [System.Drawing.Color]::FromArgb(70,55,232),
                90.0
            )
            $null = $resources.Add($barBrush)
            $graphics.FillPath($barBrush,$barPath)
        }

        $bitmap.Save($stream,[System.Drawing.Imaging.ImageFormat]::Png)
        return ,$stream.ToArray()
    }
    finally {
        foreach($resource in $resources) {
            if($null -ne $resource) { $resource.Dispose() }
        }
        $stream.Dispose()
        $graphics.Dispose()
        $bitmap.Dispose()
    }
}

function Write-Vac3Icon([string]$Path) {
    $sizes = @(16,24,32,48,64,256)
    $images = [System.Collections.ArrayList]::new()
    foreach($size in $sizes) {
        $png = New-Vac3Png $size
        $null = $images.Add([byte[]]$png)
    }

    $output = [System.IO.MemoryStream]::new()
    $writer = [System.IO.BinaryWriter]::new($output)
    try {
        $writer.Write([UInt16]0) # ICONDIR reserved
        $writer.Write([UInt16]1) # ICO type
        $writer.Write([UInt16]$sizes.Count)
        $offset = 6 + 16*$sizes.Count

        for($i=0;$i -lt $sizes.Count;$i++) {
            $size = [int]$sizes[$i]
            $entryDimension = if($size -eq 256) { [byte]0 } else { [byte]$size }
            $writer.Write($entryDimension) # width
            $writer.Write($entryDimension) # height
            $writer.Write([byte]0)          # palette
            $writer.Write([byte]0)          # reserved
            $writer.Write([UInt16]1)        # color planes
            $writer.Write([UInt16]32)       # bits per pixel
            $writer.Write([UInt32]$images[$i].Length)
            $writer.Write([UInt32]$offset)
            $offset += $images[$i].Length
        }

        foreach($image in $images) {
            $writer.Write([byte[]]$image)
        }
        $writer.Flush()
        [System.IO.File]::WriteAllBytes($Path,$output.ToArray())
    }
    finally {
        $writer.Dispose()
        $output.Dispose()
    }
}

$root = Split-Path -Parent $PSScriptRoot
Write-Vac3Icon (Join-Path $root "engine\src\app.ico")
Write-Vac3Icon (Join-Path $root "installer\app.ico")
Write-Vac3Icon (Join-Path $root "engine\src\project51.ico")
Write-Vac3Icon (Join-Path $root "installer\project51.ico")
Write-Host "Generated shared 16/24/32/48/64/256 px Project 5.1 icons."
