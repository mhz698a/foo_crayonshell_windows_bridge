# Windows Appearance IPC contract

## Purpose

This contract is the native boundary between CrayonShell and the Windows Bridge. It describes one owned Windows appearance session and deliberately keeps theme selection in CrayonShell.

The contract does not combine Accent Color with the independent Windows preference for title bars and window borders. It does not expose arbitrary registry paths or values.

## Supported intentions

Each apply request supplies exactly one mode and one manually selected RGB Accent value.

| Mode | Windows app mode | Windows system mode | Taskbar appearance | Accent |
|---|---|---|---|---|
| `DarkAccentVisible` | Dark | Dark | Accent is intended to be visible | Requested RGB |
| `LightTaskbarNeutral` | Light | Light | Neutral light taskbar with dark text; Accent must not tint the taskbar | Requested RGB retained for other Windows surfaces |

The second mode is not a request to clear Accent. It preserves the selected Accent value while separating taskbar tint from that value. The implementation stages must verify the exact Windows controls required for this behavior on the supported builds before claiming visual success.

## Messages

The IPC protocol minor version is 1.3. Existing message IDs remain unchanged.

| Request | Response | Payload |
|---|---|---|
| `QueryWindowsAppearanceCapabilities` | `WindowsAppearanceCapabilities` | No request payload |
| `QueryWindowsAppearanceStatus` | `WindowsAppearanceStatus` | No request payload |
| `ApplyWindowsAppearance` | `WindowsAppearanceResult` | `mode` + `accent_rgb` |
| `RestoreWindowsAppearance` | `WindowsAppearanceResult` | No request payload |

`WindowsAppearanceMode` accepts only `DarkAccentVisible` and `LightTaskbarNeutral`. RGB is packed as `0x00RRGGBB`; the high byte must be zero.

## Capabilities and state

Capabilities report the Windows version/build, selected provider and independent flags for OS support, native x64, registry access, required theme values, Accent values and recovery readiness.

Status returns the observable app-mode and system-mode values, whether taskbar Accent prevalence is enabled, and the observed Accent RGB. A flag indicates whether each value was readable; a zero must not be confused with an unavailable value.

## Apply result semantics

A result distinguishes the requested mode/color, observed app/system mode, taskbar Accent visibility, Win32 error and result code. Flags distinguish exact registry readback, notification delivery, an active recovery snapshot, suppression of taskbar Accent, and an ownership conflict.

A successful transport response is not proof of a visual shell repaint. A future implementation may report that values were written and read back while separately reporting whether shell notification was delivered. It must not claim a visual result unless a supported observable signal establishes it.

## Ownership and restoration

The first apply in a CrayonShell session captures one original state. Applying another mode or Accent color updates the session's expected values without replacing the original baseline. Restore returns only values still owned by the Bridge to their captured originals; later external user changes must be preserved and reported as ownership conflicts.

The native engine and durable journal are implemented in later stages. This stage establishes only the typed IPC contract and its framing validation.

## Explicit exclusions

- No Explorer restart.
- No private Windows API or undocumented ordinal in the contract.
- No change to the separate title-bar/window-border preference.
- No Taskbar Tint/XAML brush injection.
- No caller-supplied registry paths, commands or shell execution.
