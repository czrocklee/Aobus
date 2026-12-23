# Build and run Aobus

Run commands from the repository root. Use pinned native `bazel build`,
`bazel test`, and `bazel run` for everyday compilation and testing
([direct Bazel setup](bazel.md#direct-bazel-without-the-portal)), and use `./ao`
on Linux/macOS (`ao.bat` on Windows) for repository provisioning, formatting,
validation, and measurements. Bare Bazel and the portal share one per-user
[local action cache](bazel.md#shared-local-action-cache) while keeping separate
output bases per build tree.

## Project commands

| Command                     | Purpose                                                                                                                                         |
| --------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------- |
| `setup <component>`         | Explicit provisioning: `bazel`, `deps`, `llvm-sdk`, `winui-runtime`, `buildifier`, `prettier`, or `git-hooks` (`deps` accepts `-p`/`--config`). |
| `format [paths...]`         | Rewrite source formatting in place (`paths`, `--all`, or `--commit REV`).                                                                       |
| `check`                     | [Completion gate](bazel.md#completion-gate) with change-scoped native C++ lint; add `--extend` for whole-graph lint.                            |
| `check format [paths...]`   | Verify formatting read-only; `--docs` checks the global Markdown inventory and cannot combine with `paths`, `--all`, or `--commit`.             |
| `check lint [paths...]`     | Scoped C++ clang-tidy, Python Ruff/mypy, Buildifier, naming/test audits, and Linux workflow lint.                                               |
| `check analyzer [paths...]` | Path-sensitive Clang Static Analyzer; findings fail unless `--report-only` is passed.                                                           |
| `check docs`                | Global documentation front matter, links, anchors, navigation, and naming-vocabulary coupling.                                                  |
| `check repository`          | Standalone Linux repository checks (`--path`, `--jobs`).                                                                                        |
| `check contracts`           | Verify native compile/link/archive flags without compiling C++ (`--config fastbuild\|debug\|release\|profile\|asan\|tsan`).                     |
| `check deps`                | Validate governed SDK admission and input digests; `--json <path>` writes the full dependency report.                                           |
| `check winui`               | Read-only Windows WinUI prerequisite check (`--build-only` omits host runtime registration).                                                    |
| `check instrumentation`     | Analyze the Linux Debug coverage graph without executing tests (`--suite`).                                                                     |
| `measure coverage`          | Collect Linux Debug line coverage (`--suite`, `--scope`, `--compiler gcc\|clang`).                                                              |
| `measure performance`       | Build and run the benchmark workload (`release` by default; see [performance review](test/performance.md)).                                     |
| `measure concepts`          | Measure the [public concept vector](concept-metrics.md) and fresh compiler-include fan-out (`--config fastbuild\|debug\|release`, `--json`).    |

Ordinary build, lint, and format commands consume ready tools and SDKs and never
install missing components implicitly. Use `<command> --help` for exact
subcommand options; complete-check flags belong only on bare `check`.

## Linux setup and feature flags

Install Bazel 9.2 (`.bazelversion`) with a JVM, and Nix with `nix-shell` on
`PATH`. Bare Bazel requires no pre-entered Nix shell: `@aobus_environment`
enters `nix-shell --pure` automatically, and context-bearing tests start their
own private `dbus-daemon`, `pipewire`, `wireplumber`, and `Xvfb` fixtures from
the pinned Nix SDK.

```bash
bazel build //frontend/cli:aobus //frontend/tui:aobus-tui //frontend/linux-gtk:aobus-gtk
bazel run //frontend/tui:aobus-tui
bazel test //:tests
./ao check --extend
```

Linux defaults to `fastbuild` (unoptimized) with pinned GCC. Pass
`--compiler=gcc|clang` to `bazel` (or `--compiler gcc|clang` to supported `./ao`
commands; there is no `--clang` alias) to select the target compiler; unknown
values fail without fallback. `./ao` enters the pinned `nix-shell` automatically
and reuses an active shell only when `AO_NIX_SHELL_FINGERPRINT` matches
`shell.nix` inputs and `AOBUS_NIX_UNSTRIPPED_GTK` (set
`AOBUS_NIX_UNSTRIPPED_GTK=1` only when stepping into unstripped GTK internals).

Before native work on macOS or Windows, complete the [macOS](macos.md) or
[Windows](windows.md) host setup and run `./ao setup bazel` and
`./ao setup deps` (`ao.bat` on Windows).

### Optional frontend features

Linux enables GTK and MPRIS system-media integration by default. Toggle them
independently in the build graph (`--gtk on|off` and `--system-media on|off` on
`./ao check` and `./ao check lint`):

```bash
bazel build --//bazel:gtk_enabled=false --//bazel:system_media_enabled=true //frontend/tui:aobus-tui
bazel build --//bazel:gtk_enabled=true --//bazel:system_media_enabled=false //frontend/linux-gtk:aobus-gtk
```

On Windows, `--//bazel:system_media_enabled=false` (or `--system-media off` on
`ao.bat check` and `ao.bat check lint`) omits SMTC from the TUI without affecting WinUI. On macOS,
Now Playing in the TUI is experimental and is not included in the default build.
Opt in with `--//bazel:experimental_macos_tui_system_media=true`, or use
`--system-media on` on `./ao check` and `./ao check lint`. The common
`--//bazel:system_media_enabled=false` flag overrides the macOS opt-in; neither
flag affects AppKit.

To skip system media for one launch without changing the build graph, pass
`--system-media=off` after `--`:

```bash
bazel run //frontend/tui:aobus-tui -- --system-media=off
```

## Optimized and profiling builds

Select named profiles with `--config=release` or `--config=profile`
(`--config release|profile` on `./ao`), not bare `-c opt`:

| Flavor    | Hosts                 | Policy                                                                                                               | Purpose                                                           |
| --------- | --------------------- | -------------------------------------------------------------------------------------------------------------------- | ----------------------------------------------------------------- |
| `release` | Linux, macOS, Windows | `opt` (`-DNDEBUG`, GSL `TERMINATES`) with C++ IPO/LTO; prebuilt third-party libraries stay opaque to first-party IPO | Shipping-style build, test, binary-size, and benchmark validation |
| `profile` | Linux, macOS          | Unix `-O2` with debug symbols and frame pointers, no IPO (Linux also keeps frame pointers in all other modes)        | Sampling and call-graph profiling                                 |

Platform Release IPO policies:

- **Linux:** GCC (default) uses driver-managed `-flto=auto` with a declared
  pinned GNU `make` helper so LTRANS links stay parallel; Clang
  (`--compiler=clang`) uses ThinLTO (`-flto=thin`).
- **macOS:** C++ translation units and final links use Clang ThinLTO;
  Objective-C++ translation units use normal `-O2` Release optimization.
- **Windows:** MSVC compiles with `/GL` and links with `/LTCG`, with a per-file
  `/GL-` exception only on authored `frontend/windows-winui/src/MainWindow.xaml.cpp`
  under the `14.51.*` MSVC toolset. Because Bazel 9.2 platform flags replace
  repeatable flags, Windows Release replaces caller `--cxxopt`, `--linkopt`, and
  `--per_file_copt` values rather than merging them.

Sanitizer profiles (`asan`, `tsan`) require `dbg` and cannot combine with
`release` or `profile`. IPO never relaxes the
[header function-definition policy](lint/checker-development.md).

```bash
# Linux
bazel build --config=release //frontend/cli:aobus //frontend/tui:aobus-tui //frontend/linux-gtk:aobus-gtk
bazel build --config=profile //frontend/tui:aobus-tui

# macOS (use the isolated launch in macos.md for AppKit)
bazel build --config=release //frontend/macos-appkit:aobus-appkit
bazel build --config=profile //frontend/tui:aobus-tui

# Windows (launching WinUI requires an interactive desktop session)
bazel build --config=release //frontend/windows-winui:aobus-winui
```

Validate Release and IPO changes on every affected host (locally or via
[manual Release CI](ci.md#manual-release-validation)) and measure runtime claims
with [performance review](test/performance.md):

```bash
./ao check --extend --config release
```

## Managed build trees

Portal commands (`check`, `check lint`, `check contracts`, `measure`) place
managed Bazel trees outside the checkout: `/tmp/build/<checkout-key>/bazel-<config>`
on Linux/macOS and `%LOCALAPPDATA%\Aobus\build\<checkout-key>\bazel-<config>` on
Windows.

On Linux and macOS, the key is `<label>-<hash>`. The portal sanitizes the
checkout directory name for the label and uses `aobus` if the label is empty
or the key would exceed 255 bytes. It hashes the full resolved source path,
not the label or Git metadata. Same-named checkouts get separate trees;
symlinks and a fresh clone at the same path reuse the same tree.

The portal leaves older, unhashed trees in place. Remove one only after
confirming that no checkout, running build or SDK consumer still uses it.
On macOS, the new tree does not discover an SDK installed in the old tree.
Run `./ao setup deps` with the same configuration before the first check,
or pass `--vcpkg-prefix <installed/triplet>` to `./ao check` to use an
existing compatible SDK.

Selection precedence:

1. `-p <dir>` / `--path <dir>`, then `BUILD_DIR`, selects one exact mode-neutral
   tree outside the checkout (profile selection is per invocation, so one
   explicit tree can host both Debug and Release runs). Use a distinct tree per
   checkout when overriding the path.
2. `AOBUS_BUILD_ROOT` replaces the `/tmp/build` or `%LOCALAPPDATA%\Aobus\build`
   base while keeping `<checkout-key>/bazel-<config>`.
3. Bare Bazel uses its own default output base unless given
   `--bazelrc=<tree>/configuration/aobus.bazelrc` from the same checkout.

Mutating portal commands serialize on a persistent exclusive lock beside the
tree that survives `--clean`. Do not rebuild a tree while relying on its outputs
for a running binary or active diagnosis; preserve failing trees and `build.log`
while investigating failures.

## Shared-source Git discovery

When native Git on macOS or Windows cannot follow a foreign linked worktree's
`.git` pointer, bind verified metadata per command with `AOBUS_GIT_DIR` and
`AOBUS_GIT_WORK_TREE` ([macOS example](macos.md#bind-git-metadata-on-macos),
[Windows example](windows.md#bind-git-metadata-on-windows)):

- Verify the private Git directory, common directory, index, exact `HEAD`, and
  staged entries against the intended checkout first; `--show-toplevel` alone is
  insufficient because the portal trusts a matching root.
- Supply nonempty native absolute paths using the portal's normalized root
  spelling. Malformed pairs fail; pairs for another root are ignored.
- Discovery passes `--no-optional-locks` and `-c diff.autoRefreshIndex=false`.
  Naming individual files bypasses diff discovery; `--commit REV` requires Git
  and includes staged, unstaged, and non-ignored untracked content or
  executable-bit changes.
- Never export standard `GIT_DIR` or `GIT_WORK_TREE` across `./ao`: dependencies
  and test fixtures need independent Git contexts. If managed tools cannot
  access the private Git directory, set a stable, unique `AOBUS_CHECKOUT_ID`
  separately.

## Parallelism and phase timing

### Default parallelism

Native Bazel schedules actions with its own defaults and `--jobs=N`. Portal
commands derive their default worker count (`script/ao/core/jobs.py`) from
process-affinity logical cores, reserving one core locally and none on GitHub
Actions (minimum `1`). `--jobs` overrides it and bounds both Bazel actions and
`ao check` tooling targets (`-j` is accepted only on `check analyzer`,
`check contracts`, `check deps`, `check instrumentation`, `measure coverage`,
and `measure concepts`).

### Measure native validation

Set `AOBUS_PHASE_LOG_DIR` to a directory outside the checkout to record
per-process JSONL phase timings without altering build or cache behavior:

```bash
AOBUS_PHASE_LOG_DIR=/tmp/aobus-phases ./ao check
PYTHONPATH=script python -m ao.core.phases /tmp/aobus-phases
```

Records store fixed phase labels, nesting IDs, monotonic durations, exit codes,
work-item counts, and UTF-8 POSIX path SHA-256 digests (no host paths, command
lines, or environment values); `--github-summary <file>` appends the Markdown
table. Nested and parallel phase durations overlap and must not be summed as
wall time. Hosted workflows report [CI validation evidence](ci.md#validation-evidence)
instead.

## Related documents

- [Bazel build system](bazel.md): native setup without the portal, toolchains, sanitizers, completion gate, lint reports, and action caching.
- [macOS development](macos.md) and [Windows development](windows.md): native host bootstrap, local state, and desktop smoke probes.
- [Dependency governance](dependency-governance.md) and [dependency upgrade](dependency-upgrade.md): version authorities, `./ao check deps`, and pin updates.
- [Validation and review](test/validation-and-review.md): selecting required checks and native hosts for a change.
