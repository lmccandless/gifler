param([ValidateSet('Debug', 'Release')][string] $Configuration = 'Debug')
$ErrorActionPreference = 'Stop'
Set-Location (Split-Path -Parent $PSScriptRoot)
. "$PSScriptRoot\common.ps1"
$preset = Get-GiflerVisualStudioPreset -Configuration $Configuration
$settingsRoot = Join-Path (Get-Location) ('artifacts/ui-smoke-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $settingsRoot | Out-Null
Invoke-GiflerNativeCommand "build/$($preset.BinaryDir)/$Configuration/gifler_app_smoke.exe" $settingsRoot
Write-Host "UI renders and isolated settings: $settingsRoot"
