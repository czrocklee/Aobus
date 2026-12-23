# Concurrency and sanitizer validation

Use this guide when reviewing or testing cross-thread state, executor affinity, cancellation races, in-flight teardown, or ASan/UBSan/TSan diagnostics.
Synchronization rules live in [coding style](../coding-style.md#threading-and-callbacks); Catch2 naming, tags, and deterministic executors live in [testing](../test.md); Bazel suite execution lives in [test suites](test-suite.md).

## Review model and race matrix

For every shared object or async callback, trace outward calls, suspension points, and teardown in order: identify the lifetime owner, the thread/executor permitted to touch state, the lock or atomic protecting cross-thread access, the post-suspension cancellation check, and the drain/join step proving producers and queued callbacks have quiesced.

Cover every applicable boundary deterministically using controlled executors, barriers, latches, and captured callbacks (never wall-clock sleeps as proof):

| Boundary                              | Required observation                                                                                                                 |
| ------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------ |
| Cancel before start                   | Task body and side effects never execute.                                                                                            |
| Cancel while suspended                | Work exits cleanly without completing or surfacing a spurious error.                                                                 |
| Completion races with cancel          | Exactly one terminal path wins.                                                                                                      |
| Callback queued, then owner destroyed | Queued callback becomes a safe no-op.                                                                                                |
| Callback requests owner teardown      | Teardown defers until callback unwinds, except under an explicit shared-state quiescence contract (such as `BackendProvider` below). |
| Shutdown with active work             | Producers stop and callbacks quiesce before borrowed state is destroyed.                                                             |
| Repeated cancellation                 | Cancellation and shutdown remain idempotent.                                                                                         |
| Executor hop / multiple workers       | Callbacks land on their documented executor, and invariants hold across `> 1` worker threads.                                        |
| Timer-like reschedule / expiry        | Expiry winning, cancel winning, simultaneous collision, and stale generation tokens all behave deterministically.                    |

For the documented [`BackendProvider` callback-origin shutdown exception](../../system/playback/audio-execution.md), verify that destroying the facade from a provider callback hands off quiescence to independently retained `State` without self-deadlocking, while external shutdown callers still wait on that same completion boundary (this never relaxes deferred teardown on `Player`, `Engine`, or GTK owners).

### When to apply `[concurrency]`

Tag a case `[concurrency]` only when an asserted section exercises a boundary that crosses threads or processes in production (cross-thread callers, worker/audio/monitor thread hops back to an executor, or multi-process lock contention), even if the test drives the interleaving deterministically from one thread.
Single-thread turn-ordering contracts (deferred main-loop/executor callbacks, idle/timer turns, or stale handles on one owner thread), GIO internal threads invisible to Aobus callbacks, and simple coroutines take **no tag**. Always filter concurrency cases with `--test_filter='[concurrency]~[.]'` so `[.manual]` hardware probes stay excluded.

## Validation

For C++ concurrency-sensitive changes, run the affected cases (`--test_filter='[concurrency]~[.]'`) and then execute their owning test targets under TSan with `--nocache_test_results` on affected supported hosts alongside [completion validation](validation-and-review.md#validation).

## Sanitizer findings

Reproduce and verify memory-safety or race fixes with fresh uncached runs on the owning target (or `//:asan_tests` / `//:tsan_tests` when spanning suites):

```bash
bazel test --config=asan --nocache_test_results //core/utility:utility_test
bazel test --config=tsan --nocache_test_results //core/async:async_test
```

Select profiles via `--config=asan` or `--config=tsan` (for example `bazel build -c dbg --config=asan //:asan_tests`; `-c asan` is invalid, `./ao check contracts --config asan|tsan` checks compile flags only via `SanitizerProfile.cpp`, and `./ao check lint` does not accept sanitizer configs). Sanitizer runs supplement rather than replace the [completion gate](../bazel.md#completion-gate) ([Bazel guide](../bazel.md)):

- **Linux and macOS:** `--config=asan` combines ASan + UBSan with `halt_on_error=1` and UBSan stack traces.
- **Windows:** `--config=asan` enables MSVC ASan on Aobus translation units (disabling STL container annotations across uninstrumented vcpkg binaries; UBSan and `--config=tsan` are unavailable on MSVC, and coroutine frames have partial coverage).
- **Linux TSan suppressions ([`test/sanitizer/tsan.supp`](../../../test/sanitizer/tsan.supp)) and invisible synchronization:** Nix GTK dependencies are uninstrumented, so `tsan.supp` marks reviewed foreign UI libraries opaque with `called_from_lib` rules while keeping Aobus code and callbacks entered from those libraries instrumented.
  The Linux system-media test also passes a copy of the suppression file to the real TUI subprocess through `TSAN_OPTIONS`.
  Before adding any `called_from_lib` rule, reproduce the narrowest case, compare against clean `main` in a separate build tree, prove the race frames belong to an uninstrumented third-party library (never an Aobus binary, `libc`, `libpthread`, `libstdc++`, or `libtsan`), and verify the focused case, `//frontend/linux-gtk:gtk_test`, and `//:tsan_tests` under `--config=tsan --nocache_test_results`. Never add a suppression for synchronization hidden inside an uninstrumented runtime library (such as out-of-line `std::latch::wait()` in `libstdc++`): annotate the exact synchronization edge with `__tsan_release` and `__tsan_acquire` in TSan builds only (as `runChunks` does in [`Runtime.cpp`](../../../core/async/src/Runtime.cpp)) alongside a case that reproduces the report without the annotation, without ordering accesses left unordered by real synchronization.
