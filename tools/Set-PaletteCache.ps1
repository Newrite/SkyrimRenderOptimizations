[CmdletBinding()]
param(
    [Parameter(Mandatory, Position = 0)]
    [ValidateSet('off', 'draw', 'reuse', 'verify', 'simd', 'pool', 'mesh', 'audit', 'lookup', 'material', 'lighting', 'utility', 'hints', 'hot', 'constants', 'crowd', 'update', 'jobs')]
    [string] $Mode,

    [int] $GamePid
)

$ErrorActionPreference = 'Stop'
if (-not $PSBoundParameters.ContainsKey('GamePid')) {
    $games = @(Get-Process -Name SkyrimSE -ErrorAction SilentlyContinue)
    if ($games.Count -ne 1) {
        throw 'Expected one running SkyrimSE. Use -GamePid to select a process.'
    }
    $GamePid = $games[0].Id
}

$name = 'Local\SkyEngine-Palette-{0}-{1}' -f $GamePid, $Mode.ToLowerInvariant()
try {
    $signal = [System.Threading.EventWaitHandle]::OpenExisting($name)
} catch [System.Threading.WaitHandleCannotBeOpenedException] {
    throw "Palette control unavailable for PID $GamePid. Check DataLoaded, SRO_DIAGNOSTICS and SkyrimRenderOptimizations.log."
}
try {
    if (-not $signal.Set()) {
        throw "Failed to signal $name"
    }
    Write-Output "Requested palette mode $Mode for PID $GamePid on the next draw."
} finally {
    $signal.Dispose()
}
