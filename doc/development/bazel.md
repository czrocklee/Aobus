# Bazel build system

Bazel 9.2 (`.bazelversion`) owns all native product, tool, lint-report, and test
builds across Linux, macOS, and Windows. Nix (`shell.nix`) and vcpkg
(`config/vcpkg/`) govern third-party C++ packages, while `MODULE.bazel` fetches
build rules only. Use [build and run](build.md) for the `./ao` (`ao.bat`)
command surface and managed build trees; this page defines direct Bazel
prerequisites, toolchain and sanitizer profiles, the completion gate, and native
lint and compile-contract checks.

## Direct Bazel without the portal

Run bare `bazel build`, `bazel test`, and `bazel run` from the repository root
with Bazel 9.2 (`.bazelversion`, `script/ao/bazel-toolchain.json`) and a JVM.
Bare Bazel never auto-installs Bazel, a JDK, Python, or native SDKs
(`AOBUS_BAZEL` overrides the executable path for diagnostics while still
requiring the pinned version).

```bash
bazel build --jobs=8 //frontend/cli:aobus //frontend/tui:aobus-tui
bazel run //frontend/tui:aobus-tui -- --help
bazel test --jobs=8 //:tests
bazel build --config=release --jobs=8 //frontend/cli:aobus //frontend/tui:aobus-tui
```

### Linux Nix environment and private test fixtures

Linux bare Bazel needs `nix-shell` on `PATH` and requires neither a pre-entered
Nix shell nor a generated launch rc. `.bazelrc` clears ambient compiler, linker,
and Nix environment variables, and `@aobus_environment` enters
`nix-shell --pure` itself (reusing the fetched environment across warm runs
until watched `shell.nix` or pin inputs change).

`@aobus_native_tools` resolves private test-fixture binaries (`dbus-daemon`,
`pipewire`, `wireplumber`, `pw-cli`, and `Xvfb`) from the pinned Nix SDK:

- Context-bearing targets (`//core/audio:backend_test`, `//frontend/linux-gtk:gtk_test`,
  `//app/systemmedia:systemmedia_test`) launch isolated buses and PipeWire
  daemons per test or shard. GTK also starts a headless Xvfb display. Never
  attach a personal desktop session or hand-started daemon.
- Fixture binaries load plugins and shared libraries from `/nix/store` at
  runtime even when build outputs come from a cache.
- The `rules_python` test wrapper starts via `#!/usr/bin/env python3`. Keep
  `python3` on the **test process's** `PATH` when using a standalone Bazel
  binary on NixOS or passing `--test_env=PATH=…`.

### macOS and Windows SDK and compiler prerequisites

Complete [macOS host setup](macos.md#host-setup) or
[Windows prerequisites](windows.md#prerequisites), then run `./ao setup bazel`
and `./ao setup deps` (`ao.bat` on Windows). Bare Bazel is not placed on `PATH`
automatically; invoke the binary printed by `setup bazel` or a Bazelisk pinned
to `.bazelversion`.

1. **Select the provisioned vcpkg triplet:** Set `AOBUS_BAZEL_VCPKG_PREFIX` in
   the environment or a local `--repo_env` to the installed target-triplet
   directory (`x64-aobus-osx` or `arm64-aobus-osx` on macOS, `x64-windows` on
   Windows). The prefix must contain host tools and both Debug and Release
   libraries; invalid prefixes fail without fallback.
2. **Initialize MSVC and selectors on Windows:** Start from an initialized x64
   Visual Studio Build Tools shell and export all three matching `rules_cc`
   selectors before invoking Bazel:

   ```powershell
   $env:BAZEL_VC = Join-Path $env:VSINSTALLDIR 'VC'
   $env:BAZEL_VC_FULL_VERSION = $env:VCToolsVersion.TrimEnd('\', '/')
   $env:BAZEL_WINSDK_FULL_VERSION = $env:WindowsSDKVersion.TrimEnd('\', '/')
   ```

3. **Provide Bash on Windows:** Place Git for Windows `usr\bin` on `PATH` or set
   `$env:BAZEL_SH` to the full path of `bash.exe` in the client shell
   (`--repo_env=BAZEL_SH=…` alone does not configure the client's strict action
   environment).
4. **Prepare host check tools when running `//test/script:*`:** Run
   `setup prettier` for `format_docs`, plus `setup buildifier` and (on Windows)
   `setup llvm-sdk` for `format_sources` and `bazel_lint`. Pass any custom
   `AOBUS_STATE_ROOT` in the invoking environment or `--repo_env`, never
   `--test_env`.

After changing Xcode, Visual Studio, or SDK installations, refresh configured
repositories. `bazel fetch --force --configure` works on Linux and macOS;
**never** run untargeted `bazel fetch --force --configure` on Windows because it
evaluates the Unix compiler repository probe and fails.

To run bare Bazel against a portal-prepared tree from the same checkout, pass
`--bazelrc=<tree>/configuration/aobus.bazelrc`. Filter Catch2 cases on the
owning test binary (never on a `test_suite` aggregate) with
`--test_filter=<spec>` ([test suites](test/test-suite.md)).

### Shared local action cache

`.bazelrc` configures one per-user **50 GiB** disk cache
(`--experimental_disk_cache_gc_max_size=50G`, LRU-trimmed after five minutes of
server idle) shared across checkouts, bare Bazel, and `./ao`:

| Host    | Default disk cache                   |
| ------- | ------------------------------------ |
| Linux   | `~/.cache/Aobus/cache/bazel`         |
| macOS   | `~/Library/Caches/Aobus/cache/bazel` |
| Windows | `~/AppData/Local/Aobus/cache/bazel`  |

Bazel expands `~/` via the JVM's `user.home`; redirecting shell `HOME`,
`XDG_CACHE_HOME`, `LOCALAPPDATA`, or `AOBUS_STATE_ROOT` does not relocate this
cache. To move it to another local disk, set `AOBUS_BAZEL_DISK_CACHE` to a
printable absolute local path for `./ao` and pass `--disk_cache=<same-dir>` to
bare Bazel (relative, literal `~/…`, and UNC paths fail). Optional remote
caching uses `--remote-cache <url>` (`AOBUS_BAZEL_REMOTE_CACHE`) on `./ao` or
`--remote_cache=<url>` (`--noremote_upload_local_results` for read-only) on bare
Bazel.

To verify cross-tree test-result reuse (not just compile/link hits), warm a test
once and inspect a fresh output base's execution log for a `TestRunner` entry
with `"runner": "disk cache hit"` and `"cacheHit": true`:

```bash
probe=$(mktemp -d)
bazel --output_base="$probe/output" test --execution_log_json_file="$probe/actions.json" //core/utility:utility_test
```

## Build modes and toolchains

| Profile / mode | Bazel selection    | Target compile & contract policy                            | Imported SDK & Windows CRT |
| -------------- | ------------------ | ----------------------------------------------------------- | -------------------------- |
| `fastbuild`    | default            | Unoptimized (`-O0 -g0` on Unix), no `NDEBUG`, GSL `ASSERTS` | Release SDK (`/MD`)        |
| `debug`        | `--config=debug`   | Debug (`-O0 -g` on Unix), no `NDEBUG`, GSL `ASSERTS`        | Debug SDK (`/MDd`)         |
| `release`      | `--config=release` | Optimized (`opt`), `NDEBUG`, GSL `TERMINATES`, C++ IPO/LTO  | Release SDK (`/MD`)        |
| `profile`      | `--config=profile` | Unix `-O2 -g` with frame pointers, `NDEBUG`, no IPO         | Release SDK (Unix only)    |

Execution tools (`ao_catalog_compiler`, `gperf`, and the lint checker) always
compile unprofiled and optimized, and reset `--compiler` to GCC on Linux
regardless of the target mode or compiler.

### Platform toolchains and compile flags

Compiler flags live in `bazel/compiler_policy.bzl` (C++26, shared Unix warnings)
and per-compiler `bazel/{gcc_linux,clang_linux,clang_macos,msvc}_policy.bzl`.
`REPO.bazel` enables `aobus_warnings` (Unix) and `treat_warnings_as_errors`
(Windows `/WX`) for main-repository targets only, leaving external repositories
and lint fixtures exempt.

- **Linux (`@aobus_toolchain`):** Registers `registered_nix_gcc` (GCC 16,
  default) and `registered_nix_clang` (Clang 23), selected via
  `--compiler=gcc|clang`. Linux preserves frame pointers in all modes. Nix
  hardening applies in full in `opt` (Clang clamps unsupported `fortify3` to
  level 2) and excludes only optimization-dependent `fortify`/`fortify3` in
  `dbg` and `fastbuild`.
- **macOS (`@aobus_toolchain`):** Registers `registered_llvm23` over
  `apple_support` using the pinned LLVM toolchain and `-mmacosx-version-min=15.0`
  (`script/ao/macos-toolchain.json`), the generated single-header `libc++`
  `expected.h` shim, and the `xcrun`-selected SDK and linker. `.bazelrc` sets
  `BAZEL_DO_NOT_DETECT_CPP_TOOLCHAIN=1` and `BAZEL_NO_APPLE_CPP_TOOLCHAIN=1` so
  builds never fall back to Xcode Clang.
- **Windows (`rules_cc` MSVC):** Uses upstream MSVC auto-configuration
  (`BAZEL_DO_NOT_DETECT_CPP_TOOLCHAIN=0`, `USE_CLANG_CL=0`) fed by a checked-in
  generated `.bazelrc` block projected from `bazel/msvc_policy.bzl`
  (`/std:c++latest`, `/utf-8`, `/permissive-`, `/W4`, `/external:W0`, Win10
  `0x0A00`). Editing `bazel/msvc_policy.bzl` requires
  `./ao format bazel/msvc_policy.bzl .bazelrc`; stale or duplicate
  `BAZEL_COPTS`/`BAZEL_CXXOPTS`/`BAZEL_WIN32_WINNT` lines fail analysis. Every
  first-party Windows executable is verified post-link for its UTF-8 process
  manifest (`bazel build //test:windows_utf8_manifest_checks` materializes
  stamps).

`//core/audio:test_headers` is private to Audio. Other tests use the narrow
`testonly` targets in `//core/audio` for fixtures, fakes and white-box access.
`//app/runtime:test_headers` is private to Runtime. Other tests use the narrow
`testonly` targets in `//app/runtime` for shared fixtures and white-box access.
In `//core/utility`, tests and implementation share the package-private
`:shared_headers` target.
Linux targets compiling PipeWire SPA headers or
x86_64 GTK headers must declare `PIPEWIRE_SPA_COPTS` or `GTK_HEADER_SSE_COPTS`
from `bazel/compiler_policy.bzl`.

### Product, resource, and BCR patch boundaries

- **Application version and ignored directories:** Root `VERSION.txt` owns the
  version string (the `.txt` suffix avoids shadowing C++ `<version>` on
  case-insensitive filesystems). `//app/version:app_version_header` exposes
  the generated `<ao/AppVersion.h>` header. `.bazelignore` excludes `.aobus`, `.cache`, and
  `build` so `//...` skips directory traversal; never place tracked files under
  an ignored prefix.
- **Core dependencies:** `//core:ao` groups Core services for application
  composition roots. Consumers of query syntax depend on `//core/query` directly.
- **Frontend link and packaging rules:**
  - `//frontend/cli:aobus` enforces `//frontend/cli:link_closure` (Core runtime and
    Unicode text only; no interactive message catalog or ICU i18n).
  - `//frontend/linux-gtk:aobus-gtk` compiles GResources from explicit
    alias-to-source pairs (`frontend/linux-gtk/gresource.bzl`), preventing undeclared
    files from shadowing assets.
  - `//frontend/macos-appkit:aobus-appkit` builds Objective-C++26 ARC targets and
    packages `Aobus.app` separately from `//frontend/macos-appkit:ao_appkit_smoke`
    without signing or notarization.
  - `//frontend/windows-winui:aobus-winui` uses SDK MSBuild strictly for metadata,
    MIDL, C++/WinRT, XAML, and PRI generation from `@aobus_winui_sdk`
    (`AOBUS_NUGET_PACKAGES_DIR` overrides the restored NuGet cache), while Bazel
    MSVC compiles all C++ and stages `Aobus.exe`, `Aobus.pri`, XBFs, `Assets`,
    `runtime_dynamic_libraries`, and WinAppSDK DLLs side by side.
    `//frontend/windows-winui:windows_platform` shares that generated WinRT projection
    (`CcInfo`). On Windows, `cc_import` `shared_library` dependencies deploy
    adjacent DLLs (`data` alone does not).
- **Generated sources:** `bazel/gperf.bzl` generates query unit and media
  dispatch headers at build time; `bazel/catalog.bzl` compiles
  `//tool/catalog:ao_catalog_compiler` in exec configuration and runs
  `genrb`/`pkgdata` over `package.lst` without pre-generated catalog artifacts.
- **Local `MODULE.bazel` overrides:** `apple_support_llvm.patch` (selected
  LLVM toolchain + admitted SDK inputs + `<functional>` include) and four
  `rules_cc_*.patch` files (private-header coverage mappings,
  `external_includes` `/external:I` exposure for WinUI codegen, `File` execpath
  equality in GCC policy, and selectable `/EHsc` for the Windows `/MT` `/EHs-c-`
  lint host) stay minimal and must be retired individually once upstream
  `apple_support` or `rules_cc` supports each seam.

## Sanitizer and coverage instrumentation

### Sanitizer profiles

Select sanitizers through `.bazelrc` profiles (`--config=asan` or
`--config=tsan`), never `-c asan`. Both profiles pin `compilation_mode=dbg`,
reject `-c opt`, reject combined profiles, and reject uninstrumented lint-host
targets:

```bash
bazel test --config=asan --nocache_test_results //core/utility:utility_test
bazel test --config=tsan --nocache_test_results //core/async:async_test
bazel test --config=asan --nocache_test_results //:asan_tests
bazel test --config=tsan --nocache_test_results //:tsan_tests
```

- **`asan`:** Enables ASan + UBSan on Linux and macOS (`halt_on_error=1`, stack
  traces, nonzero exit codes) and MSVC `/fsanitize=address` with
  `/D_DISABLE_STL_ANNOTATION` on Windows (MSVC provides no UBSan). Defines
  `STBIR_NO_SIMD` on TUI cover art.
- **`tsan`:** Enables TSan on Linux and macOS
  (`halt_on_error=1:second_deadlock_stack=1:exitcode=66`), including Linux
  `libstdc++` sanitizer-interface headers; rejected on Windows.
- **Boundaries:** Imported Nix and vcpkg SDK binaries remain uninstrumented.
  Sanitized frontend executables omit mimalloc so the sanitizer runtime owns
  allocation interception. Linux test binaries embed reviewed LSan/TSan
  suppressions as hashed build inputs. Build `//test:sanitizer_profile` for a
  fast compile-only profile check, and pass `--nocache_test_results` when
  verifying race or memory fixes
  ([concurrency and sanitizer guide](test/concurrency-and-sanitizer.md)).

### Linux Debug coverage

`./ao measure coverage` collects Linux-only Debug line coverage
(`--compiler gcc|clang`, `--suite default|core|application|backend|cli|tui|gtk|all`,
repeatable `--scope <prefix>`) using fresh test runs and Bazel's precompiled
coverage merger ([coverage workflow](test/coverage-workflow.md)).

`./ao check instrumentation` verifies coverage flags, atomic counters, and
private-header mappings in analysis without compiling or running tests; the
in-graph `//:instrumentation_tests` suite checks sanitizer probe links and
coverage-graph wiring during Linux completion.

## Completion gate

Run `./ao check --extend` (`ao.bat check --extend` on Windows) for the complete
local gate, and add `--config release` when Release/IPO behavior is in scope
([validation and review](test/validation-and-review.md#validation)).

| Command                    | Bazel test scope                                           | Required BEP suite expansions                                 |
| -------------------------- | ---------------------------------------------------------- | ------------------------------------------------------------- |
| `./ao check`               | `//...`                                                    | `//:check_tests` and `//test/script:repository_checks`        |
| `./ao check --native-only` | `//...` minus `//test/script:standalone_repository_checks` | `//:check_tests` and `//test/script:native_repository_checks` |
| `./ao check repository`    | `//test/script:standalone_repository_checks` (Linux only)  | `//test/script:standalone_repository_checks`                  |

Production C++ lint selection in `check`:

- **Bare `check`:** Diffs the live worktree (staged, unstaged, and non-ignored
  untracked files) against `HEAD~1` on `main` or the merge base with local
  `refs/heads/main` elsewhere. If `refs/heads/main` is missing or comparison
  cannot be verified, `check` falls back to whole-graph `//:production_lint`.
  Non-empty C++ scopes run scoped lint report checks after the Bazel test graph
  passes under the same tree lock.
- **`--lint-base SHA`:** Diffs exact ancestor `SHA..HEAD` only when the checkout
  is clean, otherwise falling back to whole-graph lint. Cannot combine with
  `--extend`.
- **`--extend`:** Bypasses diff discovery and runs whole-graph
  `//:production_lint` inside the Bazel test run. Use `--extend` whenever build
  flags, generated headers, or lint rules change.

Gate isolation and host requirements:

- **RC and lockfile isolation:** `check`, `check contracts`, and
  `measure coverage` load only `.bazelrc` and `<tree>/configuration/aobus.bazelrc`,
  stripping system/personal rc files and `BAZELRC` (including Windows case
  variants) so local defaults cannot filter tests; `check` and
  `measure coverage` also pass `--lockfile_mode=error`. Do not modify source
  files while a gate runs.
- **Manual-tagged native suites:** `//frontend/linux-gtk:gtk_test`, `//core/audio:backend_test`, and
  `//test/lint:lint_test` carry `manual` so bare wildcards skip them standalone,
  but non-manual `//:check_tests` expands and requires them in `check`.
- **Windows gates:** Completion always requires the two unattended WinUI console
  probes (`//test:native_process_tests`),
  `//frontend/windows-winui/test/projection:winui_projection_test`, and
  `//bazel/windows_header_share:mode_interfaces_test`. Passing `--desktop-tests`
  sets `--//bazel:desktop_tests=true` and additionally requires
  `//frontend/windows-winui:winui_uia_test` and
  `//frontend/windows-winui:winui_uia_selection_test` on an
  authenticated interactive console
  ([WinUI UIA gate](windows.md#ui-automation-naming-gate)).

### Test-result cache admission

Passing Bazel test summaries from the
[shared local action cache](#shared-local-action-cache) or a trusted
`--remote-cache` satisfy completion when inputs, flags, and declared
environments match. `external`-tagged audio, platform, Linux system-media, and
live-checkout repository tests execute on every run.

Pass `--fresh` (`--nocache_test_results`) to force new test executions without
rebuilding cached objects or lint reports; pass `--clean` to wipe the selected
tree's Bazel outputs before running.

### Test ownership

The in-graph `//:native_policy` test audits test registration and source
ownership without invoking nested Bazel:

- Every non-ignored C++ file in the Git worktree must belong to a configured
  target in `//:check_cpp_tests` or `//:check_products`. Foreign-platform files
  and sources gated behind disabled `--gtk off` / `--system-media off` flags are
  logged and deferred to their owning host; compatible orphans fail.
- Declare a direct dependency for `testing/...` and `<component>/testing/...`
  headers. For example, depend on `//core/async:async_test_support` when using
  `ManualExecutor`, even if a Runtime fixture already exposes its header.
  The check matches literal includes and imports against the configured
  target's indirect fixture headers. It does not expand macros or evaluate
  preprocessor conditions.
- Review how libraries expose those dependencies separately: the check counts
  both `deps` and `implementation_deps` as direct. Use `deps` for fixtures
  needed by exported headers. Prefer `implementation_deps` for implementation
  files unless doing so changes the verified link order, as it would for
  `//frontend/linux-gtk:gtk_test_support`.
- Every compatible source registering Catch2 cases must belong to a declared
  `cc_test` in `//:check_cpp_tests` (or an explicit `cc_binary` probe in
  `//:check_products`). `//:native_policy` writes
  `registered-test-labels.json`, and the completion gate requires one passing
  BEP `testResult` per registered `cc_test` label.

## Lint reports

Native C++ clang-tidy executes as cacheable Bazel aspect actions over real
`CppCompile` and `ObjcCompile` commands rather than an exported
`compile_commands.json` ([linting guide](linting.md#bazel-backed-reports),
[Decision 0023](../decision/0023-full-input-native-lint-reports.md)).
Whole-graph completion gates `//:production_lint`
(`//test/lint:production_lint`), keeping `@aobus_lint_sdk` lazy during ordinary
product builds.

```bash
./ao check lint core/utility/src/Base64.cpp
./ao check lint --target //core/utility:utility core/utility/include/ao/utility/Base64.h
./ao check lint --commit origin/main
./ao check lint --all
bazel test //test/lint:lint_test --nocache_test_results
```

Scoped `./ao check lint` contracts:

- Accepts paths, `--commit REV`, or `--all`, plus repeatable `--target <label>`,
  `--config`, `--compiler gcc|clang`, `--tidy-check <name>`,
  `--header-filter <posix-ere>`, `--no-prune-lint-inputs`, `--report-only`, and
  `--debug`.
- Raw `--tidy-arg` accepts presentation flags only (`--quiet`,
  `--system-headers[=true|false]`, `--enable-check-profile`,
  `--use-color=false`); fix, config, overlay, extra-arg, and warnings-as-errors
  flags are rejected before workspace preparation.
- Paired headers are analyzed directly as physical header mains
  (`AOBUS_LINT_HEADER_MAIN=1`, with no wrapper buffer or VFS overlay). Unpaired
  headers and `.def` fragments replay through an including translation unit
  discovered from report include lists.
- Batched scopes defer foreign-platform and disabled-feature headers when
  configured input inventories rule out all compatible owners; explicitly named
  files without a compatible report always fail. Exit codes are `0` (clean), `1`
  (warnings), and `2` (compile, coverage, or infrastructure failure).
- `//test/lint:lint_test` validates custom `aobus-*` checker registration,
  fixture diagnostics, and compiler-error canaries
  ([checker development](lint/checker-development.md#fixture-contract)).

## Compile-contract checks

`./ao check contracts` (`ao.bat check contracts` on Windows) builds
`//:native_policy_inputs` and verifies effective compile, link, and archive
flags across `//:check_cpp_tests` and `//:check_products` without compiling any
C++:

```bash
./ao check contracts --config debug --jobs 2
./ao check contracts --config release --jobs 2
```

Supported `--config` values are `fastbuild` (default), `debug`, `release`,
`profile` (Unix), `asan`, and `tsan` (Unix), alongside `-p`/`--path`,
`--vcpkg-prefix`, `-j`/`--jobs`, and Linux `--compiler gcc|clang`. The check
enforces `-std=c++26` / `/std:c++latest`, warning promotion, GSL contract
macros, external system-include boundaries, PipeWire SPA copts, Release IPO /
`profile` frame-pointer rules, the MSVC `14.51.*` `/GL-` single-file exception,
and (on Linux, also run in-graph as `//:native_driver_policy`) a representative
Nix compiler `-###` wrapper check for optimization, fortify, and stack
protection.
