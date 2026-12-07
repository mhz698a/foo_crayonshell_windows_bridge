# Stage 5 — Session lifecycle and crash recovery

## Scope

Stage 5 adds durable recovery for Windows Accent registry state and establishes helper supervision and orderly shutdown. It does not change the provider compatibility envelope from Stage 3 or the XAML surface from Stage 4.

## Accent recovery journal

Path:

<code>&lt;foobar2000-profile&gt;\foo_crayonshell_windows_bridge\recovery.bin</code>

The journal is a versioned binary record with a CRC-32 payload checksum. It contains exactly six allowlisted registry targets that Accent Color writes:

- <code>HKCU\Software\Microsoft\Windows\DWM\AccentColor</code>
- <code>HKCU\Software\Microsoft\Windows\DWM\ColorizationColor</code>
- <code>HKCU\Software\Microsoft\Windows\DWM\ColorizationAfterglow</code>
- <code>HKCU\Software\Microsoft\Windows\CurrentVersion\Explorer\Accent\AccentColorMenu</code>
- <code>HKCU\Software\Microsoft\Windows\CurrentVersion\Explorer\Accent\StartColorMenu</code>
- <code>HKCU\Control Panel\Desktop\AutoColorization</code>

Each target records the original value (existence, registry type and exact bytes) and the last value expected to have been written by CrayonShell. <code>AccentPalette</code> remains outside the set because this provider does not write it.

The writer serializes into memory, creates a uniquely named file with a protected user/SYSTEM DACL, flushes it, and replaces the active journal atomically with write-through semantics. The journal directory has a protected DACL. File and parent reparse points are rejected; the parser validates fixed schema/version, count, sizes, checksum, target allowlist and exact target multiplicity. The parser never accepts arbitrary registry paths from the file.

## Startup and restoration order

The helper constructs the journal store and Accent Engine, then calls <code>recover_pending()</code> before it opens the component pipe and sends <code>HELLO</code>. The component does not consider the helper connected until recovery has completed and the handshake arrives.

When the journal is absent, recovery is a no-op and the Accent provider becomes available after platform capability checks. When the journal is corrupt, inaccessible or cannot be reconciled, the helper stays connected for diagnostics but reports <code>recoveryReady=false</code>; new Accent applies are rejected. The restore endpoint continues to attempt recovery against the same journal.

Restore is ownership-aware:

1. Read the current value for each allowlisted target.
2. If it equals the last value written by CrayonShell, restore the exact original value or delete the value if it did not previously exist.
3. If it already equals the original, leave it untouched.
4. If it matches neither, preserve it as a later Windows/user change and set the ownership-conflict result flag.
5. Verify restored values by reading them back.
6. Notify the shell and clear the journal only after the full restoration succeeds.

If one write or readback fails, the journal remains. A subsequent restore or helper startup repeats the process; entries already restored are detected as original and are not overwritten. If the user changes a registry value between color applies, the new external value is adopted as that entry's baseline before the next CrayonShell write.

The capability response includes <code>recoveryReady</code>. The Accent restore response reports <code>externalChangesPreserved</code> and uses <code>restored-with-external-changes</code> when it preserved registry values that were no longer owned by the bridge.

## Helper and host lifecycle

The component checks helper process liveness and IPC PING every two seconds. On exit, pipe failure or missed heartbeat it closes the stale process/pipe state and starts a replacement helper. Startup recovery runs before the replacement helper's HELLO, preventing a new Accent apply from overtaking recovery. The host also observes native foreground changes with `SetWinEventHook(EVENT_SYSTEM_FOREGROUND)` and verifies the current foreground HWND's PID against the foobar2000 process. If the event hook cannot be installed, it polls `GetForegroundWindow()` on the runtime worker. Focus loss restores Accent while retaining the desired color; focus gain reapplies it. Requests received while the host is in the background are cached and returned as `deferred-by-focus`, without changing the global Windows Accent.

On orderly shutdown the component sends one <code>Shutdown</code> message. The helper then stops Taskbar Tint, asks the Explorer TAP to restore its original Brush, restores Accent through the durable journal, and acknowledges shutdown. If foobar2000 is forcibly terminated, the helper observes closure of the component pipe and follows the same restore path. If the helper itself is terminated, Accent recovery is deferred to the next helper start.

## Taskbar Tint recovery boundary

The original taskbar Brush is a COM/XAML object owned by the current Explorer process. It cannot be meaningfully serialized to the profile journal. The TAP session is tied to a verified Explorer PID and a private pipe. When the helper pipe closes, the TAP restores the exact original Brush. If Explorer restarts, its old XAML tree and Brush objects are destroyed with that process, and a new TAP session can attach to the new Explorer process.

A helper crash therefore causes the old TAP pipe to close and its Brush restoration path to run. The component retains the latest desired Accent and Taskbar Tint (RGB + alpha) in process memory. Once a replacement helper sends HELLO, AgentProcess replays Accent only when foobar2000 is foreground and always replays the desired Taskbar Tint. The helper starts the Taskbar Tint worker before HELLO, allowing that replay to be accepted immediately. A full foobar2000 process exit is different: the component's desired-state cache is gone, and orderly shutdown/pipe disconnect restores both systems.

## Verification

The Stage 5 GitHub Actions workflow for commit 1184a78bb3ab7f72249d54b78bbf4c005184ba9b passed:

- Win32 and x64 foobar2000 component builds
- x64 Windows helper and Explorer TAP builds
- Win32 and x64 native test builds and executions
- Accent Engine tests for recovery-before-enable, crash recovery, repeatable restore, external value preservation and rollback
- On-disk journal tests for write/read across instances, checksum corruption rejection, clear and target allowlist
- Component/helper IPC integration
- .fb2k-component packaging and SHA-256 checksum upload

The automated tests do not write to the real Windows registry, inject into Explorer, validate focus behavior or render the taskbar on the runner.

## Installation gate

Do not use this package as a daily installation yet. Remaining validation/work:

- final CI approval for foreground/replay commit `0e39b9b914c17d3659be209d1ac0d1d4b00815d7`
- installed foobar2000 load/unload lifecycle and WebView2 service-descriptor bootstrap
- visual verification of focus transitions and the modern XAML taskbar on an interactive Windows 11 Workstation x64 desktop
