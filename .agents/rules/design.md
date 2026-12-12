---
trigger: model_decision
description: Taskbar, title-bar and tray icon consistency plus stable hero-card text alignment.
---

# Windows App Icon and Dashboard Alignment — v1.0.19

## Application icon surfaces

- Use the same generated multi-size ICO resource (ID 101) for the PE resource, window class, HWND large icon, HWND small icon, notification-area icon, installer, Start menu shortcut, Startup shortcut, and existing pinned taskbar shortcut.
- Load large and small icon frames separately with `LoadImageW`; do not use one small `LoadIconW` handle for both `ICON_BIG` and `ICON_SMALL`.
- Assign `WNDCLASSEXW::hIcon` and `hIconSm`, then explicitly send `WM_SETICON` for both sizes after the actual monitor DPI is known.
- Keep the current app resource as the fallback for titlebar/taskbar/tray. If the compiled resource is unavailable, load `{app}\app.ico` before falling back to the generic Windows icon.
- On installer upgrade, update any existing user-pinned taskbar shortcut targeting `control_center.exe` to point its `IconLocation` at the new shared `app.ico`, save the shortcut, and notify Explorer that the shortcut item changed.
- Do not clear the user's whole Windows icon cache or modify unrelated pinned shortcuts.

## Home hero-card alignment

- Draw the brand waveform tile on the left.
- Place all product identity text and status inside one dedicated child region to the right of the icon. Do not position the first line with a one-off absolute cursor coordinate and then issue following `Text` calls in the parent window; ImGui's parent cursor can reset subsequent lines to the card's left edge.
- Keep the version/format footer below a separator.
- Allocate slightly more width to the identity card while leaving sufficient area for the 6-channel VU card.

## Constraints

- Preserve the existing 60 Hz six-channel VU cadence and peak hold.
- Do not modify WASAPI capture, ring-buffer, encoding, or digital output code.
