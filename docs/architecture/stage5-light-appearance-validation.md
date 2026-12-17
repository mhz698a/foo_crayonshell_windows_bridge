# Stage 5 — Light appearance with neutral taskbar

## Applied native contract

The CrayonShell `light-taskbar` intent is sent through the typed Windows Appearance endpoint with the manually selected RGB Accent value. The Bridge applies one unified session transition:

- `Themes\\Personalize\\AppsUseLightTheme` = 1.
- `Themes\\Personalize\\SystemUsesLightTheme` = 1.
- `Themes\\Personalize\\ColorPrevalence` = 0, so the selected Accent is not used as the Start/taskbar tint.
- DWM Accent values, Explorer Accent DWORD values and the eight RGBA entries in `Explorer\\Accent\\AccentPalette` retain the selected color for other compatible Windows surfaces.

The Windows light-mode settings establish the intended neutral/light taskbar appearance. The Bridge reports the observed mode values, taskbar Accent preference and selected Accent separately; it does not infer final taskbar pixels from registry readback.

## Preference isolation

The Bridge does not write `DWM\\ColorPrevalence` or `DWM\\EnableWindowColorization`. The independent Windows preference for title bars and window borders is outside this operation and remains unchanged.

No Explorer process restart is requested. The operation uses the same bounded shell-notification path and session journal as the dark mode.

## Session and ownership

Switching from dark to light updates only the expected values in the active journal. It does not replace the first captured baseline. Switching back to dark follows the same journal; final restore returns still-owned values to their original type/bytes and preserves externally changed values.

## Automated coverage

The native Windows Appearance test exercises the transition into `LightTaskbarNeutral` and verifies:

- both app and system light-mode values are 1 in registry readback and the returned status;
- `Personalize\\ColorPrevalence` is 0;
- the selected Accent remains in DWM and Explorer Accent DWORD values and all eight palette entries;
- the separate DWM title-bar/window-border values remain untouched;
- the subsequent transition back to dark retains the original recovery baseline and restore returns the exact original registry state.

CrayonShell tests cover explicit `light-taskbar` rule resolution, transition from a dark rule to a light rule without an intermediate restore, and the authenticated typed Bridge payload.

## Visual verification boundary

CI proves the requested values, readback and notification path. It does not inspect taskbar pixels, prove the foreground glyph color, or establish that Windows completed a visual repaint. `visualConfirmation` therefore remains `not-verified` until the behavior is observed on a real supported Windows desktop.
