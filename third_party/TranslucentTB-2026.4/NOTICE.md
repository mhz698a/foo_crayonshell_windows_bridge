# Third-party notice — TranslucentTB 2026.4

The CrayonShell Windows Bridge contains an adapted Windows 11 XAML taskbar observer derived in part from the ExplorerTAP/XAML Diagnostics implementation in TranslucentTB.

- Upstream project: https://github.com/TranslucentTB/TranslucentTB
- Upstream version: 2026.4
- Pinned upstream commit: `05bbdf57c8a185bfbb44e5f11457e45365994e82`
- Upstream license: GNU General Public License, version 3 (GPL-3.0)
- Complete license text: `LICENSE.md`

The files in `src/taskbar_tap/` are the CrayonShell-modified adaptation. They use a CrayonShell-specific COM class identifier, pipe prefix, protocol, per-session DLL name and named-pipe ACL. The adaptation is restricted to observing the Windows 11 XAML taskbar and replacing/restoring the `TaskbarFrame` background brush. It does not include TranslucentTB's tray UI, dynamic state system, settings, blur/acrylic implementation, Explorer hooks for other Windows builds, or its executable.

CrayonShell does not launch, configure, update, or modify an independently installed TranslucentTB instance. If `TranslucentTB.exe` is detected, CrayonShell reports an external conflict and leaves the taskbar untouched.

The modified TAP source is distributed in this repository under `src/taskbar_tap/`. The complete upstream GPL-3.0 license text is provided in this directory and is copied into the component package alongside the derived TAP DLL.
