# Windows Appearance IPC contract

## Purpose

This contract is the native boundary between CrayonShell and Windows Bridge. It describes one owned Windows appearance session. Theme selection and preset resolution remain in CrayonShell.

The contract does not alter the independent Windows preference for title bars and window borders. It does not expose arbitrary registry paths or values.

## Supported intentions

Each apply request supplies exactly one mode and one manually selected RGB Accent value.

| Mode | Windows app mode | Windows system mode | Start/taskbar Accent preference | Accent |
|---|---|---|---|---|
| DarkAccentVisible | Dark | Dark | Enabled | Requested RGB |
| LightTaskbarNeutral | Light | Light | Disabled, so Accent does not tint the taskbar | Requested RGB retained for other Windows surfaces |

LightTaskbarNeutral does not clear Accent. It sets the Windows app/system theme values to light and disables the Start/taskbar Accent prevalence preference while retaining the chosen Accent values and palette.

The native values are read back exactly. This confirms the configured Windows preferences, not the final taskbar pixels. The Bridge reports visual confirmation as not verified.

## Messages

The IPC protocol minor version is 1.3. Existing message IDs remain unchanged.

| Request | Response | Payload |
|---|---|---|
| QueryWindowsAppearanceCapabilities | WindowsAppearanceCapabilities | No request payload |
| QueryWindowsAppearanceStatus | WindowsAppearanceStatus | No request payload |
| ApplyWindowsAppearance | WindowsAppearanceResult | mode + accent_rgb |
| RestoreWindowsAppearance | WindowsAppearanceResult | No request payload |

WindowsAppearanceMode accepts only DarkAccentVisible and LightTaskbarNeutral. RGB is packed as 0x00RRGGBB; the high byte must be zero.

## Capabilities and state

Capabilities report the Windows version/build, selected provider and independent flags for OS support, native x64, registry access, required theme values, Accent values and recovery readiness.

Status returns the observable app-mode and system-mode values, whether Start/taskbar Accent prevalence is enabled, and the observed Accent RGB. A flag indicates whether each value was readable; zero must not be confused with an unavailable value.

## Apply result semantics

A result distinguishes requested mode/color, observed app/system mode, taskbar Accent visibility, Win32 error and result code. Flags distinguish exact registry readback, notification delivery, an active recovery snapshot, suppression of taskbar Accent, and an ownership conflict.

The HTTP surface also returns visualConfirmation as not-verified (or not-available in capabilities). A successful transport response, registry readback or shell notification is not proof that Explorer completed a visual repaint.

## Ownership and restoration

The first apply captures one original state in the durable recovery journal. Applying another mode or Accent color updates the session's expected values without replacing the original baseline. Restore returns only values still owned by the Bridge to their captured originals; later external changes are preserved and reported.

The journal accepts historical 6-, 7- and 8-entry Accent snapshots and the current 10-entry appearance snapshot.

## Explicit exclusions

- No Explorer restart.
- No private Windows API or undocumented ordinal.
- No change to DWM ColorPrevalence or EnableWindowColorization, which govern the separate title-bar/window-border preference.
- No Taskbar Tint/XAML brush injection for these rules.
- No caller-supplied registry paths, commands or shell execution.

## Implementation

The native session and its compatibility requirements are described in stage3-windows-appearance-session.md.
