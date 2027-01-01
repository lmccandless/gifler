param([ValidateSet('Debug', 'Release')][string] $Configuration = 'Debug',
      [switch] $Calibrate, [switch] $SaveCalibration)
$ErrorActionPreference = 'Stop'
Set-Location (Split-Path -Parent $PSScriptRoot)
. "$PSScriptRoot\common.ps1"
$preset = Get-GiflerVisualStudioPreset -Configuration $Configuration
$test = "build/$($preset.BinaryDir)/$Configuration/gifler_tests.exe"
Write-Host 'Plays brief quiet reference tones; pause other audio for accurate measurements.'
if ($SaveCalibration -and !$Calibrate) { throw 'SaveCalibration requires Calibrate.' }
if ($Calibrate) {
    if ($SaveCalibration) { Invoke-GiflerNativeCommand $test --calibrate-audio --save }
    else { Invoke-GiflerNativeCommand $test --calibrate-audio }
}
Invoke-GiflerNativeCommand $test --audio-level-probe --calibrated
Invoke-GiflerNativeCommand $test --audio-level-probe --control --calibrated
