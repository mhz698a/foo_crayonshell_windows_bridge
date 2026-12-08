# Stage 4 — Taskbar Tint Engine

## Upstream and license

The Explorer XAML observer is adapted from TranslucentTB 2026.4, pinned to commit `05bbdf57c8a185bfbb44e5f11457e45365994e82`. Adapted code lives in `src/taskbar_tap/`. The full GPL-3.0 license and modification notice are in `third_party/TranslucentTB-2026.4/` and are copied into the package. No TranslucentTB executable, tray UI, settings or external installation is bundled, launched, configured or modified.

## Compatibility and surface

The provider requires Windows 11 Workstation build 22000+, a native x64 Explorer process and the modern XAML taskbar. It changes only the `Rectangle` named `BackgroundFill` below `Taskbar.TaskbarFrame`, using a solid RGBA brush. It does not modify `BackgroundStroke`, Start, search, task view, notification center, classic taskbars, Windows 10, taskbar visibility, theme mode or DWM Accent Color. If the expected tree is not present, the provider reports unsupported; it does not fall back to another surface.

## Session and security

The helper resolves `Shell_TrayWnd`, its owning TID/PID, verifies the image path against the Windows directory and checks native AMD64 with `IsWow64Process2`. It checks for an external `TranslucentTB.exe` process and fails closed on a detected conflict. It creates a random per-session folder below LocalAppData, a uniquely named TAP DLL copy, a protected user/SYSTEM DACL, and a same-user/SYSTEM pipe with `PIPE_REJECT_REMOTE_CLIENTS`. The thread-specific hook is used only to load the TAP into the verified Explorer thread. The helper validates the pipe client PID and image path before accepting the TAP Hello.

The TAP has a CrayonShell-specific CLSID, pipe prefix, connection name and protocol. They do not reuse TranslucentTB identifiers. Explorer receives no arbitrary commands or paths over the pipe.

The TAP installer retries XAML Diagnostics up to 60 times at 500 ms intervals. After `InitializeXamlDiagnosticsEx` succeeds, it calls `IVisualTreeService3::AdviseVisualTreeChange` on a worker owned by the installer. The installer waits 35 seconds for the normal startup window; if the call is still running, it records a warning and continues waiting until the call actually returns. It then joins the worker before the install routine can exit. The worker is never detached, so its instruction pointer cannot outlive the code image.

The hook callback takes an Explorer-side module reference with `GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS)` before starting the installer thread. It releases that reference only through `FreeLibraryAndExitThread` after the installer and its joined diagnostics worker return. The host-side pipe handshake allows 90 seconds, but a helper timeout or hook removal still cannot unload code beneath the live Explorer installer thread. The retained `VisualTreeWatcher` reference is protected by a mutex while XAML Diagnostics calls `SetSite` and while the installer retrieves the watcher.

XAML Fill-change callbacks use a weak controller-lifetime guard instead of an unprotected raw pointer. Queued DispatcherQueue actions re-check the guard before touching controller state. Timed-out queued work is marked cancelled before it can execute as a stale color operation.

## Event Viewer diagnostics

The shared `src/shared/event_log.h` reporter calls `RegisterEventSourceW` and `ReportEventW` directly from the Windows agent and Explorer TAP. The source is `CrayonShell.WindowsBridge`, and each event includes the subsystem, operation, Win32 status and formatted system message, HRESULT, Explorer PID when applicable, and diagnostic context. Reports cover TAP initialization/registration, DispatcherQueue failures and timeouts, background-brush apply/restore failures, agent startup and IPC failures, and taskbar discovery timeout. The discovery timeout is logged before the helper caches that Explorer PID/request as unsupported, avoiding repeated injections.

The message table is defined in `src/shared/event_messages.mc`. CI builds it into the resource-only `CrayonShell.WindowsEvents.dll` using `mc.exe`, `rc.exe` and `link.exe`; the package includes that resource and `register-event-source.ps1` beside both component architectures. Run the registration script once as Administrator to install the message resource under ProgramData and register the source in the Application log. This one-time setup is only for friendly Event Viewer message resolution; normal bridge/foobar2000 operation does not request elevation. Run the script with `-Unregister` to remove the source and its resource file.

## Brush ownership and restore

The TAP observes `IVisualTreeServiceCallback2`, matches DesktopWindowXamlSource to TaskbarFrame, and registers the BackgroundFill shape. It captures the original Brush object, applies a `SolidColorBrush` on the XAML DispatcherQueue and watches for Windows rebuilding the brush. External XAML brush replacements become the new restore baseline before the requested tint is reapplied. Restore assigns the exact captured Brush reference back; it does not synthesize an approximation.

Each apply request carries RGB and alpha (0–255). If no BackgroundFill is found within 30 seconds, the helper restores and caches unsupported for that Explorer PID/request instead of repeatedly injecting. A new color request or Explorer PID permits another attempt. On Explorer restart the helper discovers the new PID, establishes a new session and applies the requested tint. Pipe disconnect triggers best-effort restoration in the TAP.

The TAP remains mapped by XAML Diagnostics for the Explorer process lifetime. When disabled it has no active tint; the per-session DLL can be released when Explorer exits. Files are kept until Windows releases the mapped image.

## Authenticated local API

- `GET /api/v1/taskbar/capabilities`
- `GET /api/v1/taskbar/status`
- `POST /api/v1/taskbar/apply` with `{"color":"#RRGGBB","alpha":128}`
- `POST /api/v1/taskbar/restore` with an empty body or `{}`

States: disabled, unsupported, explorer-unavailable, external-conflict, injecting, waiting-for-taskbar, applied, restoring and error. The apply route reports accepted/intermediate states; the frontend must poll status. Unsupported/external conflict use HTTP 409; helper/injection errors use HTTP 503.

## Verification and readiness

CI builds the Win32/x64 foobar2000 component, x64 helper and x64 TAP, runs the x86/x64 protocol suites and component-to-helper IPC capability/restore tests, then creates the package and checksum. CI does not inject into Explorer or alter a runner's taskbar; visual validation requires a real Windows 11 desktop.

Do not install for daily use yet. Stage 5 durable journaling, ownership-aware restore, incomplete-session recovery, helper supervision and desired-state replay are implemented and CI-verified. Remaining validation is the installed foobar2000/WebView2 load-unload lifecycle and interactive Windows 11 verification of focus transitions, Explorer restart behavior and the XAML taskbar. The Event Log reporter is active in the agent/TAP; run the packaged `register-event-source.ps1` once as Administrator only when friendly Event Viewer descriptions are required.