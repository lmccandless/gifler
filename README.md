# Gifler

[![Windows build](https://github.com/lmccandless/gifler/actions/workflows/windows-build.yml/badge.svg)](https://github.com/lmccandless/gifler/actions/workflows/windows-build.yml)
[![License: AGPL-3.0](https://img.shields.io/badge/license-AGPL--3.0-blue.svg)](LICENSE)
[![Windows](https://img.shields.io/badge/platform-Windows%2010%2F11-0078D4.svg)](https://github.com/lmccandless/gifler/releases)

Gifler is a compact native Windows screen recorder built around a transparent, click-through viewfinder. Position the window over anything on your desktop, record it, preview it, and export or copy the result as GIF, MP4, animated WebP, or WebM.

![Gifler recording window](docs/reference/gifler-chrome.png)

Native UI render; the neutral center represents the transparent capture area.

## Download

Download the current Windows executable from [GitHub Releases](https://github.com/lmccandless/gifler/releases/latest), or use the direct [Gifler.exe download](https://github.com/lmccandless/gifler/releases/latest/download/Gifler.exe).

Gifler is an unsigned early-preview executable. Windows SmartScreen may ask for confirmation until releases are code-signed.

## Highlights

- Native Win32/C++20 application with no .NET, Electron, Qt, or installer.
- Transparent click-through recording region that remains visible while idle and recording.
- Movable capture window whose recording region follows the window dynamically.
- Resize from any inner edge or corner, with directional cursors and hover marks.
- Lock the capture region to 16:9, 9:16, 1:1, 4:5, 4:3, or 3:4 while resizing.
- Dark camera-inspired frame with a single 34-pixel control strip, compact icons,
  accessible button names, and DPI-aware controls. No tooltip popups, bottom bar, or minimize/maximize buttons.
- 5, 10, 15, 24, 30, 48, 60, and 120 FPS presets, plus custom 1-240 FPS.
- GIF, H.264 MP4, animated WebP, and VP9 WebM export.
- Optional system audio in exported MP4 (AAC) and WebM (Opus).
- Social / X MP4 preset with 30 FPS H.264 and AAC-LC stereo; selectable 48 or 44.1 kHz MP4 audio.
- Size targets of 5, 10, 20, 50, or 100 MB, plus No limit.
- Copy the selected media type to the Windows clipboard as a file drop.
- Responsive background export with visible progress and cancellation.
- Preview playback and a basic frame editor.
- Remembers FPS, media format, size target, cursor, and audio preferences.

## Quick Start

1. Download `Gifler.exe` from the latest release.
2. Put `ffmpeg.exe` on `PATH`, or place it at `encoders\ffmpeg.exe` beside Gifler.
3. Run Gifler, position and resize the viewfinder, then select **Record**.
4. Use **Pause** beside **Stop**, then **Resume** to continue the same clip.
   Paused time is removed from both video and system audio.
5. Select **Stop** from either state, choose an output format, and use **Save** or **Copy**.

Choose **More > Output size** to resize PNG screenshots and saved or copied clips.
Pick a preset or enter **10-200%** under **Custom**. At 50%, a 1920 x 1080 capture
becomes 960 x 540. The setting persists; choose **Original (100%)** to reset it.
The source stays intact. Video dimensions may round to even pixels. File size
targets can shrink GIF/WebP further, and Social MP4 keeps its platform limits.

With Gifler focused, press **Print Screen** or choose **More > Capture PNG screenshot** to save just
the viewfinder to **Pictures > Gifler > Screenshots**. Click **Screenshot captured**
in the header to select the PNG in Explorer. Narrow windows show **PNG** in the
same role. **More > Show latest screenshot** also works after the notice expires.

Enable **More > Record system audio** before recording to include the default
playback device in preview and MP4/WebM exports. This captures the system playback
mix. GIF and WebP exports remain silent.
Edited video exports splice the matching audio intervals along with the frames.

Choose **More > Capture aspect ratio** for a locked capture shape. Select
**MP4 Social / X** in the format dropdown for a conservative social-video export,
and **MP4 audio rate** for optional 44.1 kHz resampling. The default 48 kHz rate
is appropriate for video. See [social exports](docs/social-exports.md) for limits
and platform compatibility details.

Drop one video onto Gifler's toolbar or choose **More > Import video...**.
Import progress appears under the toolbar. When the first frame appears in the
viewfinder, use the same **Play**, **Edit**, **Save**, **Copy**, and format controls
as for a recording. Import uses temporary disk space for decoded video frames
and carries the first audio track into playback and MP4/WebM exports. Place
`ffmpeg.exe` and `ffprobe.exe` together on `PATH` or in `encoders`.

Choose a limit under **the media-format dropdown > Maximum file size**. Limits use
a 5% safety margin; they are maximum compressed output sizes, not recording-memory
limits or minimum file sizes. Simple footage can produce a much smaller file.
If the encoder cannot meet the budget, choose a larger limit
or No limit. Changing the target also invalidates the prepared Copy cache.
GIF size targeting uses at most 12 attempts, reducing resolution, FPS, and palette
size together when needed. Overall progress does not restart between attempts.
During export, **Save** becomes **Cancel**; canceling keeps the recording.
An export failure writes details to `%LOCALAPPDATA%\Gifler\last-export-error.txt`.

Recording frames are losslessly compressed into automatically cleaned-up temporary
disk storage. Preview and export read one frame at a time; editor copies share the
stored pixels rather than duplicating the clip. Raw recordings can exceed 4 GiB
without stopping. A 4 GiB resident frame-storage budget and bounded capture queue
remain safety guards, not a total-process RAM ceiling. Recording stops gracefully
if temporary disk storage is exhausted, preserving accepted frames for Save/Copy.

Play previews recorded system audio as well as video. Pause keeps the current image
visible and resumes from the same position. The playback-volume speaker button
opens a 0-100% slider; 0% mutes playback without changing recorded/exported audio.
The same control is available under **More > Playback volume** in narrow windows.

For an output device whose loopback recording is quieter than the source, choose
**More > Calibrate recording level...** with other audio paused. Two brief quiet
reference tones measure that device's level loss; the saved correction applies
equally to preview and MP4/WebM export without changing Windows volume or the raw
recorded samples. **Reset recording level** restores unity gain. Recalibrate after
changing interface mixer/monitor settings or its driver. The correction is not
applied to a different audio device, and does not normalize quiet scenes to full volume.

Use the FPS dropdown for presets or **Custom...** to enter a whole number from
1 through 240. Higher rates are capture targets, not a guarantee: display refresh,
capture area, and hardware determine the achieved rate. MP4/WebM are preferable
for high-frame-rate playback; GIF timing is quantized and varies by player.

Recording and preview are contained in the small Gifler executable. Media encoding is delegated to FFmpeg so the application can remain small. Gifler also discovers optional `gifski.exe` and `gifsicle.exe` tools in the same `encoders` directory or on `PATH`. See [encoder setup](docs/encoder-setup.md).

## Building

Requirements:

- Windows 10 or 11 x64
- Visual Studio 2022 with the Desktop development with C++ workload
- Windows 10/11 SDK
- CMake 3.24 or newer

Run the canonical scripts from PowerShell:

```powershell
./scripts/build-debug.ps1
./scripts/run-tests.ps1
./scripts/run-export-smoke.ps1
./scripts/run-playback-smoke.ps1
./scripts/run-ui-smoke.ps1
# Optional: one-second probe of the default audio playback device.
./scripts/run-audio-smoke.ps1
./scripts/build-release.ps1
./scripts/run-tests.ps1 -Configuration Release
```

Release output is written under `build/<preset>/Release/Gifler.exe`. The packaging script also places a standalone executable at `dist/Gifler.exe`.

## Project Layout

```text
src/gifler_app/           Main Win32 application and UI
src/gifler_capture_dxgi/  Desktop capture providers
src/gifler_core/          Frames, geometry, diffing, and settings
src/gifler_editor/        Frame editor
src/gifler_export/        GIF and video export pipeline
src/gifler_record/        Recording session and frame storage
src/gifler_win32/         Focused Win32 helpers
spikes/                   Native behavior and integration probes
tests/                    Dependency-free unit tests
docs/                     Architecture, decisions, and manual checks
```

## License and Authorship

Copyright (C) 2026 lmccandless.

Gifler is licensed under the [GNU Affero General Public License v3.0 only](LICENSE). This is a strong copyleft open-source license: covered modifications and redistributed versions must preserve the license and corresponding-source obligations. Copyright and authorship notices may not be removed.

Open source necessarily permits use, modification, and redistribution under the license terms. It does not transfer ownership of the original copyright or grant rights to misrepresent a modified build as the original project. See [NOTICE](NOTICE) for attribution and project-name terms.

## Security

Please report security issues according to [SECURITY.md](SECURITY.md) rather than posting sensitive details in a public issue.
