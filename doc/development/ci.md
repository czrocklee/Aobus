# Continuous integration and Release validation

`.github/workflows/ci.yml` validates pull requests, `main` pushes, and manual
dispatches; `.github/workflows/release.yml` runs full Release IPO validation on
demand. Select required local checks first with
[validation and review](test/validation-and-review.md#validation).

## CI routing

`Change scope` verifies the ancestor base commit and classifies the diff:

- **Documentation-only route:** Every changed path (at least one) is
  `AGENTS.md`, `CONTRIBUTING.md`, `README.md`, or a `.md` file under `doc/`,
  `.agents/skills/`, `tool/`, `app/`, or `asset/` (excluding ignored
  `doc/plan/`). Deleting `app/windows-winui/deployment/README.md` or changing
  its file type still triggers the native route because WinUI packaging consumes
  it. `Repository / check` runs `ao check docs` and `ao check format --docs`
  with pinned Python and Prettier, without Nix, Bazel, or native SDKs; native
  jobs are skipped.
- **Native route:** Code/build edits, renames across non-doc paths, empty
  comparisons, and manual dispatches run `./ao check repository` on Linux in
  parallel with `Linux / native`, `macOS Intel / check`, `macOS ARM64 / check`,
  and `Windows / check` in `fastbuild`.

`Linux / check` publishes the required joint status check from `Change scope`,
`Repository / check`, and `Linux / native` (passing on the native route or
skipped on the documentation-only route).

## Reproduce the native jobs

Prepare the [native prerequisites](bazel.md#direct-bazel-without-the-portal) at
the workflow's commit (`SHA` is the base commit logged by `Change scope`):

| Trigger                                  | Linux and macOS                            | Windows                                                      |
| ---------------------------------------- | ------------------------------------------ | ------------------------------------------------------------ |
| Pull request (native route)              | `./ao check --native-only --lint-base SHA` | `ao.bat check --native-only --desktop-tests --lint-base SHA` |
| Push to `main` or manual **CI** dispatch | `./ao check --native-only --extend`        | `ao.bat check --native-only --desktop-tests --extend`        |

PR jobs scope production clang-tidy to changed native files, whereas `main`
pushes and manual dispatches run whole-graph `--extend` ([completion gate](bazel.md#completion-gate)).
Windows `--desktop-tests` requires an
[interactive console and Windows App Runtime](windows.md#ui-automation-naming-gate);
macOS Core Audio requires a [logged-in console user](macos.md#core-audio-prerequisites-and-validation).

Additional Linux and Windows CI probes:

- After `Linux / native` passes, `test/lint/check_scoped_reports.py` verifies
  that bare Bazel bootstraps and produces a paired-header lint report without a
  portal launch rc or R2.
- When checker forwarding or its CI route changes, Linux and Windows run
  `PYTHONPATH=script python test/lint/check_checker_reports.py <prepared-tree>`
  with the governed Python interpreter.

## Manual Release validation

Dispatch **Actions → Release validation** (`release.yml`) on a branch to run
`./ao check --extend --config release` (`ao.bat check --extend --config release`
on Windows) across Linux, macOS ARM64, and Windows. macOS Intel runs the same
Release build and tests without native lint by passing the dispatched commit as
`--lint-base`, because whole-graph lint would push the job past its 6-hour limit.
macOS ARM64 lints the same target graph, but diagnostics that depend on the
x86_64 target go unchecked in the Release configuration; CI still lints macOS
Intel in its default configuration, the changed sources of each pull request and
the whole graph on every push to `main`. Each job starts without cross-run cache
restoration, omits Windows UIA desktop tests, and uploads failure diagnostics
without signing or publishing artifacts.

## Validation evidence

Treat the **Check Bazel completion** step's exit code as authoritative (a raw
Bazel report build can exit `0` before the portal fails on lint findings). Job
artifacts retain:

- `aobus-completion.log` (Linux/macOS) or `completion.log` (Windows);
- `checks/<config>/check-*/` (`tests.bep.json`, `test.log`, `profile.json.gz`);
- `lint/run-*/` (`*.receipt.json`, `*.bep.json`, `*.log`) and per-target
  `bazel-out/*/testlogs/**`.

If a Windows run stalls after the test summary, inspect `phases.jsonl` plus
`native-1.txt` and `python-1.txt` under `checks/fastbuild/check-*` for Bazel
client PID/exit state, JVM frames, and portal stack traces. When both samples
show the same server JVM waiting on its remote-cache gRPC channel to terminate
after a successful terminal BEP record, and it still blocks the client, the
watch ends that JVM, records `release.json`, and the step warns and verifies
the required checks from the BEP; `native-*.txt` then also carries the live
`io.grpc`/`io.netty` class counts. Use `AOBUS_PHASE_LOG_DIR`
([phase timing](build.md#measure-native-validation)) for local timing
comparisons.

## Workflow caches

- **Linux Bazel disk cache:** Only `Linux / native` caches `ac/` and `cas/`
  across runs (`Windows / check` uses a job-local `D:\aobus-bazel-cache`). PRs
  may restore `main` archives; only `main` pushes save, after trimming `ac/` and
  `cas/` entries not accessed since the restore marker.
- **macOS and Windows tool/SDK caches:** Native jobs cache vcpkg binary
  archives (sealed immediately after `setup deps` so cold fills survive later
  test failures), managed tool state (saved after tool setup succeeds), and a
  separate Windows LLVM SDK archive gated on `.aobus-llvm-sdk-complete`.

## R2 validation

When `AOBUS_BAZEL_R2_CACHE_AUTHORIZED=true`, trusted `main` pushes upload to the
`bazel-v1/` prefix in `aobus-sccache` through the SHA-256-pinned `bazel-remote`
proxy (`script/ao/bazel-remote.json`); same-repository PRs read from it with
uploads disabled (workflow upload flags are not backend secret isolation), and
fork or secretless runs use local disk caches only.

Manual **CI** dispatch with `r2=true` writes to an isolated
`bazel-ci-validation/` prefix and requires a live proxy URL and a clean upload
drain on shutdown. Because `bazel-remote` ships no native Windows binary, the
Windows job runs the verified Linux binary inside a throwaway WSL2 distribution
using the Git for Windows CA bundle. Bazel there reaches it at
`http://127.0.0.1:9090` rather than gRPC: Bazel 9's gRPC client waits without
a bound for channel termination after a finished command, which hung Windows
jobs.
