# foo_crayonshell_windows_bridge

Dedicated Windows integration bridge for CrayonShell.

This repository is intentionally independent from `foo_crayonshell_bridge`, which remains reserved for file operations.

## Responsibilities

- Windows 11 user Accent Color synchronization.
- Windows 11 taskbar tint synchronization.
- Recovery of Windows values changed by this feature.
- Communication between CrayonShell, the foobar2000 component and the Windows helper.

## Architecture

- **foobar2000 component:** C++ component built for Win32/x86 and x64. It will own the authenticated loopback API and lifecycle coordination.
- **Windows agent:** separate x64 process. It will own operations that interact with Windows settings and Explorer, so they never run on foobar2000's UI thread.
- **Shared native contracts:** validated color values and versioned IPC/API contracts.
- **Tests:** native tests built and executed for Win32 and x64.
- **Packaging:** multi-architecture `.fb2k-component` containing both component DLLs and the x64 agent payload.

The Stage 1 agent is only a buildable skeleton. It supports `--version`; it does not modify the registry, attach to Explorer or run as a background process yet.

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
- [ ] Stage 2: authenticated local service and IPC.
- [ ] Stage 3: Windows Accent Engine.
- [ ] Stage 4: Taskbar Tint Engine.
- [ ] Stage 5: session lifecycle and crash recovery.
- [ ] Stage 6: CrayonShell Theme Engine integration.
- [ ] Stage 7: settings UI.
- [ ] Stage 8: distribution and compatibility matrix.

No operation that changes Windows appearance is implemented in this foundation.
