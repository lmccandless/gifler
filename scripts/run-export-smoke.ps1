param([string] $Ffmpeg = 'ffmpeg.exe', [string] $Ffprobe = 'ffprobe.exe',
      [ValidateSet('Debug', 'Release')][string] $Configuration = 'Debug')
$ErrorActionPreference = 'Stop'
Set-Location (Split-Path -Parent $PSScriptRoot)
. "$PSScriptRoot\common.ps1"
$preset = Get-GiflerVisualStudioPreset -Configuration $Configuration
$encoder = (Get-Command $Ffmpeg -ErrorAction Stop).Source
$probe = (Get-Command $Ffprobe -ErrorAction Stop).Source
$output = Join-Path (Get-Location) 'artifacts/export-smoke'
Invoke-GiflerNativeCommand "build/$($preset.BinaryDir)/$Configuration/gifler_export_smoke.exe" $encoder $output $probe
foreach ($name in @('import-social.mp4', 'import-regular.mp4', 'import-short.mp4', 'import.webm', 'import.gif')) {
    $path = Join-Path $output $name
    $info = (& $probe -v error -show_streams -show_format -of json $path) | ConvertFrom-Json
    if ($LASTEXITCODE) { throw "Could not probe $name" }
    $video = $info.streams | Where-Object codec_type -eq 'video'
    $audio = $info.streams | Where-Object codec_type -eq 'audio'
    $duration = if ($name -eq 'import-short.mp4') { 0.5 } else { 1.25 }
    if (!$video -or [math]::Abs([double]$info.format.duration - $duration) -gt 0.10) {
        throw "Imported video duration mismatch: $name"
    }
    if ($name -like '*.mp4' -and ($video.codec_name -ne 'h264' -or $audio.codec_name -ne 'aac')) {
        throw "Imported MP4 is missing H.264 video or AAC audio: $name"
    }
    if ($name -eq 'import-social.mp4' -and ($video.r_frame_rate -ne '30/1' -or $video.pix_fmt -ne 'yuv420p' -or
        [long]$info.format.size -gt 10 * 1024 * 1024)) { throw 'Imported Social / X preset mismatch' }
    if ($name -eq 'import.webm' -and ($video.codec_name -ne 'vp9' -or $audio.codec_name -ne 'opus')) {
        throw 'Imported WebM is missing VP9 video or Opus audio'
    }
    Write-Host "Imported $name verified: $($info.format.duration)s, $($info.format.size) bytes"
}
$importWebP = [IO.File]::ReadAllBytes((Join-Path $output 'import.webp'))
if ([Text.Encoding]::ASCII.GetString($importWebP) -notmatch 'ANMF') { throw 'Imported WebP is not animated' }
foreach ($extension in @('mp4', 'webm', 'gif')) {
    $path = Join-Path $output "ten-seconds.$extension"
    $json = & $probe -v error -count_frames -show_streams -show_format -of json $path
    if ($LASTEXITCODE) { throw "ffprobe failed for $path" }
    $info = $json | ConvertFrom-Json
    $video = $info.streams | Where-Object codec_type -eq 'video' | Select-Object -First 1
    if ([math]::Abs([double]$info.format.duration - 10) -gt 0.15) { throw "$extension duration is not 10 seconds" }
    if ($extension -ne 'gif') {
        if ($video.r_frame_rate -ne '30/1') { throw "$extension frame rate is not 30 FPS" }
        if ([int]$video.nb_read_frames -ne 300) { throw "$extension does not contain 300 video frames" }
        $audio = $info.streams | Where-Object codec_type -eq 'audio'
        if (!$audio) { throw "$extension has no audio" }
    }
    Write-Host "$extension verified: $($info.format.duration)s, $($video.nb_read_frames) frames"
}
$retryPath = Join-Path $output 'size-target-retries.gif'
$retryInfo = (& $probe -v error -count_frames -show_streams -show_format -of json $retryPath) | ConvertFrom-Json
if ($LASTEXITCODE -or [math]::Abs([double]$retryInfo.format.duration - 3) -gt 0.15 -or
    [double]$retryInfo.format.size -gt 0.19 * 1024 * 1024) { throw 'GIF size-target retries lost duration or exceeded the budget' }
Write-Host "Size-target GIF verified: $($retryInfo.format.duration)s, $($retryInfo.format.size) bytes"
foreach ($extension in @('mp4', 'gif')) {
    $name = if ($extension -eq 'mp4') { 'disk-backed-20mb.mp4' } else { 'disk-backed.gif' }
    $path = Join-Path $output $name
    $json = & $probe -v error -count_frames -show_streams -show_format -of json $path
    if ($LASTEXITCODE) { throw "ffprobe failed for $path" }
    $info = $json | ConvertFrom-Json
    $video = $info.streams | Where-Object codec_type -eq 'video' | Select-Object -First 1
    if ([math]::Abs([double]$info.format.duration - 10) -gt 0.15 -or [int]$video.nb_read_frames -ne 300) {
        throw "Disk-backed $extension lost duration or frames"
    }
    if ($extension -eq 'mp4' -and (([double]$info.format.size -gt 20 * 1024 * 1024) -or
        !($info.streams | Where-Object codec_type -eq 'audio'))) { throw 'Disk-backed MP4 lost audio or exceeded 20 MB' }
    Write-Host "Disk-backed $extension verified: $($info.format.duration)s, $($video.nb_read_frames) frames"
}
# Inspect animated WebP's RIFF frame durations without depending on decoder support.
$bytes = [IO.File]::ReadAllBytes((Join-Path $output 'ten-seconds.webp'))
$offset = 12; $durationMs = 0; $frames = 0
while ($offset + 8 -le $bytes.Length) {
    $tag = [Text.Encoding]::ASCII.GetString($bytes, $offset, 4)
    $size = [BitConverter]::ToUInt32($bytes, $offset + 4)
    if ($tag -eq 'ANMF') {
        $durationMs += [int]$bytes[$offset + 20] + ([int]$bytes[$offset + 21] -shl 8) + ([int]$bytes[$offset + 22] -shl 16)
        $frames++
    }
    $offset += 8 + $size + ($size % 2)
}
if ([math]::Abs($durationMs - 10000) -gt 100 -or $frames -lt 290) { throw "WebP timing mismatch: $durationMs ms / $frames frames" }
Write-Host "WebP verified: $durationMs ms, $frames frames"
$duration = & $probe -v error -show_entries format=duration -of default=noprint_wrappers=1:nokey=1 (Join-Path $output 'ninety-seconds.gif')
if ($LASTEXITCODE -or [math]::Abs([double]$duration - 90) -gt 0.1) { throw 'Long coalesced GIF lost its 90-second duration' }
Write-Host "Long coalesced GIF verified: $duration seconds"
foreach ($name in @('social-48000', 'social-44100', 'social-wide-short')) {
    $path = Join-Path $output "$name.mp4"
    $json = & $probe -v error -count_frames -show_streams -show_format -of json $path
    if ($LASTEXITCODE) { throw "ffprobe failed for $path" }
    $info = $json | ConvertFrom-Json
    $video = $info.streams | Where-Object codec_type -eq 'video' | Select-Object -First 1
    $audio = $info.streams | Where-Object codec_type -eq 'audio' | Select-Object -First 1
    $rate = if ($name -eq 'social-44100') { 44100 } else { 48000 }
    $expectedDuration = if ($name -eq 'social-wide-short') { 0.5 } else { 1.0 }
    if ($video.codec_name -ne 'h264' -or $video.profile -ne 'High' -or $video.pix_fmt -ne 'yuv420p' -or
        $video.sample_aspect_ratio -ne '1:1' -or $video.field_order -ne 'progressive' -or $video.r_frame_rate -ne '30/1') {
        throw "Social video format mismatch: $name"
    }
    if ($audio.codec_name -ne 'aac' -or $audio.profile -ne 'LC' -or $audio.channels -ne 2 -or [int]$audio.sample_rate -ne $rate) {
        throw "Social audio format mismatch: $name"
    }
    if ([math]::Abs([double]$info.format.duration - $expectedDuration) -gt 0.03 -or
        [int]$video.nb_read_frames -ne [int]($expectedDuration * 30)) { throw "Social duration/frame mismatch: $name" }
    if ($name -eq 'social-wide-short' -and ($video.width -ne 1000 -or $video.height -ne 420)) { throw 'Wide clip was not padded correctly' }
    Write-Host "$name verified: H.264 High, 30 FPS, square pixels, AAC-LC stereo $rate Hz, $($info.format.duration)s"
}
foreach ($fps in @(60, 77, 120, 240)) {
    $path = Join-Path $output "fps-$fps.mp4"
    $json = & $probe -v error -count_frames -show_streams -show_format -of json $path
    if ($LASTEXITCODE) { throw "ffprobe failed for $path" }
    $info = $json | ConvertFrom-Json
    $video = $info.streams | Where-Object codec_type -eq 'video' | Select-Object -First 1
    if ($video.r_frame_rate -ne "$fps/1" -or [int]$video.nb_read_frames -ne $fps -or
        [math]::Abs([double]$info.format.duration - 1) -gt 0.02) {
        throw "$fps FPS export has incorrect frame count, rate, or duration"
    }
    Write-Host "High/custom FPS verified: $fps FPS, $fps frames, 1 second"
}
