# Testing

Aobus tests are behavior contracts written at the lowest layer that proves observable behavior.
Apply these rules to new tests and to tests touched during maintenance;
[deciding what to test and check](test/scope.md) governs whether a test, runtime check, or gate
step belongs in the repository at all.

## Detailed references

| Document                                                                 | Focus                                                                                |
| ------------------------------------------------------------------------ | ------------------------------------------------------------------------------------ |
| [`test/scope.md`](test/scope.md)                                         | Admission rule, trust boundary, runtime checks, and test removal                     |
| [`test/uimodel-and-gtk.md`](test/uimodel-and-gtk.md)                     | UIModel policy tests, GTK adapter/input/layout tests, and Xvfb/session-bus isolation |
| [`test/concurrency-and-sanitizer.md`](test/concurrency-and-sanitizer.md) | `[concurrency]` race matrix, ASan/UBSan/TSan runs, and TSan suppression governance   |
| [`test/test-suite.md`](test/test-suite.md)                               | Bazel test targets, Catch2 filters/sharding, ALSA probes, and tooling/lint suites    |
| [`test/validation-and-review.md`](test/validation-and-review.md)         | Adding test files, change-to-check validation matrix, formatting order, and review   |
| [`test/coverage-workflow.md`](test/coverage-workflow.md)                 | Linux `./ao measure coverage` line-coverage collection and gap analysis              |
| [`test/performance.md`](test/performance.md)                             | Standalone `./ao measure performance` Release/IPO workloads and standing budgets     |

## Layer selection

Place every test at the lowest layer that expresses its contract without duplicating lower-layer
policy above it:

| Layer and path                                   | Owns                                                                                                                                                                                                    |
| ------------------------------------------------ | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `audio` (`core/audio/test/`)                     | Codecs, audio graph primitives, device backends, and platform audio contracts.                                                                                                                          |
| `media` (`core/media/test/`)                     | Container layouts, metadata parsing, payload ranges, and demuxing. Tests of ingestion into a library belong in `app/runtime/test/`.                                                                     |
| `library` (`core/library/test/`)                 | Library record layouts, store operations, admission, and logical writes.                                                                                                                                |
| `lmdb` (`core/lmdb/test/`)                       | Environment, transaction, database, and cursor contracts.                                                                                                                                               |
| `utility` (`core/utility/test/`)                 | Core contracts, compatibility shims, text and file utilities, and YAML primitives.                                                                                                                      |
| `async` (`core/async/test/`)                     | Executor, cancellation, and signal contracts.                                                                                                                                                           |
| `query` (`core/query/test/`)                     | Expression parsing, predicate and format compilation and evaluation, and completion analysis.                                                                                                           |
| `runtime` (`app/runtime/test/`)                  | Service state machines, snapshots/revisions, projections, notifications, workspace/view/playback coordination, library scan/YAML flows, async lifetimes.                                                |
| `uimodel` (`app/uimodel/test/`)                  | Preferred layer for UI behavior (`input state -> view state`): projections, menu/editor/keymap/layout models, field formatting, validation, signals.                                                    |
| `systemmedia`                                    | Frontend-independent OS media adapters and real-TUI MPRIS PTY cases (`app/systemmedia/test/linux/`); other composition tests stay in `tui` or `linux-gtk`.                                              |
| `linux-gtk` (`frontend/linux-gtk/test/`)         | Thin GTK adapter contracts: widget binding, signal/action routing, CSS classes, popover/generation lifecycles, and targeted layout invariants.                                                          |
| `cli` (`frontend/cli/test/`)                     | CLI argument/output contracts.                                                                                                                                                                          |
| `tui` (`frontend/tui/test/`)                     | TUI rendering, input routing, modal editors, and terminal lifecycle.                                                                                                                                    |
| `windows-winui` (`frontend/windows-winui/test/`) | Windows layout dialects, XAML resource projection, shell/startup policy (WinRT-free `//frontend/windows-winui:model` runs on every host in `//frontend/windows-winui:winui_test`), and WinRT contracts. |

Distinguish **controlled-collaborator contracts** (focused unit or store tests using owned temp
directories, builders, or fake backends) from **production-boundary scenarios** (export-to-import
round trips, real codec/demuxer pipelines, CLI-to-Runtime mutations, or subprocess/daemon
protocols).
Judge UIModel and frontend cases by the **direction of the asserted value**: driving the real
Runtime to assert mutated Runtime or persisted library state is a Runtime-crossing contract,
whereas projecting Runtime snapshots into view state, widgets, or frontend-owned config stays a
UIModel or frontend contract.

## Naming, tags, and registration

Name cases as concrete behavior contracts (`"Component - behavior under condition"` or
`"functionName returns result under condition"`):

```cpp
TEST_CASE("NotificationService - unchanged keyed report does not publish an update")

TEST_CASE("PipeWireMonitor - concurrent subscriptions retain distinct registrations",
          "[concurrency]")

TEMPLATE_TEST_CASE("FileTimeConversion - a UTC-scale file clock maps leap seconds onto the Unix scale",
                   "",
                   std::nano,
                   (std::ratio<1, 10'000'000>))
```

Ordinary cases carry **no tag** (`""` in `TEMPLATE_TEST_CASE`, where Catch2 requires a tag
argument). Only two literal markers are permitted:

- `[concurrency]` for cross-thread or cross-process race/quiescence contracts
  ([concurrency and sanitizer validation](test/concurrency-and-sanitizer.md)), selectable via
  `--test_filter='[concurrency]~[.]'`.
- `[.manual]` to hide real-hardware or manual-prerequisite probes from automatic runs.

Catch2 treats unescaped commas in `--test_filter` as OR separators even inside shell quotes;
escape literal commas in test names as `\,`.

`./ao check lint` and `test_audit` scan all `.cpp`, `.mm`, `.h`, `.hpp`, and `.def` files under
[recognized test directories](linting.md#scope-behavior) (excluding `test/lint/fixture/`):

- Only `TEST_CASE` and `TEMPLATE_TEST_CASE` with string-literal name/tag arguments are allowed;
  other Catch2 registration macros, macro/concatenated strings, comments inside the macro head,
  or backslash-newline splices inside an invocation fail the audit.
- Registrations must live in lowercase `*Test.cpp`, `*Test.mm`, or `*Benchmark.cpp` files — never
  in headers, include fragments, uppercase `.CPP` extensions, or `*Support.cpp` files — and
  `//:native_policy` verifies every compatible registration file belongs to an executed `cc_test`
  or reachable `cc_binary` ([adding new files](test/validation-and-review.md#adding-new-files)).

## Structure and assertion quality

Follow Arrange–Act–Assert, acting once unless repeated calls or idempotence is the contract.
Include `<catch2/catch_test_macros.hpp>`, place tests in neighboring namespaces (`ao::<module>::test`),
and separate top-level `TEST_CASE` and `SECTION` blocks with blank lines:

- **`SECTION` vs `TEST_CASE`:** keep `SECTION`s when variants share one arrange over the same
  constructed subject; split into separate `TEST_CASE`s when contracts are independent, arrange
  steps diverge, or a `REQUIRE` failure/crash in one scenario would obscure others.
- **`REQUIRE` vs `CHECK`:** use `REQUIRE` for preconditions whose failure makes subsequent lines
  unsafe or meaningless (`REQUIRE(optView)` before `optView->...`, `REQUIRE(!res)` before
  `res.error()`, `REQUIRE(ids.size() == 3)` before indexing, or `REQUIRE_THROWS_AS` when
  exception type matters), and `CHECK` for independent postcondition fields.
- **Concrete postconditions and literal oracles:** read back mutations through public readers,
  assert callback payloads/order/non-emission rather than `called == true`, and pin literal
  expected outputs rather than recomputing expectations with production comparators:

```cpp
auto fixture = TrackStoreFixture{};
auto const id = fixture.createTrack({.title = "Before", .year = 2024});

fixture.updateTrack(id, {.title = "After", .year = 2025});

auto const optView = fixture.findTrack(id);
REQUIRE(optView);
CHECK(optView->metadata().title() == "After");
CHECK(optView->metadata().year() == 2025);
```

## Fixtures, helpers, and FakeIt

Integrate bug reproducers beside related behavior cases rather than creating standalone
`RegressionTest.cpp` files.
Reuse narrow `*TestSupport.h` headers ([naming conventions](naming-convention.md)) in the owning
layer (`testing/TestFixtureSupport.h`, `core/async/testing/`, `core/audio/testing/`,
`core/library/testing/`, `core/lmdb/testing/`, `core/media/testing/`, `app/runtime/test/`,
`app/runtime/testing/`, `app/uimodel/testing/`, `frontend/linux-gtk/test/`) before
adding helpers, keep concrete fixture setup/I/O/event-driving implementations in paired `.cpp`
files per [coding style](coding-style.md#formatting-and-source-layout), and use non-trivial
fixture defaults (`rating = 5`, `"Before"` -> `"After"`) rather than all-zero/empty placeholders.
Helpers must never silently rewrite domain identity: strict `addTrack()` preserves the caller's
URI to expose duplicate-URI conflicts, whereas `addTrackWithUniqueFixtureUri()` explicitly opts
into unique URI allocation.

Restrict [FakeIt](https://github.com/eranpeer/FakeIt) mocks and hand-written fakes to
architectural boundaries (audio backends/providers, external service interfaces, callback
sources, clocks/executors, platform seams, and UI action resolvers). Use real value objects,
builders, parsers, stores, and models everywhere else, and verify mock call counts only when the
boundary call itself (`stop()`, provider creation, subscription cleanup) is the contract.

Follow repository filesystem and subprocess-probe conventions:

- Use `ao::test::TempDir` for temporary files and LMDB directories, opening libraries with
  `flushCommits = false` / `rt::LibraryDurability::Unflushed` by default to avoid per-commit
  fsync overhead on Windows and macOS (use `rt::LibraryDurability::Durable` only when testing
  durability or disk allocation).
- Use `ao::test::LmdbProbeScratch` when handing an LMDB path to a child death probe that may exit
  with the environment open so Darwin POSIX semaphores are reclaimed before directory removal
  ([macOS portability](macos-portability.md)), closing all other owners first.
- Child probe entry points must call `ao::test::reportProbeChildStarted()` first (starting POSIX
  scenario timeouts after macOS launch-policy holds) and `ao::test::suppressProbeChildCrashDump()`
  before intentional aborts (preventing host `systemd-coredump` noise).
- Close all live LMDB owners before calling `lmdb::test::readExistingIntegerKeyRecord`, open
  files in `std::ios::binary` when comparing exact bytes on Windows, and restore altered file
  permissions via RAII.

### Testability seams

Tests observe public behavior rather than bypassing encapsulation (`*TestAccess` classes are
banned). When behavior is difficult to observe, prefer in order:

1. Extract pure policy into a lower-layer model or free function testable directly.
2. Add a genuine public observation point when the state belongs to the component/service contract.
3. Inject collaborators, callbacks, clocks, or executors through production constructors.
4. Build narrow `*TestSupport` helpers around public APIs.
5. Revisit the component's design before proposing an exceptional seam.

`script/ao/portal/guardrails.py` enforces this closed inventory of low-level seams; adding
another requires updating this table, its owning `system/` contract, and a positive/negative
guardrail test in the same change:

| Seam                                                  | Permitted evidence                                                                                     | Enforced boundary                                                                                                                         |
| ----------------------------------------------------- | ------------------------------------------------------------------------------------------------------ | ----------------------------------------------------------------------------------------------------------------------------------------- |
| `library::detail::PhysicalStoreAccess`                | Malformed record bytes, isolated Store state, and capture/finish ordering on prevalidated Track data.  | Source-private header; forbidden across production roots outside `core/library/src/PhysicalStoreAccess.h`.                                |
| `WriteTransaction::Options::optInjectedCommitFailure` | Rollback and publication behavior on native commit failures that cannot be induced portably.           | Data-only field; forbidden in production roots outside `WriteTransaction`, invoking no callbacks under locks.                             |
| `library::detail::OpenValidationMetrics`              | Exact named-DBI-open and row/manifest read counts proving linear open-validation scaling.              | Source-private counters; only `MusicLibrary` may record/reset, forbidden in other production roots.                                       |
| `lmdb::detail::ReadFaultInjection`                    | Admission, live-read, and writer-read fault handling without corrupting a mapped LMDB environment.     | Source-private, single-use, same-thread scope asserting consumption on teardown; forbidden in production outside `core/lmdb/src/detail/`. |
| `lmdb::detail::DatabaseOpenAdmissionProbe`            | Deterministic observation that a second writer reached the contended DBI-open gate after native begin. | Source-private, same-thread observer that never alters gate behavior; forbidden outside `Transaction.cpp`.                                |
| `gtk::layout::detail::TrackFieldGridOperationProbe`   | Admitted-to-terminal field-grid metadata workflow settlement before negative GTK assertions.           | Source-private GTK-executor observer; forbidden in production outside `TrackFieldGridComponent.cpp`, never scheduling/mutating.           |

## Deterministic async and Runtime tests

Drive async and coroutine tests deterministically without `sleep_for`, `yield` loops, or
wall-clock timing proofs:

- **`InlineExecutor`:** strictly for synchronous, single-thread tests (`defer()` runs
  inline/reentrantly and throws on foreign-thread submission). Never pass `InlineExecutor` as a
  Runtime callback executor when workers, timers, or audio threads post back — use
  `QueuedExecutor` and drain from the owner thread before calling `TaskFuture::get()`.
- **`ManualExecutor` and `QueuedExecutor`:** accept cross-thread producer submissions while
  confining `tryRunOne()`, `runUntilIdle()`, and `tryDrainUntil()` to the construction thread
  (raising Windows timer resolution via `requestMillisecondTimerResolution()` for 1 ms
  empty-queue rechecks).
- **Production `LoopExecutor`:** drive in tests via centralized `tryRunLoopUntil()` rather than
  local spin loops. Use `AppRuntimeTestSupport::makeStateOnlyRuntime()` or
  `RuntimeLibraryTestSupport::makeStateOnlyLibraryChanges()` only when no async work starts.
- **Cancellation factories:** `spawnCancellable()` (`TaskHandle`) and `spawnWithLifetime()`
  (`LifetimeScope`) take task factories receiving `std::stop_token`; thread that token through
  executor hops, timers, and workers, and assert that cancelled tasks neither complete, emit
  spurious user errors, nor run queued callbacks after scope teardown:

```cpp
runtime.spawnWithLifetime(
  scope,
  [&runtime](std::stop_token stopToken) { return task(&runtime, stopToken); });
REQUIRE(executor.tryWaitUntilQueued());

scope.cancelAll();
REQUIRE(executor.tryRunOne());

CHECK_FALSE(completed.load());
```

- **Library-owning fixture teardown:** `LibraryCommandsFixture` and `WriteLaneFixture` (using a
  two-worker pool) close write/publication admission while workers finish admitted commands, then
  stop and join Runtime before destroying `MusicLibrary` and `LibraryChanges` (including during
  assertion unwinding).
- **Callbacks and subscriptions:** store returned subscription handles in named locals so they
  stay connected, and **never invoke Catch2 `REQUIRE`, `CHECK`, or `FAIL` inside a callback
  delivered through a fatal-owning boundary** (Catch2 assertion exceptions trigger `AO_FATAL`).
  Record payloads into a local vector and assert after delivery returns:

```cpp
auto received = std::vector<NotificationFeedUpdate>{};
auto sub = service.onFeedUpdated([&](auto const& update) { received.push_back(update); });

service.post(NotificationSeverity::Warning, "Device unavailable", NotificationLifetime::history());

REQUIRE(received.size() == 1);
CHECK(received[0].mutationKind == NotificationFeedMutationKind::Posted);
```

## Bazel support tests

Keep Python tests in `test/script/` focused on representative fixtures and real
selection/validation logic rather than mirroring `BUILD.bazel` target/source lists in expected
literals.
Fake external subprocess/filesystem I/O at the boundary with command-discriminating fakes,
leaving actual C++ compilation, linking, and runtime verification to native Bazel build/test
gates.
