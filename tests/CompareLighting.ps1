[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Reference,
    [Parameter(Mandatory)][string]$Candidate,
    [Parameter(Mandatory)][ValidateCount(4, 4)][int[]]$Region,
    [Parameter(Mandatory)][ValidateRange(0, 255)][double]$MaxDelta
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing

# Compare the same static patch in two frozen captures. Allow normal TAA
# variation, measured with two reference frames from the same scene.
function Get-RegionLuma([string]$Path) {
    $image = [System.Drawing.Bitmap]::new((Resolve-Path -LiteralPath $Path).ProviderPath)
    try {
        $x, $y, $width, $height = $Region
        if ($x -lt 0 -or $y -lt 0 -or $width -le 0 -or $height -le 0 -or
            $x + $width -gt $image.Width -or $y + $height -gt $image.Height) {
            throw "Region outside image $Path"
        }

        $sum = 0.0
        for ($row = $y; $row -lt $y + $height; ++$row) {
            for ($col = $x; $col -lt $x + $width; ++$col) {
                $pixel = $image.GetPixel($col, $row)
                $sum += 0.2126 * $pixel.R + 0.7152 * $pixel.G + 0.0722 * $pixel.B
            }
        }

        [pscustomobject]@{ Size = $image.Size; Luma = $sum / ($width * $height) }
    }
    finally {
        $image.Dispose()
    }
}

$before = Get-RegionLuma $Reference
$after = Get-RegionLuma $Candidate
if ($before.Size -ne $after.Size) { throw 'Capture dimensions differ' }

$delta = [Math]::Abs($before.Luma - $after.Luma)
'Mean luma {0:F2} -> {1:F2}, absolute delta {2:F2}' -f $before.Luma, $after.Luma, $delta
if ($delta -gt $MaxDelta) { throw "Lighting change exceeds $MaxDelta levels" }
