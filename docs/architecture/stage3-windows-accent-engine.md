# Stage 3 — Windows Accent Engine

## Scope

Stage 3 implements the Windows 11 user Accent Color provider inside the x64 helper. It does not implement Taskbar Tint or Explorer integration.

## Provider selection

The first provider is `windows11-registry-v1`. It is selected only when all of the following are true:

- The host reports Windows major version 10 with build 22000 or later.
- The product type is a workstation, not Windows Server.
- The native system architecture is AMD64/x64. ARM64 is rejected even when Windows can run the x64 helper under emulation.
- The helper can query the active DWM color through `DwmGetColorizationColor`.
- The current user can query and set values in the DWM, Explorer Accent and Desktop personalization keys.

This is a conservative capability gate, not a claim that every later Windows build has been validated on a physical desktop. The runtime capability response reports the detected Windows build, whether the existing 32-byte AccentPalette value is available and whether DWM effective-color querying is available.

## State captured and changed

Before the first write, the helper captures the exact previous value for each item below, including registry type, raw bytes and whether the value was absent:

| Key | Value | Purpose |
|---|---|---|
| `HKCU\Software\Microsoft\Windows\DWM` | `AccentColor` | DWM accent color |
| `HKCU\Software\Microsoft\Windows\DWM` | `ColorizationColor` | DWM colorization color |
| `HKCU\Software\Microsoft\Windows\DWM` | `ColorizationAfterglow` | DWM afterglow color |
| `HKCU\Software\Microsoft\Windows\CurrentVersion\Explorer\Accent` | `AccentColorMenu` | Explorer accent color |
| Same Explorer Accent key | `StartColorMenu` | Start menu accent color |
| Same Explorer Accent key | `AccentPalette` | Captured for exact restoration; not modified in this stage |
| `HKCU\Control Panel\Desktop` | `AutoColorization` | Temporarily selects manual accent rather than wallpaper-derived color |

The provider preserves the original alpha byte in the two DWM colorization values and uses Windows' ABGR DWORD encoding for the DWM accent, DWM colorization and Explorer menu values. The existing `AccentPalette` is captured byte-for-byte for restoration and reported for diagnostics, but it is not modified. Its slots map to multiple UI surfaces, including taskbar-related surfaces; changing one based on an assumed index would couple Accent Color to Taskbar Tint and could alter an unintended Windows surface.

The provider deliberately does not change `ColorPrevalence`, `EnableWindowColorization`, theme light/dark mode, transparency, or any Start/taskbar visibility preference. Taskbar tint is a separate subsystem.

## Apply and restore

- RGB input accepts only canonical `#RRGGBB`.
- The first apply captures the original registry values. Subsequent theme color changes reuse that first snapshot.
- Registry writes are followed by exact readback verification. The helper then queries DWM's effective color with `DwmGetColorizationColor` (which reports `0xAARRGGBB`) and compares its normalized RGB channels to the requested color.
- The helper broadcasts `WM_SETTINGCHANGE` for the DWM and Explorer Accent sections and `WM_THEMECHANGED` using bounded `SendMessageTimeoutW` calls.
- A write, registry readback, notification, unavailable DWM query or effective-color mismatch triggers a best-effort rollback. The HTTP response includes the observed effective RGB value for diagnostic mismatches.
- Restore writes the captured type and bytes back, or deletes a value that was originally absent. Successful restore clears the in-memory snapshot; repeated restore is a no-op.

All registry and shell notification work runs in the x64 helper, not in foobar2000's UI thread. No administrator elevation is requested.

## Protocol and local API

Named Pipe adds fixed-size, versioned request/response payloads:

- `QUERY_ACCENT_CAPABILITIES` → OS version, provider and capability flags.
- `APPLY_ACCENT` → packed RGB value.
- `RESTORE_ACCENT` → result status and Win32 diagnostic.

Authenticated loopback HTTP routes:

- `GET /api/v1/accent/capabilities`
- `POST /api/v1/accent/apply` with `{"color":"#RRGGBB"}`
- `POST /api/v1/accent/restore` with an empty body or `{}`

A route returns success only after the helper reports success. Unsupported OS/provider returns a distinct status; transport errors remain separate.

## Recovery boundary

The snapshot currently lives in helper memory. The helper attempts restoration on an orderly restore request, bridge shutdown and normal IPC disconnect. A forced process termination, power loss or system crash can still interrupt restoration. Durable atomic journaling, detection of incomplete sessions and ownership-aware recovery are explicitly Stage 5. Therefore Stage 3 CI success is not the installation-ready milestone.

## Test coverage

Native tests use an injected fake registry and notifier. They verify provider gating including native ARM64 rejection and DWM query availability, supported/unsupported OS behavior, color encoding, alpha preservation, palette preservation, effective-color confirmation/mismatch rollback, preservation of values and types, restoration of absent values, repeated apply, idempotent restore and rollback after a write failure. The tests run in both Win32 and x64 test configurations; live IPC tests exercise the new typed messages without writing to the CI host registry.
