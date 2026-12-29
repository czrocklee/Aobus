# Test suites

Run ordinary tests from the repository root with pinned native Bazel after completing
[native setup](../bazel.md#direct-bazel-without-the-portal) (macOS and Windows require a
provisioned SDK, and Windows requires explicit Visual Studio selectors).
For test authoring, layer placement, tags, and helpers, see [testing](../test.md).

## Ordinary selection and focused filters

```bash
bazel test //:tests
bazel test //core/library:library_test --test_filter='TrackStore*'
bazel test //app/uimodel:uimodel_test --test_filter='TrackFieldFormatter*'
bazel test --config=release //:tests
```

`//:tests` is the default test suite ([`BUILD.bazel`](../../../BUILD.bazel) also defines
`//:core_tests`, `//:application_tests`, `//:query_tests`, and `//:tui_tests`):

- **Core tests** cover `//core/async:async_test`, `//core/utility:utility_test`,
  `//core/media:media_test`, `//core/query:query_test`, storage, audio (`//core/audio:audio_test`),
  and device-free platform contracts (`//core/audio:audio_platform_test`):
  PipeWire SDK, ALSA null/fake/refusal, Core Audio, and WASAPI units requiring no live endpoint.
  `//core/library:library_test` runs cases from both `core/library/test/` and `core/lmdb/test/`.
  Keep `//core/library:ao_library_probe` beside the test executable: both components look up
  the child by sibling path. On Linux, `//core/lmdb:lmdb_max_key_cursor_test` and
  `//core/library:dictionary_publication_test` isolate `--wrap` linker interposition from ordinary
  storage and product binaries.
- **Application tests** cover Runtime services, UIModel, localization (`//app/i18n:i18n_test`),
  desktop launch, and the portable WinUI model (`//frontend/windows-winui:winui_test`).
  `//app/runtime:runtime_test` also runs the performance
  report cases and re-enters itself for fatal probes. Runtime media ingestion runs separately
  in `//app/runtime:media_fixture_test`. Linux isolates `--wrap` interposition in
  `//app/runtime:library_import_apply_cancellation_test` ([YAML transfer](../../system/library/yaml-transfer.md))
  and `//app/runtime:scan_directory_spelling_fallback_test`.
- **AppKit tests** run `//frontend/macos-appkit:appkit_editor_test` and
  `//frontend/macos-appkit:appkit_cli_test` headlessly on macOS. The
  [AppKit GUI scenarios](../macos.md#appkit-smoke-scenarios) are opt-in.
- **Frontend and system-media tests** cover `//frontend/cli:cli_test`, `//frontend/tui:tui_test`,
  `//frontend/cli:output_process_test` (JSON initialization receipts, broken pipes,
  POSIX descriptors, file locks and file size limits, and non-UTF-8 paths on Linux), and
  `//frontend/tui:library_startup_test` (real processes, with interactive PTY cases on POSIX).
  `//app/systemmedia:systemmedia_test` runs MPRIS adapter contracts and real-TUI PTY/private-bus
  cases together in one Linux wrapper, normally, under ASan, and under TSan.

Test executables group sources by runtime and link requirements rather than directory
([Decision 0021](../../decision/0021-own-test-executables-by-runtime-needs.md)).
Run the owning target through Bazel and verify which cases the filter selected. Running an
existing binary directly neither rebuilds edited sources nor starts the wrapper's private
Linux fixtures. Catch2 treats an unescaped comma as OR even inside shell quotes. Escape
literal commas with `\,` and exclude `[.manual]` probes from broad filters with `~[.]`:

```bash
filter='FieldCatalog - finds descriptors by canonical name\, alias\, and field'
bazel run //core/query:query_test -- --list-tests "$filter"
bazel test //core/query:query_test --test_filter="$filter" --test_output=all
```

All three `//core/audio` suites look up `//core/audio:ao_audio_fatal_probe` beside the
native test executable. On macOS, `audio_platform_test` also needs the sibling
`//core/audio:ao_coreaudio_output_probe`. Keep `//app/uimodel:ao_track_field_local_time_probe`
beside `//app/uimodel:uimodel_test` on macOS for [time-zone checks](../macos-portability.md#removable-deviations).

Most test binaries fail on an empty filter match (`//core/audio:backend_test` on Windows permits
empty unattended runs because all current Windows cases are `[.manual]` hardware probes; see
[Windows development](../windows.md)). Use `--runs_per_test=20 --nocache_test_results` (plus
`--notest_keep_going` for early stop) when stress-testing deterministic fixes, never as a
substitute for synchronization.

## Complete validation and native prerequisites

The [completion gate](../bazel.md#completion-gate) expands beyond `//:tests`, adding
`//:native_policy` (and Linux `//:native_driver_policy` plus `//:instrumentation_tests`; see
[Bazel guide](../bazel.md)) while building manual harnesses without executing hardware probes:

- **Linux `//frontend/linux-gtk:gtk_test`** declares the `gtk` context so its wrapper starts an owned Xvfb
  display, no-activation session bus, and private audio stack from the
  [pinned Linux fixtures](../bazel.md#direct-bazel-without-the-portal); see
  [GTK process isolation](uimodel-and-gtk.md#process-isolation-and-diagnostics).
- **`//core/audio:backend_test`** owns live daemon/endpoint contracts and link-interposed PipeWire
  admission tests; `[.manual]` hardware probes remain opt-in. Missing repository fixtures fail,
  and only genuinely optional host capabilities may `SKIP()` with a reason (`WARN()`/`SUCCEED()`
  - `return` is forbidden; `AOBUS_REQUIRE_PIPEWIRE=1` makes PipeWire daemon presence mandatory).
- **Desktop GUI probes:** [AppKit GUI smokes](../macos.md#native-desktop-development-slice) run on
  explicit request (macOS Core Audio also requires an active console login session even over SSH),
  and Windows `ao.bat check --desktop-tests` enables
  `//frontend/windows-winui:winui_uia_test` and
  `//frontend/windows-winui:winui_uia_selection_test` on an interactive desktop ([Windows development](../windows.md)).

## Diagnose ALSA output discovery on Linux

To inspect numeric ALSA addresses, admitted persistent device IDs, and udev monitor setup
without opening PCMs or mixers ([audio execution](../../system/playback/audio-execution.md)), run:

```bash
bazel run //tool/audio:alsa_outputs
```

To run the opt-in `[.manual]` stereo channel-observation test (which opens and configures the
hardware PCM without starting playback) against an idle, authorized 48 kHz interleaved-MMAP
stereo FL/FR endpoint (`>= 16` significant bits), pass its verified persistent ID from
`alsa_outputs`:

```bash
export AOBUS_TEST_ALSA_DEVICE_ID='alsa:port:v1:…'
bazel test //core/audio:backend_test \
  --test_filter='AlsaExclusiveBackend - native stereo observations admit matching roles and refuse conflicting roles' \
  --test_env=AOBUS_TEST_ALSA_DEVICE_ID \
  --test_output=all
```

Confirm Catch2 reports passing assertions for that exact case rather than an empty-ID skip.

## Tooling and lint fixtures

[`test/script/BUILD.bazel`](../../../test/script/BUILD.bazel) separates unit tests from live
checkout checks ([dependency governance](../dependency-governance.md)):

```bash
bazel test //test/script:tooling_tests
./ao check repository
bazel test //test/lint:lint_test --nocache_test_results
```

- `//test/script:tooling_tests` runs isolated Python unit tests (wheel-lock parity, `doc_check`
  fixtures, and LLVM diagnostic-filter controls; `CI=true` turns missing optional local tools
  into hard failures). `./ao check docs` and `./ao check format --docs` run without Bazel.
- `./ao check repository` runs Linux `//test/script:standalone_repository_checks` against the
  live checkout with managed completion evidence.
- `//test/lint:lint_test` stays `manual` outside `//:tests` (included in `//:check_tests` during
  completion), validating `POSITIVE`/`NEGATIVE` markers, message assertions, `AobusSourceRoots`
  smokes, and compiler-error canaries across Unix plugin hosts and Windows static
  `AobusClangTidy.exe` ([fixture contract](../lint/checker-development.md#fixture-contract)).

Line coverage uses the dedicated unsharded `./ao measure coverage` route in
[coverage workflow](coverage-workflow.md).

## Sharded Catch2 execution

Bazel and the owning `BUILD.bazel` files control test sharding; each shard runs in its own process (with
separate Xvfb displays and session buses for GTK shards, and per-process ASan memory overhead).
When invoking Catch2 `--shard-count` and zero-based `--shard-index` directly during diagnosis,
pass an identical numeric `--rng-seed` or lexical `--order` to every shard so random per-process
seeds cannot duplicate or drop cases.
