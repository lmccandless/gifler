param([ValidateSet('Debug', 'Release')][string] $Configuration = 'Debug')
$ErrorActionPreference = 'Stop'
Set-Location (Split-Path -Parent $PSScriptRoot)
. "$PSScriptRoot\common.ps1"
$preset = Get-GiflerVisualStudioPreset -Configuration $Configuration
Invoke-GiflerNativeCommand "build/$($preset.BinaryDir)/$Configuration/gifler_tests.exe" --audio-playback-probe
