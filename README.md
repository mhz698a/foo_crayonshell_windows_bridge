# foo_crayonshell_windows_bridge

Dedicated Windows integration bridge for CrayonShell.

This repository is intentionally independent from `foo_crayonshell_bridge`, which remains reserved for file operations.

## Responsibilities

- Windows 11 user Accent Color synchronization.
- Windows 11 taskbar tint synchronization, isolated from Accent Color.
- Windows desktop wallpaper image and solid-color synchronization, isolated from Accent Color and Taskbar Tint.
- Ownership-aware restoration of the original desktop wallpaper, monitor assignments, presentation mode, background color and recoverable slideshow configuration.
- Recovery of Windows values changed by this feature.
- Communication between CrayonShell, the foobar2000 component and the Windows helper.

## Architecture

- **foobar2000 component:** C++ component built for Win32/x86 and x64. It owns the authenticated loopback API and lifecycle coordination.
- **Windows agent:** separate x64 process. Windows settings, desktop wallpaper and Explorer operations run here, never on foobar2000's UI thread. Wallpaper uses the Windows COM `IDesktopWallpaper` API; Taskbar Tint uses a private CrayonShell Explorer TAP loaded only in Explorer for the XAML taskbar background.
- **Shared native contracts:** validated color values and versioned IPC/API contracts.
- **Tests:** native tests built and executed for Win32 and x64.
- **Packaging:** multi-architecture `.fb2k-component` containing both component DLLs and the x64 agent payload.

The helper connects to a protected local named pipe created by the component. The component verifies the client PID against the process it launched. The current protocol includes HELLO, PING/PONG, typed Accent Color, Taskbar Tint and Wallpaper capability/apply/restore/status messages, plus graceful shutdown. Wallpaper image paths use bounded UTF-16 IPC payloads. The helper performs user-scope registry operations and shell notifications. For Taskbar Tint it supervises a separate XAML TAP session in Explorer, verifies the Explorer PID/image/architecture, and restores original XAML brushes when the IPC channel closes.

Wallpaper uses an independent, protected recovery journal named `wallpaper-recovery.bin` beside the Accent recovery journal. It records the original wallpaper for each monitor, original background color and image-position setting, slideshow items/options exposed by Windows, and the image/color states applied during the active CrayonShell session. The journal is checksummed, written atomically and restricted to the current user and SYSTEM. On helper startup, Wallpaper recovery runs before the helper accepts IPC requests. If Windows reports an external desktop change, the bridge preserves it and does not automatically reclaim wallpaper ownership until the component sends a restore/release request.

The authenticated Wallpaper HTTP endpoints are:

- `GET /api/v1/wallpaper/capabilities`
- `GET /api/v1/wallpaper/status`
- `POST /api/v1/wallpaper/apply` with `{"path":"C:\\path\\to\\image.jpg"}` or `{"color":"#RRGGBB"}`
- `POST /api/v1/wallpaper/restore` with an empty body or `{}`

The Wallpaper provider is separate from Accent Color and Taskbar Tint. This bridge exposes the native operations only; CrayonShell's user-facing enable/disable preference, theme/preset resolution and no-image fallback remain in the CrayonShell application.

## Build requirements

- Windows 10/11 development machine or Windows Server 2022 CI.
- Visual Studio 2022 Build Tools with the C++ desktop workload.
- MSVC v143 and Windows 10 SDK.
- PowerShell 7 or Windows PowerShell 5.1.
- Git.

The workflow stages a pinned foobar2000 SDK revision under `vendor/`. SDK files are not committed.

## Local build

1. Stage the pinned foobar2000 SDK into `vendor/foobar2000/` and PFC into `vendor/pfc/` using the same layout as the CI workflow.
2. Open `CrayonShellWindowsBridge.sln`.
3. Build the component for Release / Win32 and Release / x64.
4. Restore `src/taskbar_tap/packages.config` and build `src/taskbar_tap/ExplorerTAP.vcxproj` for Release / x64.
5. Build `CrayonShell.WindowsAgent` for Release / x64.
6. Build and run the native test project for Win32 and x64.
7. Run `scripts/package-component.ps1 -Configuration Release`.

The package and SHA-256 checksum are written to `dist/`. The package includes `CrayonShell.WindowsEvents.dll` and `register-event-source.ps1` beside both component architectures. The TAP and Windows agent report diagnostic failures through `RegisterEventSourceW` and `ReportEventW`, including subsystem, operation, Win32 status, HRESULT, Explorer PID and context. Run `tools/register-event-source.ps1` once as Administrator to install the message resource under `%ProgramData%` and register the `CrayonShell.WindowsBridge` source in Windows Logs > Application. This one-time setup enables friendly message descriptions; normal component and helper operation does not request elevation. Run the script with `-Unregister` to remove the registration. The package includes an Event Viewer message resource and an optional registration script. Run `tools/register-event-source.ps1` as Administrator once to register the stable `CrayonShell.WindowsBridge` source in Windows Logs > Application. Run it with `-Unregister` to remove the source. The script installs the message table under ProgramData with read access for Event Viewer and write access restricted to Administrators and SYSTEM.

## Current implementation status

- [x] Wallpaper Engine interface, Windows COM implementation and independent recovery journal added on `feature/windows-wallpaper-engine`.
- [x] Wallpaper IPC messages and bounded UTF-16 image-path payload added (protocol minor 2).
- [x] Windows Agent initialization, startup recovery, apply/restore commands and orderly shutdown integration added.
- [x] AgentProcess Wallpaper commands and helper-restart state handling added.
- [x] Authenticated HTTP capability/status/apply/restore routes added.
- [ ] Installed Windows build and interactive desktop behavior not yet confirmed.
- [ ] CrayonShell Background Auto-Presets and settings integration is tracked separately in `mhz698a/fb2k-CrayonShell#31`.


- [x] Stage 1 foundation: project layout, x86/x64 component project, x64 agent project, shared RGB parsing, native test project, CI and package script.
- [x] Stage 2 implementation: authenticated loopback HTTP service, protected profile descriptor, x64 helper launch, PID-verified Named Pipe IPC and health endpoints.
- [x] Stage 2 CI verification: x86/x64 component, x64 helper, HTTP/IPC integration tests and package creation pass in GitHub Actions.
- [ ] Installed-host lifecycle validation inside the user's foobar2000 profile.
- [x] Stage 1 TAP lifetime hardening and Event Viewer diagnostics: installer owns and joins the XAML diagnostics worker, retains the TAP module until the installer exits, and synchronizes the retained VisualTreeWatcher. Push and PR CI passed for commit `9dc22468adb2d8447a20c07c13cf4c74200f04f3` (runs `47953103619` and `47953113823`).
- [x] Stage 3 implementation: Windows 11 native x64 Accent Engine provider, capability detection, typed IPC/HTTP operations, registry readback, shell notifications, DWM effective-color confirmation and fake-registry/notifier tests. Its initial in-memory snapshot was replaced by Stage 5 durable recovery.
- [x] Stage 3 CI verification: Win32/x64 component builds, x64 helper, Win32/x64 test builds and runs, package and SHA-256 upload pass in GitHub Actions.
- [x] Stage 4 implementation: pinned TranslucentTB 2026.4 XAML TAP-derived taskbar background observer, per-session Explorer injection and isolated pipe, solid color + alpha, original Brush capture/restore, Explorer restart supervision, external TranslucentTB conflict detection, capabilities/status HTTP and IPC, and no changes to Start/border/classic taskbar.
- [x] Stage 4 CI verification: Win32/x64 component, Explorer TAP x64, helper x64, Win32/x64 test builds and runs, package and SHA-256 upload passed in GitHub Actions.
- [ ] Stage 4 visual validation on a real Windows 11 desktop and installed-host validation.
- [x] Stage 5 implementation: protected durable Accent journal, ownership-aware restore, startup recovery before IPC HELLO, helper heartbeat/restart supervision, orderly shutdown, native foreground monitoring, focus-aware Accent restore/reapply, and Accent/Taskbar Tint desired-state replay after helper restart.
- [x] Stage 5 CI verification: durable recovery and native foreground/replay passed push and pull-request workflows for commit `0e39b9b914c17d3659be209d1ac0d1d4b00815d7` (runs `47755858800` and `47755863853`).
- [ ] Stage 6: CrayonShell Theme Engine integration.
- [ ] Stage 7: settings UI.
- [ ] Stage 8: distribution and compatibility matrix.

Stage 3 introduced the Windows Accent Color provider, restricted to native Windows 11 x64 Workstation builds 22000+ and a working DWM color query. It leaves AccentPalette bytes and taskbar/start prevalence preferences unchanged. Stage 5 now supplies durable recovery for the six Accent registry values the provider writes. Taskbar Tint uses Explorer-process-scoped XAML Brush capture and restores through TAP pipe disconnection; the Brush itself is not serialized. Stage 5 now includes native foreground monitoring through `SetWinEventHook(EVENT_SYSTEM_FOREGROUND)` with a native `GetForegroundWindow` polling fallback, focus-aware Accent deferral/restore/reapply, and cached Accent/Taskbar Tint desired-state replay after a helper restart. The focus/replay commit passed both CI workflows. This package is not ready for daily installation until the installed foobar2000/WebView2 lifecycle is validated, and focus plus XAML appearance are verified on a real Windows 11 desktop.


## Stage 4 — Taskbar Tint

The Taskbar Tint provider is limited to the modern Windows 11 XAML taskbar and only replaces the `TaskbarFrame/BackgroundFill` brush. It captures and restores the original Brush object, supports RGB plus alpha, supervises Explorer restarts, and reports an explicit conflict if an external `TranslucentTB.exe` process is present. It does not modify Start, taskbar borders, classic taskbars or an existing TranslucentTB installation.

The TAP is adapted from TranslucentTB 2026.4 (GPL-3.0), pinned to `05bbdf57c8a185bfbb44e5f11457e45365994e82`. See `third_party/TranslucentTB-2026.4/NOTICE.md` and `LICENSE.md`. The final package contains the same helper/TAP payload beside both the root x86 component and the x64 component directory.

Stage 4 implementation and CI verification are complete. The successful PR workflow is https://github.com/mhz698a/foo_crayonshell_windows_bridge/actions/runs/47748953472 and the successful push workflow is https://github.com/mhz698a/foo_crayonshell_windows_bridge/actions/runs/47748947303. CI does not inject into Explorer or change the runner's taskbar, so visual validation on a real Windows 11 desktop remains pending. Daily installation remains blocked by installed foobar2000/WebView2 lifecycle validation and real-desktop focus/XAML verification.


## Stage 5 — Session lifecycle and crash recovery

The Accent Engine now uses a versioned binary recovery journal at the foobar2000 profile subfolder foo_crayonshell_windows_bridge/recovery.bin.

- The journal contains exact original registry values (including missing values, type and bytes) and the values currently owned by CrayonShell for the six registry entries Accent Color writes.
- The payload is bounded and checksummed. The writer uses a random temporary file, FlushFileBuffers and an atomic write-through replacement.
- The journal directory and file are restricted to the current user and LocalSystem with a protected DACL. Reparse points and registry targets outside the fixed allowlist are rejected.
- The helper recovers an unfinished Accent session before sending IPC HELLO. If the journal is unreadable or recovery fails, Accent reports recoveryReady=false and refuses new applies until recovery succeeds.
- Restore compares current values with the last values written by CrayonShell. It restores only values still owned by the bridge, preserves later Windows/user changes, verifies readback, and clears the journal only after successful completion.
- Partial restores are repeatable: the journal remains until every owned value is reconciled and the shell notification succeeds.
- The component supervises the helper with a two-second process/IPC health check and restarts an exited or unresponsive helper. Each replacement helper runs startup recovery before becoming connected.
- Orderly shutdown sends one helper-owned shutdown command; the helper restores Taskbar Tint and Accent Color before acknowledging.

Taskbar Tint has a different recovery boundary. The original XAML Brush is an Explorer-process object and is not serializable. The TAP restores it when its private pipe disconnects; when Explorer itself restarts, its old XAML tree and brushes are destroyed. A helper restart restores Accent from the durable journal before HELLO; the component then replays the last desired Accent when foobar2000 is foreground and replays the desired Taskbar Tint regardless of focus. The TAP is started before the helper handshake so that the replay request can be accepted immediately. The native focus/replay integration passed CI in both push and pull-request runs for commit `0e39b9b914c17d3659be209d1ac0d1d4b00815d7`.

The Stage 5 CI verifies native x86/x64 component builds, x64 helper/TAP builds, recovery and registry-engine tests on x86/x64, the live component/helper IPC test, and package/checksum generation. CI uses fake registry/notifier objects for Accent engine tests and does not inject into Explorer or modify the runner's Windows appearance.

**Not yet daily-install-ready:** installed foobar2000/WebView2 lifecycle validation and visual verification of foreground transitions and the XAML taskbar on an interactive Windows 11 desktop remain outstanding.
