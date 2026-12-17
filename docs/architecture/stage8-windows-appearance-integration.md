# Stage 8 — Windows Appearance integration and validation

## Responsibility boundary

CrayonShell remains responsible for effective-theme resolution, per-theme rules and the frontend restore marker. Windows Bridge owns the native appearance session and its durable recovery journal. The Windows Agent is responsible for applying the typed native intent, reading values back, notifying the shell and restoring on host shutdown or IPC loss.

The Stage 8 CrayonShell integration test exercises the startup ordering and confirms that the initial Windows Appearance request uses the theme published by Theme Auto-Presets. It also checks mode transitions without an intermediate restore and the final restore when the effective theme becomes Default.

## Native validation already covered

The Bridge test suite validates both typed modes, exact registry readback, retained Accent values in light mode, taskbar Accent suppression, preservation of the independent title-bar/window-border settings, durable journal recovery, notification retries and shutdown/IPC-loss restoration. The Stage 7 native CI run completed successfully for Win32/x64 components, Agent, TAP, and both native test suites.

## Manual desktop validation

The final integrated behavior still requires a real Windows desktop check:

1. Apply `DarkAccentVisible` and verify Windows dark mode and the selected Accent on the taskbar.
2. Apply `LightTaskbarNeutral` and verify Windows light mode, a white taskbar with black text, and retention of the selected Accent on other supported surfaces.
3. Alternate modes and Accent colors rapidly; verify that the initial recovery baseline remains unchanged.
4. Enter Default and verify restoration of the values still owned by the Bridge, while externally modified values remain preserved.
5. Close foobar2000 with an active appearance session and verify the helper restores the baseline.
6. Interrupt the Bridge/Agent connection and restart it; verify journal recovery completes before new commands are accepted.
7. Compare the CrayonShell copied diagnostics with the Agent events in Windows Event Viewer.

## Confirmation semantics

A successful native operation confirms the reported write/readback and notification flags. It does not prove that Explorer has completed its visual repaint. The API must keep `visualConfirmation` as `not-verified` until a separate trusted visual observation exists.

**Stage status:** native implementation and automated Bridge validation are complete. The full CrayonShell/Bridge desktop sequence remains pending manual confirmation.
