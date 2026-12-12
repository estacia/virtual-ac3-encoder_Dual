---
trigger: model_decision
description: Windows per-monitor DPI layout, native-resolution fonts, correct Dear ImGui item geometry, responsive cards, and 60 Hz audio meters.
---

# UI Design & DPI Rules — v1.0.18

## Layout correctness

- Any custom-drawn control that visually occupies space must submit a matching ImGui item (for example, `ImGui::Dummy`) so subsequent `SameLine()`, keyboard navigation, focus and hit-testing follow the visual geometry.
- Card icon headings use a fixed icon tile followed by an actual layout item; never draw an icon at the current cursor and then place a label on the unchanged cursor.
- The Home hero card uses a horizontal identity/status composition with a compact footer. Fixed-height dashboard cards do not own nested scrollbars; the page workspace scrolls only when its content exceeds the viewport.
- Home layout labels sit above wide combo boxes. Primary blue actions use high-contrast white text.
- Keep the cool-white canvas, elevated white cards, restrained blue/indigo accent, rounded corners and soft low-opacity shadows.

## DPI and font rendering

- Use Win32 Per-Monitor V2 awareness before window creation.
- After creating the window, query `GetDpiForWindow(hwnd)`; do not infer the actual monitor DPI from `GetDpiForSystem()` alone.
- Use `AdjustWindowRectExForDpi` to size the requested logical client area and center the window inside the monitor work area. Constrain startup size and minimum tracking size to the available work area.
- Build the font atlas at native pixel size for the current monitor DPI. On `WM_DPICHANGED`, scale ImGui style metrics, rebuild the font atlas and recreate DX11 device objects.
- Apply the same logical-to-physical scale to vector icons, shadows, spacing, card dimensions, sidebar controls and VU geometry.
- Layout dimensions are expressed in 96-DPI logical units and converted using the current `g_uiDpiScale`. ImGui's already-scaled item dimensions must not be multiplied a second time.

## Audio monitoring and resource rules

- Update six-channel meter telemetry, ballistics and dB values at 60 Hz; preserve approximately 0.75-second peak hold (45 samples).
- VSync presentation remains independent from the 60 Hz telemetry cadence.
- Keep the UI telemetry read on the GUI thread. Do not add allocations, locks, filesystem access or GUI work to the WASAPI real-time capture/encode/render path.
- When the window is hidden to the system tray, do not render UI frames.

## Audio interaction constraints

- Preserve all existing device selection, output format/bitrate, upmix, speaker layout, latency, safety buffer, mute and channel-gain controls.
- Continue applying changes through `TriggerApplySettings()`, `SaveConfiguration()`, and `WriteControlFile()`.
- Preserve system-tray restore, pause/resume, and graceful engine shutdown.
