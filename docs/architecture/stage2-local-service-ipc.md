# Stage 2 — Local service and helper IPC

## Process topology

- `foo_crayonshell_windows_bridge.dll` runs in foobar2000 (Win32/x86 or x64).
- `CrayonShell.WindowsAgent.exe` runs as a separate x64 process.
- The component owns the loopback HTTP listener and creates the local named pipe.
- The agent connects as a named-pipe client and never listens on a network socket.

The component creates and starts the agent from its packaged `tools/` directory. Startup, process creation, pipe connection, HTTP listener and descriptor work run on the component's owned runtime thread. The foobar2000 initialization callback only resolves its profile path and starts that thread.

## Named Pipe contract

Pipe name:

`\\.\pipe\CrayonShellWindowsBridge_<128-bit-random-suffix>`

The component creates the pipe with:

- A protected DACL granting full access only to the current Windows user and LocalSystem.
- `PIPE_REJECT_REMOTE_CLIENTS`.
- One pipe instance.
- Duplex byte mode.
- Overlapped I/O with bounded connect/read/write waits.

The component launches the helper with the pipe name, waits for a connection and validates `GetNamedPipeClientProcessId` against the process handle returned by `CreateProcessW`. A connection from a different process is rejected.

### Binary frame

Every message is a fixed 16-byte header, little-endian:

| Field | Type | Value |
|---|---|---|
| magic | uint32 | `0x42575343` (`CSWB`) |
| protocol_major | uint16 | `1` |
| protocol_minor | uint16 | `0` |
| message_type | uint16 | enum |
| flags | uint16 | `0` |
| payload_size | uint32 | `0` in Stage 2 |

Allowed message types:

- `HELLO (1)`: agent identifies that the pipe has been connected.
- `PING (2)`: component health probe.
- `PONG (3)`: agent health response.
- `SHUTDOWN (4)`: orderly stop requested by the component.
- `ACKNOWLEDGEMENT (5)`: agent confirms shutdown request.

Unknown versions, message types, flags, payloads or magic are rejected. No arbitrary command or registry path is accepted.

## HTTP service

The component binds only to IPv4 loopback (`127.0.0.1`) and requests an ephemeral port. It uses a per-instance 256-bit CNG bearer token encoded as unpadded Base64URL.

- Three bounded request workers and a bounded pending connection queue.
- Exact Host validation against `127.0.0.1:<active-port>`.
- Exact allowed origins: production `https://foo-ui-webview2.local` and optional dev `http://localhost:5173`.
- No wildcard CORS or credentialed CORS.
- Constant-time bearer-token comparison.
- Strict HTTP/1.1 request line and header parsing.
- Duplicate headers, transfer encoding, malformed lengths, oversized bodies and pipelining are rejected.
- Header limit: 16 KiB. Body limit: 4 KiB.
- Socket read/write timeout: 2.5 seconds.
- Only GET, POST and validated OPTIONS preflight are accepted.

### Routes in Stage 2

| Method | Route | Behavior |
|---|---|---|
| GET | `/api/v1/system/health` | Bridge version and helper connectivity state |
| GET | `/api/v1/agent/health` | Performs a bounded IPC ping and reports the response |
| POST | `/api/v1/agent/ping` | Performs a bounded IPC ping; accepts an empty body or `{}` |

No Stage 2 route changes Windows settings or communicates with Explorer.

## Service descriptor

The component publishes:

`<foobar2000-profile>\foo_crayonshell_windows_bridge\service.json`

The directory and descriptor have protected DACLs restricted to the current user and LocalSystem. The directory must not be a reparse point. The descriptor is written to a unique temporary file, flushed, and atomically replaced into place.

The descriptor contains the current process ID, loopback base URL, bearer token, random instance ID and a 24-hour expiry. It is refreshed every six hours. On orderly shutdown, the component deletes the descriptor only when the file still contains its own instance ID.

## Failure behavior

- If the helper is missing or fails to connect, the component can still start the HTTP service. Health reports the helper as unavailable.
- If the HTTP service or descriptor cannot start, the component stops any helper it started and does not publish a descriptor.
- The helper is stopped with a protocol shutdown request, bounded wait and process-handle cleanup. If it does not exit, only the helper process created by this component is terminated.
- All startup and network operations run away from the foobar2000 UI thread.
- HTTP handlers only perform short health/status work. IPC calls have bounded waits.

## Stage 2 limitations

- No Accent Color provider is implemented.
- No Taskbar Tint / Explorer integration is implemented.
- No crash-recovery journal is implemented yet.
- Automatic helper restart is not implemented yet.
- The HTTP descriptor still requires the future CrayonShell trusted bootstrap to discover and read it.
