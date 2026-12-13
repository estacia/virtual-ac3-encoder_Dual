# Third-party notices & attributions

Project 5.1 is licensed under the MIT License; see LICENSE. Third-party components retain their
own licenses and notices. Dependency versions are pinned by the fetch scripts and refreshed during
CI and release builds.

## FFmpeg 9.1 (external runtime dependency)
The engine dynamically links FFmpeg 9.1 shared libraries (libavcodec, libavformat, libavfilter,
libavutil, and libswresample) from the LGPL shared Windows build. The build is fetched from
BtbN's FFmpeg-Builds stable n9.1 release branch. FFmpeg is licensed under LGPL-2.1-or-later.
FFmpeg DLLs are bundled with the Windows distributions; development headers and import libraries
are fetched at build time and are not committed. See https://ffmpeg.org and
https://www.ffmpeg.org/legal.html.

## Dear ImGui 1.93.1 (vendored build dependency)
The DirectX 11 Control Center uses Dear ImGui by Omar Cornut, including the Win32 and DX11
backends. Dear ImGui is licensed under the MIT License. Sources are fetched from the official
ocornut/imgui v1.93.1 release. See https://github.com/ocornut/imgui.

## doctest 2.5.3 (vendored test dependency)
The unit-test suite uses the doctest single-header framework by Viktor Kirilov, version 2.5.3,
licensed under the MIT License. The header is fetched from the official doctest/doctest release.
See https://github.com/doctest/doctest.

## Kernel driver
The WaveRT virtual 5.1 driver is derived from Microsoft's Windows-driver-samples SimpleAudioSample,
licensed under the MIT License, Copyright (c) Microsoft Corporation. The original per-file copyright
headers are retained. Modifications include a single 5.1 render-only endpoint and Windows 10
target-OS support. See https://github.com/microsoft/Windows-driver-samples.

## Engine design
The real-time encode/forward design (output clock as master, lock-free ring buffer, periodic
drift-trim) is modeled on SoundPusher by Daniel Vollmer, licensed under the MIT License.
No SoundPusher source is copied; the architecture is reimplemented for Windows/WASAPI using
the modern FFmpeg API. See https://codeberg.org/q-p/SoundPusher.

## Optional virtual cable (not distributed)
VB-CABLE by VB-Audio Software can be used as the virtual audio source instead of the bundled
test-signed driver. It is proprietary freeware and is not distributed here.
See https://vb-audio.com/Cable/.
