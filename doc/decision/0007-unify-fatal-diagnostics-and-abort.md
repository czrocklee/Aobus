# Decision 0007: unify fatal diagnostics and abort

Aobus routes all non-recoverable contract and post-commit infrastructure failures through one Core-owned fatal facility that records bounded diagnostics and terminates via `std::abort()`.

## Context

Non-recoverable programmer and infrastructure faults previously mixed GSL checks, `NDEBUG`-sensitive C assertions, general exceptions, direct `std::terminate()` or `std::abort()` calls, and frontend-local helpers.
Identical invariant breaches produced inconsistent diagnostics across Debug and Release builds, and exception-based failure paths risked being caught by generic leaf handlers that left the process running over corrupt in-memory state.

## Decision

One Core fatal facility owns caller preconditions, callee postconditions, internal invariants, realtime invariants, and unconditional fatal infrastructure faults, ending every category in `std::abort()` across all build configurations.
Core always emits a self-contained emergency marker independent of application logging; after logger startup, the application may register one process-wide, bounded, non-throwing diagnostic sink that is unregistered only after fatal producers quiesce and before logger destruction.

Ordinary fatal entries emit the emergency marker, format bounded source/message context, and invoke the optional application sink without allowing formatting or sink errors to block termination.
The realtime audio entry accepts static text only, performs no dynamic formatting, and never calls the application sink.
Fatal behavior is verified exclusively in fresh subprocess death tests rather than through test-only exception hooks.

## Alternatives considered

- **Retain raw GSL checks, C assertions, and direct `abort`/`terminate` calls:** leaves C assertions disabled under `NDEBUG` and scatters diagnostic formatting and reentrancy rules across call sites.
- **Throw a fatal exception to application leaves:** permits broad `catch` blocks to swallow broken invariants and continue executing against untrustworthy state.
- **Place the fatal facility in the application runtime:** violates layer dependencies because Core libraries and realtime audio callbacks cannot depend upward on application logging.
- **Substitute a throwing hook in unit tests:** exercises stack unwinding that production never performs and fails to verify emergency output or sanitizer exit handling.

## Consequences

- Fatal contract and infrastructure checks never return, unwind the stack, or attempt in-process recovery, while recoverable I/O, input, and state-conflict paths remain typed `Result` values.
- Emergency diagnostics work before logger initialization and after sink teardown, while application-log persistence at process death remains best effort.
- Realtime invariant checks trade dynamic diagnostic context for lock- and allocation-free safety, and death tests pay subprocess launch overhead.

## Related documents

- [Failure and reporting](../system/failure-and-reporting.md)
- [Execution](../system/execution.md)
- [Coding style](../development/coding-style.md)
