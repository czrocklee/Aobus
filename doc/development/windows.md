# Windows development

The native Windows profile builds Core, CLI, the FTXUI terminal frontend, the
WinUI 3 desktop application (`//frontend/windows-winui:aobus-winui`), native tests,
and `tool/lint/AobusClangTidy.exe`; GTK is Linux-only. Runtime WinUI contracts
belong to the [Windows frontend](../system/frontend/windows.md), and end-user
desktop workflows live in [use Windows desktop](../user/use-windows-desktop.md).

## Prerequisites

Install Visual Studio Build Tools from `config/windows-build-tools.vsconfig`
(add the optional **C++ AddressSanitizer** component before running
`--config=asan`; neither the full IDE nor Visual Studio Clang is required) and
enable Git long paths:

```cmd
vs_buildtools.exe --config config\windows-build-tools.vsconfig --passive
git config --global core.longpaths true
```

Do not install ambient Python for normal development: `ao.bat` provisions the
exact CPython release in `script/ao/toolchain.json` via Visual Studio's bundled
vcpkg and NuGet (`VCPKG_ROOT` overrides vcpkg for diagnostics while keeping
registry and manifest locks; `AOBUS_PYTHON` overrides Python only with an
exact-version `venv`+`ensurepip` interpreter). If invoking `python` outside
`ao.bat`, disable the Windows Store `python.exe` and `python3.exe` app execution
aliases in Windows Settings.

## Direct Bazel and portal commands

Provision the pinned Bazel binary, vcpkg/NuGet SDK, LLVM SDK, and formatters
from the repository root:

```bat
ao.bat setup bazel
ao.bat setup deps
ao.bat setup llvm-sdk
ao.bat setup buildifier
ao.bat setup prettier
```

Run everyday builds, tests, and checks with pinned `bazel` and `ao.bat`:

```bat
bazel build //frontend/cli:aobus //frontend/tui:aobus-tui //frontend/windows-winui:aobus-winui
bazel build --config=release //frontend/windows-winui:aobus-winui
bazel run //frontend/cli:aobus -- --help
bazel run //frontend/tui:aobus-tui

bazel test //:tests
bazel test --config=asan --nocache_test_results //core/utility:utility_test
bazel test //test/lint:lint_test --nocache_test_results

ao.bat check format
ao.bat check lint
ao.bat check deps
ao.bat check --extend
ao.bat check --extend --config release
```

Before invoking bare `bazel` directly, open an initialized x64 Visual Studio
developer shell (`script\windows\start-msbuild-env.bat cmd` launches one from a
local or mapped-drive root), set `AOBUS_BAZEL_VCPKG_PREFIX` to the installed
`x64-windows` triplet directory, export `BAZEL_VC`, `BAZEL_VC_FULL_VERSION`, and
`BAZEL_WINSDK_FULL_VERSION`, and place Git for Windows `usr\bin` on `PATH` or
set `BAZEL_SH` to `bash.exe`; see
[direct Bazel setup](bazel.md#direct-bazel-without-the-portal).

### Dynamic SDK linkage and distribution

Windows uses the `x64-windows` vcpkg triplet for both target libraries and host
tools with `/MDd` in Debug/ASan and `/MD` in fastbuild/Release, staging adjacent
runtime DLLs through `rules_cc` (never copy or rename legacy
`x64-windows-static-md` artifacts). Outside
[sanitizer profiles](bazel.md#sanitizer-profiles), CLI and TUI include
`mimalloc-new-delete.h` to forward executable-global `operator new`/`operator delete`
to mimalloc without intercepting cross-DLL CRT `malloc`/`free`; deallocation
must stay on the allocating side of every DLL boundary.

Before distributing Windows binaries, satisfy the
[binary-distribution obligations](dependency-governance.md#binary-distribution),
including LGPL-2.1 section 6 modification and relinking requirements for
mpg123.

## Local state and source roots

Managed state defaults to `%LOCALAPPDATA%\Aobus` (`build\<checkout-key>\`,
`n\<lock-id>\p\`, `cache\llvm\{toolchains,downloads}`, `tools\python\<version>\`,
and `tools\venvs\<checkout-key>\<fingerprint>\`). Override precedence is:

1. `-p <dir>` / `--path <dir>` or `BUILD_DIR` (exact mode-neutral build tree);
2. `AOBUS_BUILD_ROOT` (build-tree base only);
3. `AOBUS_STATE_ROOT` (complete managed-state base);
4. `%LOCALAPPDATA%\Aobus`.

Relocate the [shared Bazel disk cache](bazel.md#shared-local-action-cache)
separately with an absolute local path in `AOBUS_BAZEL_DISK_CACHE` and matching
`--disk_cache` on bare Bazel.

Source checkouts, build trees, SDKs, and caches must reside on **local Windows
NTFS** volumes; the portal rejects UNC and mapped-network Bazel working roots.
Preserve exact file-case spelling and repository line endings, and set a stable,
unique `AOBUS_CHECKOUT_ID` when private Git metadata is unavailable.

### Bind Git metadata on Windows

Verify the private Git directory and worktree first as specified in
[shared-source Git discovery](build.md#shared-source-git-discovery), using the
portal's `PROJECT_ROOT` spelling rather than a temporary `pushd` drive letter:

```powershell
$previousGitDir = $env:AOBUS_GIT_DIR
$previousWorkTree = $env:AOBUS_GIT_WORK_TREE
try {
    $env:AOBUS_GIT_DIR = $verifiedPrivateGitDir
    $env:AOBUS_GIT_WORK_TREE = $verifiedPortalRoot
    .\ao.bat check format
} finally {
    $env:AOBUS_GIT_DIR = $previousGitDir
    $env:AOBUS_GIT_WORK_TREE = $previousWorkTree
}
```

## WinUI runtime, codegen boundaries, and probes

Check WinUI build/runtime prerequisites and install the governed Windows App
Runtime explicitly:

```bat
ao.bat check winui
ao.bat check winui --build-only
ao.bat setup winui-runtime
bazel run //frontend/windows-winui:aobus-winui
```

`ao.bat setup winui-runtime` verifies the governed SHA-256 and Microsoft
Authenticode signature (`config/dependency-contract.json` sets the minimum
four-part host package version; newer serviced versions in the same Microsoft
family satisfy `check winui`). Launching `aobus-winui` or GUI probes requires an
authenticated interactive local or RDP desktop session.

To stage [offline Windows prerequisites](../../frontend/windows-winui/deployment/README.md),
package the build's matching signed x64 VC redistributable (`VC\Tools\MSVC`
directory version, not `cl.exe` version) and Windows App Runtime installer into
a new destination directory:

```powershell
.\script\windows\stage-prerequisites.ps1 `
  -VcRedistPath $vcRedistPath `
  -VcToolsVersion $vcToolsVersion `
  -WindowsAppRuntimeInstallerPath $runtimeInstallerPath `
  -Destination 'C:\package\Prerequisites'
```

WinUI header and XAML codegen rules:

- **No shared `pch.h`:** Include only the narrow resource header needed
  (`StringResources.h`, `StringResourceFormat.h`, `ResourceLanguage.h`, or
  `WinRtStringResources.h`) and the exact C++/WinRT projection header defining
  each called method.
- **Classic COM before C++/WinRT:** Every translation unit linked with classic
  COM must include `<unknwn.h>` **before** its first C++/WinRT header
  (including generated `.g.h` files) to prevent silent ODR mismatches.
- **XAML custom controls:** When a XAML page activates an in-project control,
  include that control's C++ implementation header in the `XamlTypeInfo.g.cpp`
  integration unit after the SDK preamble.

### UI Automation naming gate

Run the UIA naming gate standalone or inside completion on an authenticated
interactive console with the Windows App Runtime installed (missing sessions
fail closed rather than skipping):

```bat
bazel run //frontend/windows-winui:ao_winui_automation_probe
ao.bat check --desktop-tests
```

`--desktop-tests` enables `//frontend/windows-winui:winui_uia_test` and
`//frontend/windows-winui:winui_uia_selection_test`. The default English run verifies nonblank
`AutomationPeer.Name` values, roles, and scopes across Modern and Classic
shells, grouped and flat track rows, popups, Rescan, and List preview. Pass
`-- --list-preview zh-Hans` (or `zh-Hant`) to inspect localized New List counts
interactively instead of running the English audit.

### Desktop and WASAPI probes

Close running WinUI binaries before rebuilding. For a portal-built tree `$tree`,
locate staged executables under `bazel --bazelrc="$tree\configuration\aobus.bazelrc" info bazel-bin`.

| Probe command                                                                                                                 | Verified contract                                                                                                                                                         |
| ----------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `bazel test //frontend/windows-winui:winui_track_item_probe_test`                                                             | Unattended `TrackRowItem` projection, lazy views, compact Credits counts, and row automation text (runs in default `ao.bat check`).                                       |
| `bazel run //frontend/windows-winui:ao_winui_soul_probe`                                                                      | Soul pause-coast and aura-fade settlement across `Unloaded`/`Loaded` (20 s deadline).                                                                                     |
| `bazel run //frontend/windows-winui:ao_winui_quality_tooltip_probe -- "C:\scratch\state" "C:\fixtures\track.flac"`            | Quality tooltip/HelpText publication, resize, and teardown using absolute paths canonically outside the checkout (`STATE_ROOT` absent; invalid inputs exit `2` pre-XAML). |
| `bazel run //frontend/windows-winui:ao_winui_track_table_probe` (`-- --row-identity`, `-- --fragmented-selection 1000`)       | Selection across filtering/sorting, column visibility persistence, COM row eviction/identity, and UIA `Selection` queries without scroll jumps (90 s deadline).           |
| `bazel run //frontend/windows-winui:ao_winui_activity_status_probe`                                                           | Activity strip styles, theme updates, accessible names, and warning/idle detail lifecycle (30 s deadline).                                                                |
| `bazel run //frontend/windows-winui:ao_winui_credits_probe`                                                                   | Scoped Credits editing and batch Properties staging, field withdrawal, composed Save, and stale-draft reload (90 s deadline).                                             |
| `bazel run //frontend/windows-winui:ao_winui_automation_probe -- --classic-output`                                            | Missing-WASAPI-endpoint recovery to the discard route and Classic SMTC Play-flag lifecycle.                                                                               |
| `bazel run //frontend/windows-winui:ao_winui_automation_probe -- --primary-play "C:\fixtures\private.wav"`                    | Modern primary Play (new row vs paused resume across Lists) and direct SMTC Play handler (`1 s..16 MiB` PCM `.wav`).                                                      |
| `bazel run //frontend/windows-winui:ao_winui_automation_probe -- --seek-steps "C:\fixtures\private.wav"`                      | Focused-window arrow-key step seeks, pre-play `00:00` disabled slider, and unknown-duration `--:--` deferred restore (`> 11 s`, `<= 16 MiB` PCM `.wav`).                  |
| `bazel run //frontend/windows-winui:ao_winui_automation_probe -- --seek-range classic\|modern "C:\fixtures\private.wav"`      | Coalesced UIA `RangeValue` seeks across bounds and interior targets (`> 11 s`, `<= 16 MiB` PCM `.wav`).                                                                   |
| `powershell.exe -NoProfile -Mta -File .\frontend\windows-winui\test\probe\WinUiAlbumColumns.ps1 -AppExe $app -SeedExe $probe` | Out-of-process UIA Album column visibility and empty-columns recovery across app restarts using disposable `--seed-album-columns` state.                                  |

MSVC supports ASan (`bazel test --config=asan --nocache_test_results //:asan_tests`),
not UBSan or TSan (`--config=tsan` and `--compiler clang` are rejected on
Windows). For audio-backend changes, run the opt-in WASAPI render probe on a
host with an active render endpoint and confirm in `test.xml` that the case ran
without skipping:

```bat
bazel test //core/audio:backend_test --test_filter="WasapiProvider - enumerates and renders through real endpoints" --test_output=all
```

## LLVM SDK and native lint tools

`script/ao/windows-llvm-sdk.json` pins the official LLVM archive, SHA-256, and
required files for `clang-format.exe` and `tool/lint/AobusClangTidy.exe` (a
statically linked host combining upstream and `aobus-*` checks because official
Windows `clang-tidy.exe` cannot load out-of-tree plugins; Bazel's SDK projection
also carries two pinned MSVC repairs on private header copies — moving
`Diagnostic.h`'s inline `takeClient()` below `DiagnosticConsumer`, and casting
`Module.h`'s `SubModules.size()` narrowing into its `StringMap<unsigned>` index —
until upstream fixes both).

`ao.bat setup deps` and `ao.bat setup llvm-sdk` verify and extract the archive
under `%LOCALAPPDATA%\Aobus\cache\llvm` using `llvm-<version>.lock` (wait for an
active installer to finish rather than deleting lock files). `ao.bat format`
invokes `clang-format.exe` directly without CMake or a Visual Studio shell.

`AOBUS_LLVM_SDK_CACHE_ROOT` relocates the managed cache. On an **offline
machine**, pre-extract the exact pinned archive (or copy a verified cache entry
retaining `.aobus-llvm-sdk-complete`) and set `AOBUS_LLVM_SDK_ROOT` to that
read-only directory.

LLVM 23's `LLVMSupport` references zlib and zstd for its compression layer, but
the distributed SDK links both statically and ships neither their bytes nor
resolvable linker tokens. The standalone host therefore links the import
libraries (`z.lib`, `zstd.lib`) from the governed vcpkg prefix — `zlib` and
`zstd` are declared for the `windows` platform in `config/vcpkg/vcpkg.json` —
and the lint actions resolve the runtime DLLs (`z.dll`, `zstd.dll`) through the
SDK runtime set on `PATH`.

## Troubleshooting

- **`vswhere` or toolset discovery failure:** Repair Visual Studio Build Tools
  against `config/windows-build-tools.vsconfig` (including
  `Microsoft.VisualStudio.Component.VC.Tools.x86.x64`); both `ao.bat` and
  `script\windows\start-msbuild-env.bat` share the same discovery check.
- **`llvm-<version>.lock` timeout:** Check for another active `setup deps` or
  `setup llvm-sdk` process before retrying; never delete lock or cache files
  while a writer may be running.
- **Passing `//core/audio:backend_test` with zero cases:** Both Windows backend probes
  are tagged `[.manual]`; always inspect `test.xml` or `--test_output=all` to
  confirm the named `WasapiProvider` case executed without skipping.
