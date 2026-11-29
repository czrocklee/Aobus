---
id: development.test.test-suite
---

# Test suites

Use pinned native Bazel from the repository root for ordinary tests. Follow
[native setup](../bazel.md#direct-bazel-without-the-portal) first; macOS and
Windows require a provisioned SDK, and Windows requires explicit Visual Studio
selectors. For authoring, placement, tags, and helpers, see [testing policy](../test.md).

## Ordinary selection and focused tests

```bash
bazel test //:tests
bazel test //test:library_test --test_filter='TrackStore*'
bazel test //test:uimodel_test --test_filter='Component - behavior*'
bazel test --config=release //:tests
```

`//:tests` is the default ordinary selection. [The root BUILD](../../../BUILD.bazel)
owns its membership and convenience suites such as `//:core_tests`,
`//:application_tests`, `//:query_tests`, and `//:tui_tests`. Platform
compatibility belongs to the member executables; an aggregate does not make a
foreign-platform test available.

- Core tests cover async, audio, library/LMDB, media, query, utility, and
  device-free native-platform contracts. These include portable decoder/graph
  cases and the PipeWire SDK, ALSA null/fake/refusal, Core Audio, and WASAPI
  cases that require no live endpoint or service. Linux also runs
  `//test:dictionary_publication_test` separately so its native commit and reader
  probes are never linked into ordinary storage tests or product binaries.
- Application tests cover runtime services and playback, UIModel, catalogs,
  desktop support, the portable WinUI model, performance reporting, media
  fixtures, and runtime fatal-probe scenarios. On Linux:
  - `//test:library_import_apply_cancellation_test` intercepts `mdb_txn_begin`
    for prepared binding reads and `mdb_drop` during Restore to exercise
    [cancellation](../../system/library/yaml-transfer.md#test-map).
    The interceptions are linked only into this test executable.
  - `//test:scan_directory_spelling_fallback_test` exercises scan planning and
    apply with a simulated case-insensitive parent lookup and unavailable file ID.
    Its `lstat` wrapper is linked only into that test; it does not exercise a Windows filesystem driver.
- On macOS, `//test:appkit_editor_test` runs the real AppKit editor model with a
  controlled executor. It checks that shutdown preserves a committed Properties
  edit when publication is withheld, without reporting editor completion. It
  needs neither a GUI session nor an audio endpoint; it does not replace the
  [AppKit authoring smoke](../macos.md#appkit-smoke-scenarios).
- CLI and TUI tests own their frontend contracts.
- Linux `//test:systemmedia_test` owns shared MPRIS adapter contracts and real-TUI
  process cases on owned PTYs/private buses. It is available when system media
  is enabled; real-TUI composition is covered normally and under ASan, not TSan.

Executables own cases by runtime and link needs, not directory; see
[Decision 0021](../../decision/0021-own-test-executables-by-runtime-needs.md).
Use a single owning executable for a focused Catch2 filter. Most binaries fail
when no case matches; the [Windows backend](../windows.md#native-tests-and-sanitizers)
permits empty selections. Catch2 receives Bazel's `--test_filter` through
`TESTBRIDGE_TEST_ONLY` and its native test setup.

An unescaped comma separates alternative Catch2 filters; shell quotes alone
do not make it literal. Escape commas within a case name:

```bash
bazel test //test:query_test \
  --test_filter='FieldCatalog - finds descriptors by canonical name\, alias\, and field' \
  --test_arg=--list-tests --test_output=all
```

Use name globs for a family of cases. Explicitly exclude hidden probes with
`~[.]` when a filter would otherwise select them. To run retained concurrency
cases in an owning binary, use `--test_filter='[concurrency]~[.]'`; use
`bazel test --config=tsan //:tsan_tests` for the broader instrumented suite.

Bazel owns scheduling, output, result caching, and repetition. For example,
`--runs_per_test=20 --nocache_test_results` requests 20 fresh runs of each
selected test. By default, a test failure does not stop the remaining runs;
`--notest_keep_going` requests an early stop instead. Repetition is a stress
aid, not a substitute for deterministic synchronization. `--test_arg`
passes native Catch2 options. Running a previously built executable directly
is diagnosis only: the current checkout does not establish that binary's
source provenance or prepared runtime.

## Complete validation and native prerequisites

The [completion gate](../bazel.md#completion-gate) selects more suites than
`//:tests` and builds additional products and harnesses without running them.

Explicit native targets retain native prerequisites:

- Linux `//test:gtk_test` declares the `gtk` context; the declared
  context-specific wrapper starts only the fixtures that context requests —
  here the owned headless display, private no-activation session bus, GTK
  environment profile and private audio stack. An explicit label therefore
  uses the [pinned Linux fixture inputs and SDK](../bazel.md#direct-bazel-without-the-portal),
  not a hand-started display or session bus. Never set ownership markers on personal desktop endpoints. See
  [GTK process isolation](uimodel-and-gtk.md#process-isolation-and-diagnostics).
- `//test:backend_test` owns live endpoint/service contracts and PipeWire
  admission cases with five link-interposed stream calls. Hardware and
  channel-map probes marked `[.manual]` stay opt-in. A build does not authorize
  physical playback. Windows currently has only hidden cases and permits an
  empty unattended selection; choose an exact case only after preparing its
  hardware prerequisites.
- [AppKit GUI scenarios](../macos.md#appkit-smoke-scenarios) and most WinUI GUI probes run only on explicit request. On Windows, `check --desktop-tests` runs the [UI Automation probe](../windows.md#ui-automation-naming-gate), which requires an authenticated interactive console. Building a GUI harness does not prove it ran, and none of these probes establishes physical input or audible output.

`//:instrumentation_tests` is the Linux-only graph suite for the sanitizer
compile/link canaries and coverage analysis; it never executes a sanitizer suite
or produces a coverage report
([native instrumentation tests](../bazel.md#native-instrumentation-tests)).
`//:native_policy` runs the folded native-policy audit on every native host, and
the Linux-only `//:native_driver_policy` runs the representative compiler `-###`
diagnostic ([in-graph native policy](../bazel.md#in-graph-native-policy)).

Missing or malformed repository fixtures fail. Only a genuinely optional host
capability may `SKIP()` with a reason; `WARN()` or `SUCCEED()` followed by
`return` is not a skip. The backend PipeWire daemon case skips without a
reachable daemon unless `AOBUS_REQUIRE_PIPEWIRE=1` requires it. Completion
uses private PipeWire/WirePlumber services and null sinks, not host audio.
The device-free cases remain in Core.

On macOS, Core Audio coverage requires a logged-in console user even over SSH.
The portal neither creates a login nor changes power policy; CI checks that
prerequisite. Native macOS does not claim exact Homebrew Python patch parity.

## Diagnose ALSA output discovery on Linux

From a checkout prepared for [native Bazel](../bazel.md#direct-bazel-without-the-portal), run:

```bash
bazel run //tool/audio:alsa_outputs
```

This metadata-only diagnostic prints current numeric ALSA locations and their admitted persistent ids or reasons for omission. If no address is visible, the diagnostic cannot distinguish an absent device from one it cannot access. It does not open a physical PCM or mixer or change settings. A listed id does not prove playback will open or produce sound. See [ALSA endpoint identity](../../system/playback/audio-execution.md#alsa-endpoint-identity-and-channel-admission) for the admission rules.

The command also attempts to set up its own udev sound monitor and reports success or the failing setup stage. It does not test event delivery or inspect the running application’s monitor.

The separate [manual ALSA channel-observation test](../../../test/audio/backend/AlsaChannelObservationTest.cpp) opens and configures a physical PCM but does not start playback. Run it only on a device you are authorized to use. Confirm independently that the intended endpoint is idle, supports exact 48 kHz stereo with interleaved MMAP access and a lossless PCM format with at least 16 significant bits, and reports unflagged FL/FR in that order. Match the endpoint to the diagnostic’s output and copy its admitted persistent id, not the numeric address or the first id in the list. The diagnostic does not verify these hardware prerequisites.

Replace `alsa:port:v1:…` below with that verified id. Exporting it makes it available to Bazel, but the export alone does not pass it to the test. The bare `--test_env` option forwards the exported value through the native test wrapper. Run on the Linux host with access to the endpoint, and let Bazel start the private audio fixtures.

```bash
export AOBUS_TEST_ALSA_DEVICE_ID='alsa:port:v1:…'
bazel test //test:backend_test \
  --test_filter='AlsaExclusiveBackend - native stereo observations admit matching roles and refuse conflicting roles' \
  --test_env=AOBUS_TEST_ALSA_DEVICE_ID \
  --test_output=all
```

The `external` test target executes afresh even when the filter and id are unchanged; build outputs may still be cached. Check the Catch2 output for passing assertions from this exact case, not just Bazel's target result. A missing or empty id skips the case and does not count as a hardware pass.

## Tooling and lint fixtures

[The tooling BUILD](../../../test/script/BUILD.bazel) declares one `py_test`
per unit module, separate from live repository checks. Run the standalone
unit suite in the ready pinned environment:

```bash
bazel test //test/script:tooling_tests
```

On Linux, `bazel test --keep_going //test/script:standalone_repository_checks`
selects the independent repository checks. Use `./ao check repository` to run that
suite with managed [completion evidence](../bazel.md#completion-gate).

Tests with only declared inputs can reuse cached results. Host-backed units
and live checks resolve the declared `VERSION.txt` anchor and re-execute
from the physical checkout under the installed native `py_runtime`; their
`local` and `external` tags keep them unsandboxed and force fresh results.
Declaring tools does not change this live-checkout boundary. See the
[macOS guide](../macos.md) for host-compatible tooling selection.

The BUILD file owns each check's tool selection. The [tooling dependency
contract](../dependency-governance.md#repository-tooling) explains wheel
fetches, ready host tools and why live checks still run locally. The tooling
suite checks that the generated pip locks match the catalog and exercises the
document checker with isolated fixtures. `ao check docs` and
`ao check format --docs` remain standalone checks and do not require Bazel.

Tooling's real LLVM diagnostic-filter controls supplement, not replace, the
custom-checker fixtures. Prepare the Windows LLVM SDK explicitly with
`ao.bat setup deps` or `ao.bat setup llvm-sdk`. Missing optional local tools
may skip controls outside CI; under `CI=true`, missing required tools fail.
Configured-tool and version failures never become skips. POSIX controls require
the native LLVM compiler and checker to report the same release version.

Run the lint fixture gate explicitly with:

```bash
bazel test //test/lint:lint_test --nocache_test_results
```

It stays outside `//:tests` and is tagged `manual`, but `//:check_tests` lists
it, so completion's wildcard test expansion runs it in either lint mode. The
whole-graph lint test also consumes the checker verification action. Fresh test-result assertions
check the native fixture producer's completed report. That producer checks
`POSITIVE`/`NEGATIVE` markers, optional message assertions, source-policy smokes,
and compiler-error canaries. Clang parses original fixtures; compiler
errors fail without a second syntax-only pass or a GCC compatibility gate.
Producer actions and their reports can be cached; `--nocache_test_results`
does not force that producer to execute anew.

Windows uses the static `AobusClangTidy.exe` host against the provisioned LLVM
SDK, explicit clang-cl arguments, and the selected Visual Studio `INCLUDE`
list, not product PCH flags, ambient `CXX`, or `g++`. Empty include-list entries
are ignored; unused nonexistent entries do not invalidate remaining providers,
but missing required headers fail. Objective-C++ fixtures are explicitly
platform-incompatible on Windows, not counted as tested. Unix uses the governed
plugin/host. On macOS the fixture rule supplies the declared shim header
alongside the SDK and deployment settings; native lint reports replay the
translation unit's compile context. Fixture implementation lives
in `script/ao/graph/lint_test.py` and `script/ao/graph/bazel_lint_fixture.py`.
See [fixture authoring](../lint/checker-development.md#fixture-contract).

Coverage remains the separate project-specific `ao measure coverage` route, with its
own suite selection and unsharded counter collection; see [coverage workflow](coverage-workflow.md).

## Sharded Catch2 execution

Native Bazel and the declared test graph own sharding; there is no project
shard-count environment override or automatic wrapper tally/rerun command.
A Catch2 shard is a complete process with its own fixtures and memory usage;
ASan processes can be expensive, so select concurrency for the host's memory.
Any explicitly prepared GTK shards need separate owned Xvfb displays and
private buses. Sharing one display can let assertions outrun popup X round trips.

When using Catch2's `--shard-count` and zero-based `--shard-index`, all shards
must receive the same numeric `--rng-seed`, or use a shared lexical ordering.
Random ordering with per-process seeds duplicates some cases and omits others
while appearing to partition the suite. Preserve the exact filter, ordering,
seed, index, environment, and binary identity when reproducing a shard.
Do not replay retired display/bus addresses or omit fatal sanitizer settings.
Use `ao check` to recreate managed services; raw reruns are caller-owned and
are not managed completion evidence.
