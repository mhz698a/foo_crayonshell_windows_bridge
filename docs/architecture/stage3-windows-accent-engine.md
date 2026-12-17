# Windows Accent Engine — superseded design note

The original Accent-only Stage 3 design described a memory-only snapshot, palette preservation without modification, and separate treatment of the Taskbar Tint subsystem. That design has been replaced by the unified Windows Appearance session.

The current implementation is documented in:

- [Windows Appearance IPC contract](windows-appearance-contract.md)
- [Stage 3 — Native Windows appearance session](stage3-windows-appearance-session.md)

The shared session captures Accent values, both Windows app/system light-mode values, and the Start/taskbar Accent prevalence preference in one durable journal. It retains the original baseline across mode/color changes, restores only still-owned values, and preserves historical 6-, 7- and 8-entry journals.

Do not use the old memory-only recovery, palette-preservation-only, or independent Accent/Taskbar model described by earlier revisions of this document.
