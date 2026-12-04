# Generates DesktopWarp.ico: a curved (concave) projection screen with a warp grid.
# Run with Windows PowerShell: powershell -ExecutionPolicy Bypass -File res\MakeIcon.ps1

Add-Type -AssemblyName System.Drawing

$sizes = 16, 20, 24, 32, 40, 48, 64, 96, 128, 256

# Geometry in a 256x256 box. The screen is concave: the sides are closer to the viewer and therefore taller.
$left = 14.0; $right = 242.0
$topSide = 34.0; $topMid = 104.0        # top edge: y at the sides, y of the Bezier control point in the middle
$bottomSide = 222.0; $bottomMid = 152.0

function New-Color([string]$hex, [int]$alpha = 255)
{
	$c = [System.Drawing.ColorTranslator]::FromHtml($hex)
	[System.Drawing.Color]::FromArgb($alpha, $c)
}

# Quadratic Bezier with the control point in the horizontal center: x is linear in t.
function Get-EdgeY([double]$side, [double]$mid, [double]$x)
{
	$t = ($x - $left) / ($right - $left)
	(1 - $t) * (1 - $t) * $side + 2 * $t * (1 - $t) * $mid + $t * $t * $side
}

function New-ScreenPath
{
	$p = New-Object System.Drawing.Drawing2D.GraphicsPath
	$cx = ($left + $right) / 2
	$p.AddBezier($left, $topSide, $left + ($cx - $left) * 2 / 3, $topSide + ($topMid - $topSide) * 2 / 3,
				 $right - ($right - $cx) * 2 / 3, $topSide + ($topMid - $topSide) * 2 / 3, $right, $topSide)
	$p.AddLine($right, $topSide, $right, $bottomSide)
	$p.AddBezier($right, $bottomSide, $right - ($right - $cx) * 2 / 3, $bottomSide + ($bottomMid - $bottomSide) * 2 / 3,
				 $left + ($cx - $left) * 2 / 3, $bottomSide + ($bottomMid - $bottomSide) * 2 / 3, $left, $bottomSide)
	$p.CloseFigure()
	$p
}

function New-IconImage([int]$size)
{
	$bmp = New-Object System.Drawing.Bitmap $size, $size, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
	$g = [System.Drawing.Graphics]::FromImage($bmp)
	$g.SmoothingMode = 'AntiAlias'
	$g.PixelOffsetMode = 'HighQuality'
	$g.Clear([System.Drawing.Color]::Transparent)
	$scale = $size / 256.0
	$g.ScaleTransform($scale, $scale)
	$px = 1.0 / $scale   # one output pixel in box units

	$screen = New-ScreenPath

	# surface: bright in the center, darker towards the sides (curvature shading)
	$brush = New-Object System.Drawing.Drawing2D.LinearGradientBrush (New-Object System.Drawing.PointF $left, 0),
		(New-Object System.Drawing.PointF $right, 0), (New-Color '#4F86D6'), (New-Color '#4F86D6')
	$blend = New-Object System.Drawing.Drawing2D.ColorBlend 3
	$blend.Colors = @((New-Color '#4F86D6'), (New-Color '#F2F8FF'), (New-Color '#4F86D6'))
	$blend.Positions = @(0.0, 0.5, 1.0)
	$brush.InterpolationColors = $blend
	$g.FillPath($brush, $screen)

	# warp grid, only where it is still readable
	if ($size -ge 32)
	{
		$g.SetClip($screen)
		$gridPen = New-Object System.Drawing.Pen (New-Color '#1E4F9A' 150), ([Math]::Max(3.0, 0.9 * $px))
		foreach ($f in 0.25, 0.5, 0.75)
		{
			$ys = $topSide + ($bottomSide - $topSide) * $f
			$ym = $topMid + ($bottomMid - $topMid) * $f
			$points = for ($i = 0; $i -le 32; $i++)
			{
				$x = $left + ($right - $left) * $i / 32
				New-Object System.Drawing.PointF $x, (Get-EdgeY $ys $ym $x)
			}
			$g.DrawLines($gridPen, [System.Drawing.PointF[]]$points)
		}
		foreach ($k in 1..5)
		{
			$x = $left + ($right - $left) * $k / 6
			$g.DrawLine($gridPen, $x, (Get-EdgeY $topSide $topMid $x), $x, (Get-EdgeY $bottomSide $bottomMid $x))
		}
		$g.ResetClip()
		$gridPen.Dispose()
	}

	# frame
	$framePen = New-Object System.Drawing.Pen (New-Color '#1B2433'), ([Math]::Max(9.0, 1.25 * $px))
	$framePen.LineJoin = 'Round'
	$g.DrawPath($framePen, $screen)

	$framePen.Dispose(); $brush.Dispose(); $screen.Dispose(); $g.Dispose()
	$bmp
}

# ICO with PNG compressed entries (supported since Windows Vista)
$images = foreach ($s in $sizes)
{
	$bmp = New-IconImage $s
	$ms = New-Object System.IO.MemoryStream
	$bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
	$bmp.Dispose()
	, $ms.ToArray()
}

$out = New-Object System.IO.MemoryStream
$w = New-Object System.IO.BinaryWriter $out
$w.Write([UInt16]0); $w.Write([UInt16]1); $w.Write([UInt16]$sizes.Count)
$offset = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++)
{
	$dim = if ($sizes[$i] -ge 256) { 0 } else { $sizes[$i] }
	$w.Write([byte]$dim); $w.Write([byte]$dim); $w.Write([byte]0); $w.Write([byte]0)
	$w.Write([UInt16]1); $w.Write([UInt16]32)
	$w.Write([UInt32]$images[$i].Length); $w.Write([UInt32]$offset)
	$offset += $images[$i].Length
}
foreach ($img in $images) { $w.Write($img) }
$w.Flush()

$target = Join-Path $PSScriptRoot 'DesktopWarp.ico'
[System.IO.File]::WriteAllBytes($target, $out.ToArray())
Write-Output "Written: $target ($($out.Length) bytes, sizes $($sizes -join ', '))"
