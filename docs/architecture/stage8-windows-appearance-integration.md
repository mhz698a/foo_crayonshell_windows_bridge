# Stage 8 — Windows Appearance integration and validation

## Responsibility boundary

CrayonShell remains responsible for effective-theme resolution, per-theme rules and the frontend restore marker. Windows Bridge owns the native appearance session and its durable recovery journal. The Windows Agent is responsible for applying the typed native intent, reading values back, notifying the shell and restoring on host shutdown or IPC loss.

The Stage 8 CrayonShell integration test exercises the startup ordering and confirms that the initial Windows Appearance request uses the theme published by Theme Auto-Presets. It also checks mode transitions without an intermediate restore and the final restore when the effective theme becomes Default.

## Native validation already covered

The Bridge test suite validates both typed modes, exact registry readback, retained Accent values in light mode, taskbar Accent suppression, preservation of the independent title-bar/window-border settings, durable journal recovery, notification retries and shutdown/IPC-loss restoration. The Stage 7 native CI run completed successfully for Win32/x64 components, Agent, TAP, and both native test suites.

## Manual desktop validation — confirmed by user

The user reports that the production Vite build completed successfully and that the integrated behavior produced the expected results on the Windows desktop. Manual validation of the integrated experience is therefore recorded as complete.

## Confirmation semantics

A successful native operation confirms the reported write/readback and notification flags. The Bridge itself does not inspect Explorer's final pixels, so the API continues to report `visualConfirmation: not-verified`. This machine-readable field describes the absence of automated pixel inspection; it does not contradict the user's separate manual confirmation.

**Stage status:** native implementation, automated Bridge validation and user-reported desktop validation are complete.
