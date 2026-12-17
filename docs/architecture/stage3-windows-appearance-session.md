# Stage 3 — Native Windows appearance session

## Single native session

The Windows Appearance operations use the existing durable Accent recovery journal as one session snapshot. The first successful apply captures the original registry values. Subsequent mode or color changes update the journal's expected values without replacing those originals. Restore returns only values that still match the Bridge-owned expected values; externally changed values are preserved and reported as ownership conflicts.

The managed set contains:

- DWM AccentColor, ColorizationColor and ColorizationAfterglow.
- Explorer AccentColorMenu, StartColorMenu and AccentPalette.
- Control Panel Desktop AutoColorization.
- Themes\Personalize ColorPrevalence (the Start/taskbar Accent preference).
- Themes\Personalize AppsUseLightTheme and SystemUsesLightTheme.

The Bridge deliberately excludes DWM\ColorPrevalence and DWM\EnableWindowColorization because they control the separate title-bar/window-border appearance.

## Mode transitions

- DarkAccentVisible writes both theme-mode values as 0 and enables Personalize\ColorPrevalence.
- LightTaskbarNeutral writes both theme-mode values as 1 and disables Personalize\ColorPrevalence while retaining the selected Accent values and AccentPalette.

Both modes share the same recovery journal. Switching between them must not restore or recapture the original baseline.

## Compatibility and recovery

The journal accepts the previous 6-, 7- and 8-entry Accent snapshots as well as the new 10-entry appearance snapshot. Old snapshots restore only the values they owned and never claim newly managed theme-mode values. Startup recovery and explicit restore use the same ownership checks.

## API boundary

The helper handles typed IPC messages for capabilities, status, apply and restore. The HTTP service exposes:

- GET /api/v1/windows-appearance/capabilities
- GET /api/v1/windows-appearance/status
- POST /api/v1/windows-appearance/apply
- POST /api/v1/windows-appearance/restore

Apply accepts only one supported mode plus one solid #RRGGBB Accent value. No arbitrary registry paths or caller-supplied operations are accepted.

Responses distinguish registry readback, notification delivery, recovery-session state, taskbar Accent suppression and external changes. They explicitly return visualConfirmation as not-verified/not-available: the Bridge has no direct signal proving that Explorer has completed a visual repaint. A successful registry readback or posted shell notification is not presented as proof of the final pixels on screen.

## Stage boundary

This stage builds the shared native session and typed API. Final visual behavior on supported Windows 11 builds and lifecycle/packaging validation remain integration work in later stages.
