# Stage 7 — Windows Appearance diagnostics and observability

## Native operation telemetry

The Windows Agent reports every typed Windows Appearance apply/restore operation to the Windows Event Log. Each event includes:

- operation (apply or restore), requested mode and Accent RGB;
- native result code and Win32 error;
- read-back verification and notification-delivery flags;
- app/system light-mode values and observed taskbar Accent preference;
- recovery-session state, taskbar Accent suppression and external-ownership conflict.

Failures are Error events. External ownership conflicts are Warning events. Successful operations are Information events. Shutdown and unexpected-IPC-loss restoration continue to report failures and preserved external changes.

The Event Log is a native diagnostic channel. CrayonShell's capture toggle controls the local operation trace shown in Settings; it does not disable Windows Error Log records.

## HTTP error detail

A failed `POST /api/v1/windows-appearance/apply` response retains the typed native result: mode, requested Accent, Win32 error, result flags, observed app/system values, taskbar Accent visibility, read-back, notification, recovery-session and external-change fields.

A failed `POST /api/v1/windows-appearance/restore` response retains the native result flags, notification state and external-ownership state. This allows the frontend to preserve the exact failure response instead of reducing it to a generic HTTP message.

## CrayonShell operation trace

CrayonShell persists a bounded ring of at most 250 structured diagnostic entries in the current profile's local storage. The default capture setting is enabled when no prior setting exists. The user can pause/resume capture and clear the stored entries. The Settings view displays the most recent 80 entries.

The trace includes effective preset resolution, Bridge connection and Agent heartbeat transitions, restore-marker persistence, native apply/restore requests and responses, session state transitions and diagnostic refresh results. Each entry carries a timestamp, severity, event name and structured details.

The report copied from Settings includes the current controller state, pending-restore marker, native capabilities/status, Bridge/Agent process identity and the complete stored trace. Bearer credentials and the service descriptor token are not included. Clipboard access uses the WebView clipboard interface with a fallback copy path.

## Structured failure preservation

The session coordinator retains error code, HTTP status, Win32 error and the native JSON response payload when an apply/restore request fails. This prevents the details returned by the Bridge from being lost between the HTTP service, coordinator, controller and copied report.

## Visual confirmation boundary

Diagnostics expose requested values, registry readback, notification delivery and session ownership. They do not inspect Explorer's final taskbar pixels. The API continues to return `visualConfirmation: not-verified`; visual confirmation remains a manual Windows desktop check.

## CI validation

Workflow run **50165652988** completed with `success`. The Event Viewer resource, Win32/x64 foobar2000 components, Explorer TAP x64, Windows Agent x64, Win32/x64 test binaries, Win32/x64 native test suites, bridge package and checksum upload all completed successfully.
