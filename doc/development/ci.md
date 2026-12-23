# Continuous integration and Release validation

`.github/workflows/ci.yml` validates pull requests, `main` pushes, and manual
dispatches; `.github/workflows/release.yml` runs full Release IPO validation on
demand. Select required local checks first with
[validation and review](test/validation-and-review.md#validation).

## CI routing

`Change scope` verifies the ancestor base commit and classifies the diff:

- **Documentation-only route:** Every changed path (at least one) is
  `AGENTS.md`, `CONTRIBUTING.md`, `README.md`, or a `.md` file under `doc/`,
  `.agents/skills/`, `tool/`, `app/`, `core/`, `frontend/`, `testing/`, or `asset/`
  (excluding ignored `doc/plan/`). Deleting `frontend/windows-winui/deployment/README.md` or changing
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

- `Linux / native` checks that the TUI and GTK executables directly depend on
  libdbus (`DT_NEEDED`) to prevent [leaks on PipeWire module unload](dependency-governance.md#linux-shellnix).
- After `Linux / native` passes, `test/lint/check_scoped_reports.py` verifies
  that bare Bazel bootstraps and produces a paired-header lint report without a
  portal launch rc or a remote cache.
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
client PID/exit state, JVM frames, and portal stack traces. Use
`AOBUS_PHASE_LOG_DIR` ([phase timing](build.md#measure-native-validation)) for
local timing comparisons.

## Workflow caches

- **Bazel disk cache:** All native CI jobs use a local disk cache. The
  [R2 snapshot](#r2-validation) seeds it before Bazel starts. Bazel still checks
  action keys and builds missing outputs locally.
- **macOS and Windows tool/SDK caches:** Native jobs cache vcpkg binary
  archives (sealed immediately after `setup deps` so cold fills survive later
  test failures), managed tool state (saved after tool setup succeeds), and a
  separate Windows LLVM SDK archive gated on `.aobus-llvm-sdk-complete`.

## R2 validation

With `AOBUS_BAZEL_R2_CACHE_AUTHORIZED=true`, native jobs on `main` pushes and
same-repository PRs restore `bazel-snapshots/v1/<OS>-<ARCH>.tar.zst` from
`aobus-bazel-cache`. Only a successful `main` lane replaces its object, packing
`ac/` and `cas/` entries written or touched since restore. The runner's AWS CLI
v2 transfers the archive; Python verifies its size and SHA-256 before unpacking
into a temporary directory. Forks and secretless jobs build locally, as do
ordinary jobs with a missing or invalid snapshot. Cache transport failures do
not override the build verdict. If a newer push cancels a lane before it
publishes, the previous snapshot remains in use. The first successful `main`
run on each platform must build without a snapshot.

The **R2 snapshots** section of the job summary shows each Actions step's
outcome before `continue-on-error` alongside its transfer receipt. A timed-out
step can fail without a receipt; a missing size means unknown, not zero bytes.
Reported sizes are compressed archive sizes, not total network traffic. A
restore hit means the archive was installed; check `disk cache hit` in **Bazel
invocations** for actual reuse. A separate marker after restore lets a successful
cold build publish even if restore timed out before writing its receipt.

Create a private R2 bucket named `aobus-bazel-cache` with Standard storage. Set the
GitHub Actions secret `R2_BAZEL_ENDPOINT` to the R2 S3 API origin without a
bucket path. Create two [R2 API tokens](https://developers.cloudflare.com/r2/api/tokens/)
scoped to this bucket and store their **Access Key ID** and **Secret Access
Key** in the following GitHub Actions secrets:

- **Object Read only:** `R2_BAZEL_READ_ACCESS_KEY_ID` and
  `R2_BAZEL_READ_SECRET_ACCESS_KEY` for same-repository PRs. Without both
  secrets, PRs build cold rather than using the writer.
- **Object Read & Write:** `R2_BAZEL_WRITE_ACCESS_KEY_ID` and
  `R2_BAZEL_WRITE_SECRET_ACCESS_KEY` for trusted `main` pushes and explicit
  manual checks.

The workflow selects the reader for PRs, but repository secrets are not a
branch-level permission boundary. Only trusted contributors should be able to
change workflows on same-repository branches.

For an explicit transport check, dispatch **CI** with `r2=true` on a trusted
checkout. This requires credentials and a successful upload, verified read-back
and extraction under `bazel-ci-validation/<run>/<attempt>/`, without replacing
the `main` snapshots. Use a bucket lifecycle rule to expire validation objects.

### Retiring the previous caches

Switching workflows does not reclaim existing Actions or R2 storage. Keep the
`bazel-disk-v2-trusted-main-` Actions caches, the old `aobus-sccache` objects
and their credentials available for rollback during migration. Do not delete
any of them as part of the switch. Actions may evict unused entries normally.

Before a separate cleanup, verify an isolated round trip and a subsequent
production restore with Bazel disk hits on **all four** runner types. Compare
cold and warm runs of the same scope, including restore, native validation and
save time. Confirm no other workflow uses the old keys, prefixes or credentials
before retiring them; leave unrelated bucket contents and tool caches alone.
