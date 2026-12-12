---
trigger: model_decision
description: Responsive light neumorphic dashboard, per-monitor DPI scaling, 60 Hz VU telemetry, shared waveform app icon and low-overhead rendering.
---

# Design System — 4K Light Dashboard

The Control Center uses a responsive light dashboard with persistent navigation and dedicated Home, Monitoring, Settings, and About pages.

## Visual language

- Cool-white canvas `#F1F4FA`, elevated white cards, restrained blue/indigo gradients, dark slate text, subtle borders and rounded surfaces.
- The application, title bar, taskbar/tray and installer use one waveform icon, generated at build time from vector drawing and emitted as a multi-size Windows ICO resource.
- Use the in-app Dear ImGui vector icon set. Avoid external runtime icon fonts, downloaded assets, or per-frame textures.

## 4K and mixed-DPI support

- Set Win32 Per-Monitor V2 DPI awareness before creating the window.
- Express default window dimensions and minimum tracking size in 96-DPI logical units, then scale them to the active monitor.
- Scale ImGui style metrics and font rendering together. Handle `WM_DPICHANGED` when the window moves between monitors.
- Keep channel-meter geometry responsive to available width and maintain legible labels at 100%, 150%, and 200% Windows scaling.

## VU meter

- Sample shared-memory telemetry, smooth levels, calculate dB values, and update peak-hold state every 16.67 ms (60 Hz).
- Preserve a peak-hold duration of approximately 0.75 seconds (45 samples at 60 Hz).
- Keep VSync presentation; the 60 Hz sampling cadence is independent of display refresh rate.
- Preserve deterministic six-channel ordering: `FL`, `FR`, `C`, `LFE`, `SL`, and `SR`.

## Resource and audio-path constraints

- Do not add allocation, locks, filesystem access, or UI work to the WASAPI capture/encode/render hot path.
- Do not alter `WasapiCapture → RingBuffer → SpdifEncoder → WasapiPassthrough/WasapiPcmOutput` for visual-only changes.
- Keep UI telemetry sampling on the GUI thread. When the window is hidden to the system tray, do not render UI frames.
- Generate icon resources during CMake configuration using `scripts/generate-app-icon.ps1`; no network access is needed.

## Interaction and persistence

- Home exposes runtime status and quick controls; Monitoring exposes VU meters and existing diagnostics; Settings retains device, bitrate, upmix, latency, speaker-layout, mute, and gain controls; About identifies the build.
- Continue using `TriggerApplySettings()`, `SaveConfiguration()`, and `WriteControlFile()` for live application and gain changes.
- Preserve system-tray restore, pause/resume, and graceful engine shutdown.
