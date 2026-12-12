---
trigger: model_decision
description: Dear ImGui + DirectX 11 light Neumorphic control-center palette, vector icons, VU meters, and low-overhead rendering rules.
---

# Design System Rules — Light Neumorphic Audio UI

`ControlCenter.cpp` implements a native Windows desktop interface using Dear ImGui, DirectX 11, and Win32. The visual language is a cool-white canvas, elevated white cards, restrained blue-indigo accents, and custom vector icons drawn by ImGui.

## 1. Light Palette

| Role | Value | Usage |
|---|---|---|
| Window canvas | `#F1F4FA` | Root window and DX11 clear color |
| Card surface | `#FFFFFF` | Header and meter cards |
| Frame surface | `#F0F3F9` | Combo boxes, sliders, inputs |
| Border | `#DBE2EE` | Subtle card and control edges |
| Text primary | `#21293B` | Main labels |
| Text muted | `#7A879E` | Hints and secondary labels |
| Accent blue | `#3E64F3` | Buttons, sliders, section icons |
| Accent indigo | `#5B4DE2` | Meter gradient and secondary accent |
| Success | `#29A870` | Active engine state |
| Warning | `#D48C21` | Waiting / recovery state |
| Error | `#CF4B59` | Clip, mute, and error state |

## 2. Iconography and Layout

- Use the custom `ControlIcon` vector set (brand waveform, pulse, devices, surround routing, speakers, and tuning). Draw icons with `ImDrawList` primitives; do not add external icon fonts, downloads, or per-frame textures.
- Use soft rounded white surfaces with restrained shadows. The background should remain cool white rather than pure white.
- Keep the main window vertically scrollable with no horizontal overflow. Minimum tracking size is `820×700`; default size is `940×940`.
- Use a light Win32 title bar that matches the ImGui canvas.
- Keep the interface Korean-readable with the installed Windows Korean font fallback.

## 3. Six-Channel VU Meter

- Preserve deterministic six-column placement for `FL`, `FR`, `C`, `LFE`, `SL`, and `SR`.
- Sample shared-memory telemetry and update logarithmic ballistics at 30 Hz. Keep DX11 presentation vsynced to the monitor refresh rate.
- Preserve fast attack, exponential release, and approximately 0.75-second peak hold. Blue/indigo is nominal, amber is warm, and red indicates near clipping.

## 4. Resource and Audio-Path Constraints

- Avoid heap allocation, locks, filesystem access, or UI work in the real-time WASAPI path.
- Do not modify `WasapiCapture → RingBuffer → SpdifEncoder → WasapiPassthrough/WasapiPcmOutput` for visual-only changes.
- Keep Dear ImGui memory bounded: use the existing font atlas and vector drawing; font oversampling is 1.
- When hidden in the system tray, do not render frames. Retain the existing 100 ms message/supervision wait and 500 ms engine-health check.

## 5. Interaction and State

- Settings changes must continue to call `TriggerApplySettings()` / `SaveConfiguration()` so the config files retain live hot-reload behavior.
- Preserve system-tray restore, pause/resume, and graceful engine shutdown.
- Keep all device probing, routing, bitrate, latency, upmix, speaker-layout, mute, and per-channel trim controls intact.
