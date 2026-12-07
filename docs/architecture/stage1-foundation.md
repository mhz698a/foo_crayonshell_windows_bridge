# Stage 1 — Windows bridge foundation

## Separation boundaries

`foo_crayonshell_windows_bridge.dll` and `CrayonShell.WindowsAgent.exe` are separate binaries with separate responsibilities.

The component is compiled for Win32 and x64 because foobar2000 can run in either architecture. The Windows agent is x64-only for the initial Windows 11 x64 target. Explorer integration must execute in a process with an architecture compatible with Explorer; it must not be loaded into the foobar2000 process.

The component must not perform registry writes, Explorer discovery, XAML tree access, process waits or other potentially blocking Windows operations from foobar2000 callbacks. Later stages will move these operations into owned workers or the helper process.

## Current native contract

`src/shared/color_value.h` defines a small, platform-independent RGB value and a strict `#RRGGBB` parser.

- The parser accepts exactly seven characters.
- Hex digits are case-insensitive.
- Invalid input leaves the output value unchanged.
- Alpha is not embedded in RGB. Taskbar opacity remains a separate value in the future Taskbar Tint contract.

The color parser is a foundation utility, not yet a public HTTP or IPC contract.

## Build matrix

| Target | Win32 | x64 |
|---|---:|---:|
| foobar2000 component | Yes | Yes |
| Windows agent | No | Yes |
| Native tests | Yes | Yes |

The SDK is staged from the pinned upstream snapshot in CI and is not committed as vendored source.

## Explicit non-goals

Stage 1 does not:

- Start an HTTP listener.
- Create a service descriptor or bearer token.
- Launch the Windows agent.
- Read or write the Windows registry.
- Change Accent Color.
- Hook or modify Explorer.
- Change the taskbar.
- Integrate with CrayonShell's frontend.

These responsibilities begin in subsequent stages after their contracts and recovery behavior are implemented.
