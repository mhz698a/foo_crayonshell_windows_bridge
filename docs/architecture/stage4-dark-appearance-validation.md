# Stage 4 — Dark appearance with visible Accent

## Applied native contract

The CrayonShell `dark-accent` intent is sent through the typed Windows Appearance IPC/HTTP path with a manually selected RGB value. It is not implemented by composing the legacy Accent and Taskbar Tint endpoints.

The native engine applies and reads back the owned state as one operation:

- `Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize\\AppsUseLightTheme` = 0
- `Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize\\SystemUsesLightTheme` = 0
- `Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize\\ColorPrevalence` = 1, enabling the Start/taskbar Accent preference
- Accent DWORD values and the eight-entry Explorer Accent palette use the requested RGB value

The returned payload reports the requested mode/color, readback verification, notification delivery, active recovery snapshot, and observed app/system/taskbar-prevalence values. The status query independently reports which values are known and their current values.

## Session and ownership

Switching from light mode back to dark mode updates the active journal's expected values. It does not capture a replacement baseline. Restore still returns values owned by the Bridge to the first baseline and preserves values changed externally.

The engine deliberately does not write `DWM\\ColorPrevalence` or `DWM\\EnableWindowColorization`; the separate Windows title-bar/window-border preference remains outside this session.

## Automated coverage

Native tests exercise the explicit `DarkAccentVisible` typed operation, exact observed app/system mode, visible taskbar Accent preference, retained selected RGB, readback/notification/session flags, and transition from light back to dark before restoring the original baseline.

CrayonShell service tests exercise the capabilities and status routes, authenticated apply request, exact `dark-accent` payload, restore route, and rejection of invalid modes/colors before network transmission.

## Visual verification boundary

Automated tests prove registry readback and notification submission. They do not inspect taskbar pixels or prove that Explorer completed a visual repaint. The API therefore continues to report `visualConfirmation: not-verified`. A real Windows desktop observation is still required before claiming visual confirmation.
