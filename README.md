# foo_crayonshell_windows_bridge

Dedicated Windows integration bridge for CrayonShell.

This repository is intentionally independent from `foo_crayonshell_bridge`, which remains reserved for file operations.

## Responsibilities

- Windows 11 user Accent Color synchronization.
- Windows 11 taskbar tint synchronization.
- Recovery of Windows values changed by this feature.
- Communication between CrayonShell, the foobar2000 component and the Windows helper.

## Architecture

- **foobar2000 component:** C++ component built for Win32/x86 and x64. It owns the authenticated loopback API and lifecycle coordination.
- **Windows agent:** separate x64 process. Windows settings and Explorer operations will run here, never on foobar2000's UI thread.
- **Shared native contracts:** validated color values and versioned IPC/API contracts.
- **Tests:** native tests built and executed for Win32 and x64.
- **Packaging:** multi-architecture `.fb2k-component` containing both component DLLs and the x64 agent payload.

The helper connects to a protected local named pipe created by the component. The component verifies the client PID against the process it launched. The current protocol includes HELLO, PING/PONG, typed Accent Color capability/apply/restore messages and graceful shutdown. The helper performs user-scope registry operations and shell notifications; it does not attach to Explorer.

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
4. Build `CrayonShell.WindowsAgent` for Release / x64.
5. Build and run the native test project for Win32 and x64.
6. Run `scripts/package-component.ps1 -Configuration Release`.

The package and SHA-256 checksum are written to `dist/`.

## Current implementation status

- [x] Stage 1 foundation: project layout, x86/x64 component project, x64 agent project, shared RGB parsing, native test project, CI and package script.
- [x] Stage 2 implementation: authenticated loopback HTTP service, protected profile descriptor, x64 helper launch, PID-verified Named Pipe IPC and health endpoints.
- [x] Stage 2 CI verification: x86/x64 component, x64 helper, HTTP/IPC integration tests and package creation pass in GitHub Actions.
- [ ] Installed-host lifecycle validation inside the user's foobar2000 profile.
- [x] Stage 3 implementation: Windows 11 native x64 Accent Engine provider, capability detection, typed IPC/HTTP operations, exact in-memory snapshot/restore, registry readback, shell notifications, DWM effective-color confirmation and fake-registry/notifier tests.
- [x] Stage 3 CI verification: Win32/x64 component builds, x64 helper, Win32/x64 test builds and runs, package and SHA-256 upload pass in GitHub Actions.
- [ ] Stage 4: Taskbar Tint Engine.
- [ ] Stage 5: session lifecycle and crash recovery.
- [ ] Stage 6: CrayonShell Theme Engine integration.
- [ ] Stage 7: settings UI.
- [ ] Stage 8: distribution and compatibility matrix.

Stage 3 adds Windows Accent Color only. The first provider is restricted to native Windows 11 x64 Workstation builds 22000+, requires a working DWM color query, and leaves AccentPalette bytes and taskbar/start prevalence preferences unchanged. Taskbar tint, Explorer integration, durable crash-recovery journal and user-change ownership detection remain outside this stage. This CI package is not ready for daily installation until Stage 5 recovery and the installed foobar2000/WebView2 lifecycle validation are complete.
