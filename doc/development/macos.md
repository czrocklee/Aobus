# macOS development

The native macOS profile builds Core, CLI, the FTXUI terminal frontend, the
AppKit desktop development slice (`//frontend/macos-appkit:aobus-appkit`), the Core
Audio backend, and native tests; `shell.nix` and GTK are Linux-only.
`script/ao/macos-toolchain.json` pins the `15.0` deployment target, the
SHA-256-verified LLVM toolchain archive for each architecture, the Homebrew
`python@3.14` formula, and the SHA-256-verified vcpkg archive.
Runtime behavior belongs to the [AppKit frontend](../system/frontend/appkit.md),
[session lifecycle](../system/session-lifecycle.md), and
[playback](../system/playback/README.md) contracts; active compiler and `libc++`
workarounds live in [macOS portability](macos-portability.md).

## Host setup

Install Xcode Command Line Tools and the locked Homebrew formulas, then
provision the pinned LLVM toolchain, Bazel binary, and vcpkg SDK from the
repository root:

```bash
xcode-select --install
brew install cmake ninja pkgconf python@3.14 \
  autoconf autoconf-archive automake libtool

./ao setup llvm-sdk
./ao setup bazel
./ao setup deps --path /tmp/build/aobus-native-sdk
```

`./ao setup llvm-sdk` downloads the host architecture's LLVM archive from the
`macos-llvm-<version>-<revision>` release that the lock names, verifies its
SHA-256, and extracts it once into a directory named for that digest, so
checkouts that pin different builds of one version keep separate toolchains.
Every `./ao` command then uses that toolchain and rejects a Clang other than the
pinned version.
`AOBUS_LLVM_SDK_ROOT` selects an already extracted toolchain instead, and is
only checked for the required files.

`./ao setup deps` verifies the pinned vcpkg archive, selects `x64-aobus-osx` or
`arm64-aobus-osx` for the host architecture, and installs both Debug and Release
packages plus host tools. Bare `bazel` commands require the binary printed by
`./ao setup bazel` (or a Bazelisk pinned to `.bazelversion`) and
`AOBUS_BAZEL_VCPKG_PREFIX` set to that installed triplet prefix; see
[direct Bazel setup](bazel.md#direct-bazel-without-the-portal).

## Build, run, and check

```bash
bazel build //frontend/cli:aobus //frontend/tui:aobus-tui //frontend/macos-appkit:aobus-appkit
bazel build --config=release //frontend/macos-appkit:aobus-appkit  # C++ ThinLTO
bazel build --config=profile //frontend/tui:aobus-tui         # -O2 -g with frame pointers
bazel run //frontend/cli:aobus -- --help
bazel run //frontend/tui:aobus-tui

bazel test //:tests
bazel test --config=asan --nocache_test_results //core/utility:utility_test
bazel test --config=tsan --nocache_test_results //:tsan_tests
bazel test //test/lint:lint_test --nocache_test_results

./ao setup buildifier
./ao setup prettier
./ao check format
./ao check lint
./ao check deps
./ao check --extend
./ao check --extend --config release
```

macOS triplets link third-party libraries statically. Before distributing
binaries or an `.app` bundle, satisfy the
[binary-distribution obligations](dependency-governance.md#binary-distribution),
including mpg123 LGPL-2.1 relinking requirements.

## Local state and Git metadata

Managed tool and package state defaults to `$HOME/Library/Caches/Aobus`
(`cache/llvm/toolchains/llvm-<version>-<arch>-apple-darwin-<sha256-prefix>`,
`tools/vcpkg/<revision>`, `cache/vcpkg/{downloads,binaries}`,
`tools/venvs/<checkout>/<fingerprint>`, and
`tools/libcxx-expected-shim/<llvm-version>`). `AOBUS_STATE_ROOT` relocates this
root without moving the [shared Bazel disk cache](bazel.md#shared-local-action-cache);
`VCPKG_ROOT` selects a pre-bootstrapped vcpkg checkout for diagnostics while
retaining registry and manifest locks.

Keep managed build trees (`AOBUS_BUILD_ROOT`, `BUILD_DIR`, `-p`; see
[managed build trees](build.md#managed-build-trees)) and `AOBUS_STATE_ROOT` on
host-local storage regardless of where the source tree lives. When private Git
metadata is unavailable or read-only, set one stable, unique `AOBUS_CHECKOUT_ID`
per checkout (not unconditionally in a global shell profile) so managed Ruff/mypy
virtual environments can initialize; macOS does not canonicalize every symlink
alias into one key.

### Bind Git metadata on macOS

After verifying the repository metadata and worktree root as required by
[shared-source Git discovery](build.md#shared-source-git-discovery), pass both
absolute paths per invocation:

```bash
AOBUS_GIT_DIR="$HOME/local-metadata/worktrees/aobus" \
AOBUS_GIT_WORK_TREE="/Volumes/source/aobus" ./ao check format
```

## Native desktop development slice

### Bazel AppKit product

Launch `Aobus.app` in an active macOS desktop session with disposable
`--state-root` and `--library` directories so development runs never touch
personal settings or libraries:

```bash
appkit_root=$(mktemp -d /tmp/aobus-appkit-product.XXXXXX) &&
mkdir "$appkit_root/library" &&
bazel run //frontend/macos-appkit:aobus-appkit -- \
  --state-root "$appkit_root/state" --library "$appkit_root/library"
```

`--library` must name an existing directory, may appear at most once, and cannot
combine with a [desktop successor handoff](../reference/application/desktop-successor-protocol.md);
prefix relative dash-leading names as `./-foo`. An existing indexed database
opens without rescanning; if the database marker is absent, startup begins an
initial scan.

To run with Xcode's Main Thread Checker (`$checker` set to the dylib path from a
full Xcode installation), inject `DYLD_INSERT_LIBRARIES` into the bundle binary
from matching `bazel info bazel-bin`, never into `bazel`:

```bash
bazel build //frontend/macos-appkit:aobus-appkit &&
bazel_bin=$(bazel info bazel-bin) &&
appkit_root=$(mktemp -d /tmp/aobus-appkit-product.XXXXXX) &&
mkdir "$appkit_root/library" &&
DYLD_INSERT_LIBRARIES="$checker" \
  "$bazel_bin/frontend/macos-appkit/Aobus.app/Contents/MacOS/aobus-appkit" \
  --state-root "$appkit_root/state" --library "$appkit_root/library"
```

### AppKit smoke scenarios

CI does not run AppKit GUI scenarios. Execute them from a logged-in desktop
session using fresh disposable `--state-root` and `--library` paths that are
absent or empty, disjoint after path resolution, and free of dangling symlinks
(precreate empty directories on APFS if missing-suffix Unicode normalization is
ambiguous):

```bash
smoke_root=$(mktemp -d /tmp/aobus-appkit.XXXXXX) &&
mkdir "$smoke_root/state" "$smoke_root/music" &&
bazel run //frontend/macos-appkit:ao_appkit_smoke -- --scenario desktop \
  --state-root "$smoke_root/state" --library "$smoke_root/music"
```

| Scenario               | Verified contract                                                                                                                                     |
| ---------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------- |
| `desktop`              | Shipping window, browsing/transport, `desktop.plist` fallback and unknown-key retention, inspector visibility, and supervised library-switch handoff. |
| `initial-index`        | Opening an unindexed `--library` directory triggers initial fixture indexing automatically.                                                           |
| `membership`           | Indexed startup skips pending files; track-table Add/Remove actions bind the tracks and Playlist captured when the context menu opened.               |
| `authoring`            | Native Properties and List editing, stale-draft detection, empty-tag checkbox scoping, and save/discard/close ordering.                               |
| `presentation`         | Browser cell reuse, selection/sort/drag adaptation, activity/inspector/playback updates, accessibility dismissal, and inert callbacks after detach.   |
| `quality-presentation` | Classic quality-tooltip binding/clearing across English and Simplified Chinese resize/relayout, plus Modern transport and output-action preservation. |
| `media`                | `MPNowPlayingInfoCenter` metadata/artwork, the seven enabled remote commands, stale-seek guards, main-thread handoff, and retirement.                 |
| `credits-controls`     | Scoped native Credits editing and retirement of detached controls.                                                                                    |
| `credits-previews`     | Category-scoped preview staging until parent Save, with retired preview callbacks remaining inert.                                                    |

`desktop` and `media` require a live Core Audio output. For native lifecycle or
authoring edits, run affected scenarios under `--config=debug`,
`--config=release`, and `--config=tsan` (plus `--config=asan` for memory changes,
placed before `--`), and include `frontend/macos-appkit` in
scoped `check lint` and `check format`. For media adapter changes, include
`app/systemmedia/src/macos` and `app/systemmedia/include/ao/systemmedia/macos`.

## Core Audio prerequisites and validation

Core Audio AUHAL startup requires a **logged-in console user** (`stat -f '%Su' /dev/console`
must not be `root`), even when running over SSH; at the login window, device
enumeration can succeed while AUHAL initialization fails.

Set `AOBUS_TEST_COREAUDIO_DEVICE_UID` to the exact UID (never a display name or
unstable numeric device ID) of a live non-default software HAL output to isolate
automated Core Audio tests and `desktop` missing-device recovery:

```bash
AOBUS_TEST_COREAUDIO_DEVICE_UID="$testOutputUid" ./ao check --extend --config release --fresh
AOBUS_TEST_COREAUDIO_DEVICE_UID="$testOutputUid" \
  bazel test --config=release --nocache_test_results //core/audio:backend_test \
  --test_filter='"CoreAudioBackend*"~[.]'
```

Empty, unknown, or ambiguous UIDs fail closed instead of skipping or falling
back. Confirm in Catch2's `test.xml` that
`CoreAudioBackend - native AUHAL open confirms the exact lossless client stream`
passed rather than skipped. To test default-route enumeration without the
override, run `env -u AOBUS_TEST_COREAUDIO_DEVICE_UID bazel test //core/audio:backend_test --test_filter='CoreAudioBackend*'`.

For audio-backend changes, also run the opt-in audible hardware probe (which
ignores `AOBUS_TEST_COREAUDIO_DEVICE_UID`) on a host where a short tone is
acceptable:

```bash
bazel test //core/audio:backend_test \
  --test_filter='CoreAudioProvider - enumerates and renders through a real output'
```
