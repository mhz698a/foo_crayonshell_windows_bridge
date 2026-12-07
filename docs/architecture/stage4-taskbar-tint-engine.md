# Stage 4 — Taskbar Tint Engine

## Upstream and license

The Explorer XAML observer is adapted from TranslucentTB 2026.4, pinned to commit `05bbdf57c8a185bfbb44e5f11457e45365994e82`. Adapted code lives in `src/taskbar_tap/`. The full GPL-3.0 license and modification notice are in `third_party/TranslucentTB-2026.4/` and are copied into the package. No TranslucentTB executable, tray UI, settings or external installation is bundled, launched, configured or modified.

## Compatibility and surface

The provider requires Windows 11 Workstation build 22000+, a native x64 Explorer process and the modern XAML taskbar. It changes only the `Rectangle` named `BackgroundFill` below `Taskbar.TaskbarFrame`, using a solid RGBA brush. It does not modify `BackgroundStroke`, Start, search, task view, notification center, classic taskbars, Windows 10, taskbar visibility, theme mode or DWM Accent Color. If the expected tree is not present, the provider reports unsupported; it does not fall back to another surface.

## Session and security

The helper resolves `Shell_TrayWnd`, its owning TID/PID, verifies the image path against the Windows directory and checks native AMD64 with `IsWow64Process2`. It checks for an external `TranslucentTB.exe` process and fails closed on a detected conflict. It creates a random per-session folder below LocalAppData, a uniquely named TAP DLL copy, a protected user/SYSTEM DACL, and a same-user/SYSTEM pipe with `PIPE_REJECT_REMOTE_CLIENTS`. The thread-specific hook is used only to load the TAP into the verified Explorer thread. The helper validates the pipe client PID and image path before accepting the TAP Hello.

The TAP has a CrayonShell-specific CLSID, pipe prefix, connection name and protocol. They do not reuse TranslucentTB identifiers. Explorer receives no arbitrary commands or paths over the pipe.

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

Do not install for daily use yet. Stage 3 Accent state is still in memory. Stage 5 durable journaling, ownership-aware restore and incomplete-session recovery remain required, as do installed foobar2000 lifecycle and WebView2 bootstrap validation.