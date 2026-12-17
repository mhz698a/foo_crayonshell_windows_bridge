# Stage 6 — Restoration, recovery and lifecycle

## Native session ownership

The Windows Appearance session remains owned by the Windows Bridge journal, not by the lifetime of the React controller. CrayonShell persists its pending-restore marker before sending the first native apply. It clears that marker only after Bridge confirms a successful restore (including a restore that preserved externally changed values).

## Orderly shutdown

When foobar2000 unloads the Bridge component, its runtime stops the local HTTP service and asks the agent to shut down. The agent restores wallpaper/taskbar state and invokes the unified Accent/Appearance journal restore before acknowledging shutdown.

If Appearance restoration fails, the agent writes an Error Log event containing the shutdown operation and Win32 error. If restoration succeeds but detects external ownership changes, it writes a Warning event explaining that those values were preserved. The durable journal remains the recovery source whenever restoration cannot complete.

## Unexpected IPC loss and helper restart

If the component pipe closes without an orderly Shutdown message, the agent attempts the same Appearance restore before exiting. If the helper process terminates before it can run cleanup, the journal remains durable. A replacement helper loads and reconciles that journal before sending HELLO. The component then checks the explicit RecoveryReady capability before considering the helper healthy; a helper whose journal could not be reconciled is stopped and retried by the supervisor.

When the supervisor restarts a helper while the component is still active, it restores the persisted baseline first; the component then reapplies its last in-memory desired Appearance intent. This preserves the active user rule without adopting the already modified registry state as a new baseline.

## Retry semantics

An active journal now causes the shell notification to be sent on every successful restore/recovery attempt, even if an earlier attempt already wrote all original registry values. This covers the case where registry readback succeeded but notification delivery or journal clearing failed. The journal is cleared only after the current notification attempt succeeds.

Partial registry restoration keeps the journal active. Subsequent recovery restores only the remaining Bridge-owned values. External changes remain untouched.

## Automated coverage

Native tests cover:

- partial registry restore followed by a new engine instance completing recovery;
- registry restoration succeeding while shell notification fails;
- retry notification on the next recovery attempt before journal clearing;
- the existing external-change ownership behavior and exact baseline restoration.

CrayonShell controller/coordinator tests cover retaining the pending marker while Bridge is unavailable, retrying after reconnection and a failed restore attempt, and preserving native session knowledge when the frontend coordinator stops.

## Boundary

A forced process termination or system interruption cannot run synchronous cleanup. Recovery is performed from the durable journal before a later helper instance accepts commands. Shutdown errors are reported to Windows Event Log; the interactive, copyable operation trace belongs to the diagnostics stage.
