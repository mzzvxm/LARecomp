<#
.SYNOPSIS
Capture the showcase with a configured LARecomp installation on a 4K display.
.DESCRIPTION
Provide matching shader and city packs. Enter free roam when the game opens.
Use -Plan to list the shots and launch arguments without starting the game.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$ExeDir,
    [Parameter(Mandatory)][string]$PackDir,
    [string]$OutDir = 'showcase-output',
    [ValidatePattern('^[A-Za-z0-9][A-Za-z0-9_-]{0,59}$')][string]$RunTag = 'trailer-showcase',
    [string]$Ffmpeg = 'ffmpeg',
    [switch]$Plan
)

$ErrorActionPreference = 'Stop'
$exeFolder = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($ExeDir)
$packFolder = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($PackDir)
$outputFolder = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutDir)
$arguments = @('--exe-dir', $exeFolder, '--pack-dir', $packFolder,
    '--out', (Join-Path $outputFolder $RunTag), '--ffmpeg', $Ffmpeg)
if ($Plan) { $arguments += '--plan' }
& python -I -B "$PSScriptRoot/render_showcase.py" @arguments
exit $LASTEXITCODE
