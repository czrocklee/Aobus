---
id: development.dependency-governance
---

# Dependency version governance

This page explains how to identify the authoritative dependency input, inspect a
resolved dependency, and decide whether a pin belongs in the shared contract.
It also identifies binary-distribution checks that version acceptance does not
replace. Use the [dependency upgrade workflow](dependency-upgrade.md) to change pins.

## Policy goal

Aobus resolves native dependencies through different ecosystems:

- a pinned Nixpkgs package set on Linux;
- shared versioned vcpkg registries on macOS and Windows;
- a signed, exact NuGet closure for Windows App SDK/MSBuild dependencies; and
- managed Python environments for repository tooling.

Those ecosystems need not produce identical transitive graphs or binaries. The
contract instead aligns selected direct dependencies and behavior-affecting
capabilities, while preserving enough native identity to reproduce and audit
each platform's resolution.

Linux Nix is the normal lead resolver for routine updates, not the policy source
of truth. A resolved version becomes project policy only through an explicit
`config/dependency-contract.json` change and the affected native validation.

## Find the source of truth

Use the owner for the question being asked:

| Question                                                                                          | Owner                                                                                      |
| ------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------ |
| Accepted cross-platform C++/Windows SDK versions, capabilities, and temporary exceptions          | `config/dependency-contract.json`                                                          |
| Linux package-set revision and source hash                                                        | `config/nixpkgs.json`                                                                      |
| vcpkg registry snapshots                                                                          | `config/vcpkg/vcpkg-configuration.json`                                                    |
| vcpkg ports, features, and exact overrides                                                        | `config/vcpkg/vcpkg.json`                                                                  |
| macOS compiler, deployment target, and vcpkg tool archive                                         | `script/ao/macos-toolchain.json`                                                           |
| Windows tidy LLVM SDK version, archive SHA-256, and required files                                | `script/ao/windows-llvm-sdk.json`                                                          |
| CI Bazel remote-cache proxy version and artifact SHA-256, and its Windows WSL host rootfs SHA-256 | `script/ao/bazel-remote.json`                                                              |
| Bazel version                                                                                     | `script/ao/bazel-toolchain.json`, `.bazelversion`                                          |
| Buildifier formatter/linter version and native artifact SHA-256                                   | `script/ao/buildifier.json`                                                                |
| Prettier formatter, Node runtime, and managed artifact SHA-256                                    | `script/ao/prettier.json`                                                                  |
| GitHub Actions workflow linter (actionlint, with packaged ShellCheck/Pyflakes on Linux)           | `config/nixpkgs.json`                                                                      |
| WinUI NuGet closure and trusted source                                                            | `app/windows-winui/packages.config`, `app/windows-winui/NuGet.Config`                      |
| Python, Ruff, mypy, and documentation-parser policy                                               | `script/ao/toolchain.json`                                                                 |
| Accepted Python tooling and documentation-parser artifacts                                        | `script/ao/python-wheels.json`; the three `*-requirements.txt` files are generated from it |
| Installed native and test SDK manifests and hash inputs                                           | validated and reported by `./ao check deps`                                                |

Do not copy a current version from this guide. Read the owning file or a verified
build report.
The [Bazel build system](bazel.md) projects governed providers into
disposable imports and adds no independent version authority.
Its repository-time bootstrap enters the pinned Nix shell on Linux, allowing
Nix to realize missing pinned outputs. Native macOS and Windows discovery
instead validates ready, explicitly selected SDKs; repository fetch does not
install their producers, ports, base Python or SDKs. Its `config/bazel/dependencies.json` holds only
structural import contracts — static header and archive interface fallbacks,
exact library spellings and closure order, metadata-token preconditions, ABI
defines, and native repair entries — with no per-package accepted-version
entries. A version is accepted here, in the shared contract and resolver inputs; at
preparation time the observed provider is matched against its installed
headers, pkg-config metadata and tools, so an upgrade this policy accepts
passes the unchanged structural checks without a Bazel-side version edit.
Centralization alone is not a reason to promote more dependencies into the
shared contract. See [imported
interfaces](bazel.md#imported-interfaces-and-compilation) for the structural
checks applied to observed provider identity.

## Locating an existing dependency

Start with the checkout, target platform, configuration, and the build tree that
actually consumed the dependency. A native VM may own the provider even when
the source is mounted from another host.

1. Inspect the selected tree's provisioned SDK, the dependency report, and
   `build.log`. `./ao check deps` verifies and reports the actual installed
   native and test SDK manifests and their hash inputs; it does not install
   anything or search the host.
2. Identify the resolver in the table above and inspect the relevant resolver
   input or Bazel import declaration for the package or imported interface.
3. Ask that resolver for paths in the target environment. Linux inspection runs
   inside the pinned Nix shell. macOS and Windows C++ libraries normally come
   from the selected vcpkg installation and triplet. WinUI uses the governed
   NuGet closure; SDK and compiler paths come from the native toolchain.
4. Restrict searches to the resulting include, library, source, or installation
   directories. Do not recursively search `/`, unrelated home directories, or
   mounted storage as a fallback.
5. If the provider is absent, report the target, resolver, build tree, and paths
   checked, then follow the owning platform setup. Do not substitute an ambient
   package or change a pin merely to make discovery succeed.

## What belongs in the shared contract

The current governed dependency names and policies are enumerated by
`config/dependency-contract.json`; do not maintain a second list here. Promote
another dependency only when an explicit contract is cheaper and safer than
recurring diagnosis, for example when:

- observed API or behavior drift caused cross-platform failures;
- templates, macros, public types, or build options create ABI/ODR risk;
- the dependency is security-sensitive; or
- persisted or user-visible semantics depend on one implementation or data set.

A matching upstream version is not proof of build, ABI, or behavioral identity.
The Bazel structural import checks verify declared imported interfaces and
capabilities against the observed provider. Native reports
retain resolver evidence such as Nix output identities or vcpkg registry,
triplet, features, tool version, and `version#port-version`.

## Native resolution rules

### Linux

`shell.nix` imports the exact revision and hash in `config/nixpkgs.json` and
rejects ambient `NIX_PATH`, channel, or `PATH` packages as substitutes. Project
derivations remain governed by their own source hashes and the shared contract.
Nix evaluation also checks applicable Python, Ruff, mypy, Buildifier, Prettier,
and formatter Node pins. One package set supplies both the native dependencies and these tools,
so the native pin and the exact tool contracts are coupled: a package-set
change that moves a tool version must update the corresponding contract in
the same change, and a tool upgrade needs a package set that supplies it.
The standalone `check lint` workflow stage selects pinned actionlint through
`AO_NIX_ACTIONLINT`; the graph declares the same Nix provider. The package
includes ShellCheck and Pyflakes. `config/nixpkgs.json` is the sole version
authority, with no separate manifest, native installer, or setup command.

### macOS and Windows vcpkg

In the `config/vcpkg/` manifest root, `vcpkg-configuration.json` owns registry
identity; `vcpkg.json` owns requested ports, features, and any exact override.
macOS bootstraps the verified vcpkg archive in `script/ao/macos-toolchain.json`;
Windows uses Visual Studio's bundled vcpkg tool. The project triplets in
`config/vcpkg/triplets/` own platform linkage and deployment flags.

A package family that must remain coherent, such as split Boost ports, uses a
package-scoped registry rather than one top-level port override. An override
ignores other version constraints and therefore needs a reason and removal
condition in the upgrade review.

The default registry keeps its accepted `baseline` as the resolution floor
and may pin an immutable `reference` commit that supplies the official
version database. Exact manifest overrides then select specific official
recipes from that database — for example CLI11, Catch2, or the Windows host
`python3` build tool — without moving the baseline floor for every other
port. The host `python3` port is dependency-build tooling; it is not the
portal Python, which comes from the governed NuGet closure at the exact
`script/ao/toolchain.json` version.

Repository overlay ports are exceptional and temporary.

#### Temporary overlay ports

The `config/vcpkg/ports/stb` overlay is an active, short-lived exception to the
normal resolver order. The official vcpkg `stb` port at the approved baseline
installs `stb_image_resize2` v2.10, whose vertical edge-region calculation
triggers UndefinedBehaviorSanitizer. The overlay shadows the complete `stb`
port: its payload freezes every other header at that baseline's upstream source
revision while replacing only `stb_image_resize2.h` with the
source-hash-verified v2.18 revision already pinned by `shell.nix`. Future
changes to the official port recipe or its other headers are not inherited
while the overlay remains active.

When the overlay was adopted, the first five mechanisms in the
[dependency upgrade resolver order](dependency-upgrade.md#3-resolve-it-on-macos-and-windows)
were rejected for explicit reasons:

1. The approved default baseline contained only the affected v2.10 header.
2. A direct `version>=` constraint could not select the fixed revision because
   it was absent from the official `stb` versions database.
3. An exact manifest override had the same limitation.
4. A package-scoped official registry had no newer maintained `stb` port to
   select.
5. No maintained versioned custom registry supplied this header, and creating a
   permanent project registry for one temporary header replacement would add a
   second dependency authority without an independent contract.

`stb_image_resize2.h` exposes no version macro. Remove the overlay when the
selected official vcpkg port installs a header whose leading version banner is
v2.18 or newer and whose source contains the upstream edge-region fix. Remove
the stb overlay, its Bazel inputs, and its overlay-specific pin tests. If no
other overlay remains, stop passing its directory to vcpkg. In
`script/ao/portal/bazel_dependencies.py`, remove or replace the native version
check against the overlay port's `vcpkg.json`; keep the shared header API check
and its test. Verify the official port with the focused macOS ASan/UBSan
cover-art loader test, the Windows native TUI tests, and both platforms' full
checks. Do not let the overlay become an untracked fork or intentionally
change unrelated stb headers in its frozen payload.

The temporary [`ryml` overlay](../../config/vcpkg/ports/ryml/portfile.cmake)
is based on the port tree from the [pinned vcpkg baseline](../../config/vcpkg/vcpkg-configuration.json).
It retains the upstream source pin and native CMake packaging, including the
CMake fix. The macOS and Windows overlay applies the same
[scalar NUL patch](../../config/vcpkg/ports/ryml/escape-scalar-nul.patch) and
[alias expansion limit patch](../../config/vcpkg/ports/ryml/limit-alias-expansion.patch)
as [Linux Nix](../../shell.nix), in that order.
The official recipe does not provide these fixes. A baseline or registry pin,
minimum version, or exact override alone cannot select the required behavior;
a separate custom registry is not warranted for these temporary patches.

Reprovision the selected macOS and Windows SDKs with `setup deps` before
validation. The overlay's [`port-version`](../../config/vcpkg/ports/ryml/vcpkg.json)
distinguishes the revised recipe without changing the upstream source version.

Retire each patch only when the official providers meet its contract without
that patch on Linux, macOS, and Windows. Remove the overlay once neither patch
is needed:

- For [scalar emission](../system/persistence/yaml-adapter.md#tree-emission),
  run `//test:yaml_emission_test` and the affected Aobus consumer tests. The
  interoperability test reads actual writer output with Python's JSON decoder
  and test-only PyYAML. It distinguishes NUL from literal backslash-zero and
  checks tagged, aliased keys whose escaped form exceeds the simple-key limit
  in block and flow mappings. A RapidYAML-only round trip is not sufficient.
- For [bounded alias resolution](../system/persistence/yaml-adapter.md#alias-resolution),
  move [`RymlAdapter.cpp`](../../lib/utility/RymlAdapter.cpp) from the patch's
  `resolve_with_budget()` API to the replacement bounded API. Verify that the
  provider still charges the caller's budget inside the resolver before each
  copy. Run the adapter and library import regressions in `//test:utility_test`
  and `//test:runtime_test`; confirm that valid aliases and merges still work
  within the budget and excessive expansion is rejected.

### Windows App SDK and C++/WinRT

WinUI's top-level package versions are governed by the shared contract. The
checked-in NuGet files own the exact transitive closure, source mapping, and
required repository signatures. Dependency verification inspects restored
archive identity.

The Windows App Runtime is host state, not the NuGet development closure. Its
identity, installer URL, and SHA-256 are governed separately, and setup also
checks Microsoft Authenticode. The runtime `version` pins that installer and is
the minimum accepted host package version, not an exact installed-version
requirement: Microsoft services framework packages within the same family.
Host detection selects the highest healthy, current-user-registered version
in the governed Microsoft package family and architecture. See
[WinUI setup](windows.md#build-and-run-winui) for the native commands.

### Repository tooling

`script/ao/toolchain.json` is policy. Linux and Windows match its exact Python,
Ruff, and mypy versions. macOS matches Ruff and mypy exactly but accepts the
contracted Homebrew Python major/minor rather than an exact patch.
Linux uses the pinned Nix environment. Windows uses Visual Studio's vcpkg to
fetch the NuGet tool, then NuGet's `python` package for portal CPython; the
manifest's `python3` host port is separate dependency-build tooling. macOS uses
Homebrew base Python. Bazel tests use the governed base on both native hosts;
the portal can independently prepare a managed tooling venv. See the
[Windows](windows.md#prerequisites) and [macOS](macos.md#host-setup) guides for
host prerequisites.

Buildifier is governed separately by `script/ao/buildifier.json`: an exact
version and hash-pinned official macOS/Windows artifacts. Linux selects the
matching package from pinned Nixpkgs through `AO_NIX_BUILDIFIER`, not `PATH`.
Native hosts cache it under their Aobus state root's `tools/buildifier/` and
validate both SHA-256 and version on every use; an existing damaged entry fails
rather than falling back or silently repairing it. Format and lint require a
ready Buildifier for Bazel files. If it is missing, run `./ao setup buildifier`
(`ao.bat setup buildifier` on Windows). A Bazel-only scope needs no C++ SDK.
See [Starlark hygiene](linting.md#bazelstarlark-hygiene)
and [workflow lint](linting.md#github-actions-workflow-lint).

Prettier and its Node runtime are governed by `script/ao/prettier.json`.
Linux selects the matching Nix formatter through `AO_NIX_PRETTIER`, with the
contracted Node provider. Native macOS/Windows and
[documentation-only CI](ci.md#ci-routing)
use the hash-verified Node and Prettier archives in managed tool state, without
npm install or checkout-local `node_modules`. Manifest digests verify freshly
extracted and cached files before execution; receipts record provenance, not
trusted hashes. Formatting requires a ready bundle. If it is missing, run
`./ao setup prettier` (`ao.bat setup prettier` on Windows). See
[authored-text formatting](linting.md#authored-text-formatting) for scope and options.

Python checks and formatting derive their language target from the Python
major/minor in `script/ao/toolchain.json`; `pyproject.toml` owns formatting,
lint and type-checking policy, not another Python version selection.

#### Python wheel sources and fetches

[`script/ao/python-wheels.json`](../../script/ao/python-wheels.json) is the
artifact catalog: reviewed wheel filenames, PyPI URLs, SHA-256 digests and
platform selections. Standalone portal commands and documentation-only CI use
its [generated pip locks](dependency-upgrade.md#updating-python-ruff-mypy-or-the-documentation-parser),
not a second set of pins. The native locks include the shared documentation
lock; the managed venv fingerprint includes those locks, the canonical base
installation and the actual Python version. An explicit pure-Python wheel is
still hash-locked; it does not imply compiled-native performance.

Bazel reads the catalog directly. The documentation check needs only the two
parser wheels as runfiles. Linux Ruff and mypy use the pinned Nix wrappers. On
macOS and Windows, Bazel selects checker wheels for the admitted interpreter's
process architecture and includes the parser wheels so mypy can check the
portal's imports. Bazel's downloader verifies their hashes and stages
an on-disk wheelhouse. Pip checks wheel compatibility and installs from that
wheelhouse with no index, no dependency downloads and required hashes; an
offline `pip check` then validates the installed dependencies. The checker
payload is separate from the portal venv.

A cold Bazel fetch may need network access. Before disconnecting, populate
Bazel's repository cache or pass `--distdir=/path/to/wheels` to native Bazel
with the required wheels under their original filenames. Configure proxies
for the Bazel process and mirror rewrites through `--downloader_config`;
mirrored bytes must match the pinned hashes. Bazel's offline pip stage does
not make an uncached Bazel fetch, Nix realization or host setup offline.
Native portal bootstrap uses its own
pip cache and pip index/proxy configuration, not Bazel's downloader. To reuse
an explicitly prefetched directory, give Bazel `--distdir`. For the native
portal, set `PIP_NO_INDEX=1` and point `PIP_FIND_LINKS` at the same absolute
directory. Keep the original wheel filenames. Pip still requires the
locked hashes; this covers wheel installation only, not base Python or SDK
setup.

#### Ready host tools in Bazel

Formatter and workflow repositories publish `command.json` with admitted
absolute executable paths or an unavailable diagnostic. They watch the host
inputs used to admit each tool, including selected files and any relevant
directories or tool trees; they do not copy or declare the installed formatter
trees as runfiles. The checks run against the live checkout on the local
host, not on a remote executor. A missing optional tool can leave the
repository loadable, but a check that needs it fails rather than installing
or repairing it. The actionlint repository can also load on non-Linux hosts
without an executable; the workflow check itself remains Linux-only.
Keep the selected tools, SDK and runtime available while checks run.

## Enforcement

The normal enforcement path is:

1. the native bootstrap validates its applicable tool contract;
2. the Bazel repository rules admit the installed providers against
   `config/dependency-contract.json`, rejecting expired exceptions and checking
   versions, interfaces, and capabilities;
3. `./ao check deps` checks the installed native and test SDK manifests and
   hash inputs against current source inputs; and
4. `./ao check` gates configured dependency admission as part of completion.

Reports are build artifacts, not source files. Preserve before/after reports as
CI or review evidence for dependency changes; summarize governed changes rather
than pasting the complete transitive graph into a pull request.

## Temporary exceptions and security response

Silent skew is not allowed. A temporary platform exception is a narrow entry in
`config/dependency-contract.json` naming one dependency and platform, allowed
version, technical reason and risk, owner, issue, creation and expiry dates,
and exit condition. Expiry is a UTC calendar date and fails closed. A normal ecosystem
availability exception should not exceed 30 days; security-driven skew should
normally reconcile within 14 days unless security policy is stricter.

Security response need not wait for the routine Nix lead order. Land the fix on
the first viable platform, then update the contract or add a bounded exception
for a lagging platform with compensating controls. Emergency work still uses
immutable sources and hashes and runs the minimum clean build and smoke tests.

Atomicity means the default branch remains in one verifiable state. A normal
governed update changes policy and every affected resolver path together; a
security-first update may use the bounded exception mechanism. It does not mean
unrelated tool updates or formatting changes belong in the same change.

## Binary distribution

A development executable or application bundle is not automatically a complete
release package. Check the actual incorporated libraries, copied runtime files
and assets, not every dependency used by build tools. Include the project's
[MIT notice](../../LICENSE), applicable third-party notices and the
[brand notice](../../asset/brand/LICENSE.txt) when its assets are bundled; verify
redistribution terms for the selected SDK/runtime payloads.

The native macOS triplet links mpg123 statically; the reviewed Windows SDK
links it dynamically. The existing
[LGPL distribution boundary](windows.md#distribution-and-storage-boundaries)
also applies to macOS binaries: choose and validate a compliance route before
publishing. A successful build or public application source alone does not
establish usable library modification/relinking materials.

FDK-AAC has separate obligations. Its [NOTICE](https://gitlab.freedesktop.org/wtaymans/fdk-aac-stripped/-/raw/9896ddc0d08bb3f764f01d5e372bec1c068ad8f5/NOTICE)
requires the complete license text with binary distributions and free
availability of the complete codec source and modifications to recipients;
it grants no patent license. The manifest does not request the vcpkg port's
`he-aac` feature; the current registry's default uses a stripped fork, whereas
Linux selects upstream FDK-AAC through `shell.nix`. Verify the actual installed
source, patches and features rather than inferring either universal HE-AAC
support or patent clearance. Preserve those inputs for the selected release and
qualify unresolved licensing or patent questions before distribution.

## Non-goals

This policy does not require identical transitive graphs, compare vcpkg port
revisions with Nix package metadata, promise cross-OS ABI or bit-for-bit binary
identity, govern every dependency, or require a particular CI provider.
