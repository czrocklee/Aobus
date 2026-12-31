# Dependency version governance

Aobus aligns direct dependencies and behavior-affecting capabilities across
Linux Nix (`shell.nix`), macOS and Windows vcpkg (`config/vcpkg/`), Windows App
SDK NuGet (`frontend/windows-winui/packages.config`), Bazel build rules
(`MODULE.bazel`), and repository Python/formatter tools. Use `./ao check deps`
(`ao.bat check deps` on Windows) to validate and inspect installed SDK manifests
and digests; follow [dependency upgrade](dependency-upgrade.md) to change pins.

## Find the source of truth

| Surface                                                                        | Authoritative file(s)                                                                        |
| ------------------------------------------------------------------------------ | -------------------------------------------------------------------------------------------- |
| Cross-platform C++/Windows SDK versions, capabilities, and exceptions          | `config/dependency-contract.json`                                                            |
| Linux Nixpkgs snapshot and local source-hashed derivations                     | `config/nixpkgs.json`, `shell.nix`                                                           |
| vcpkg default/scoped registries, ports, features, and overrides                | `config/vcpkg/vcpkg-configuration.json`, `config/vcpkg/vcpkg.json`, `config/vcpkg/triplets/` |
| Bazel build-rule modules, local patches, and test-only sdist pins              | `MODULE.bazel`, `MODULE.bazel.lock`                                                          |
| Structural C++ import closures, ABI defines, and metadata repairs              | `config/bazel/dependencies.json` (no accepted-version table)                                 |
| Bazel executable version                                                       | `.bazelversion`, `script/ao/bazel-toolchain.json`                                            |
| macOS LLVM toolchain archive pins, deployment target, and vcpkg source archive | `script/ao/macos-toolchain.json`                                                             |
| macOS LLVM toolchain archive source, revision, and build recipe                | `script/ao/macos-llvm-toolchain.json`, `script/ao/macos-llvm-build.sh`                       |
| Windows LLVM SDK archive, SHA-256, and required files                          | `script/ao/windows-llvm-sdk.json`                                                            |
| Buildifier and Prettier/Node runtime versions and digests                      | `script/ao/buildifier.json`, `script/ao/prettier.json`                                       |
| WinUI NuGet closure, signer fingerprints, and source mapping                   | `frontend/windows-winui/packages.config`, `frontend/windows-winui/NuGet.Config`              |
| Python, Ruff, mypy, Markdown and YAML parser versions and wheel digests        | `script/ao/toolchain.json`, `script/ao/python-wheels.json` (`*-requirements.txt` generated)  |
| Installed native/test SDK admission and input digests                          | `./ao check deps` (`--config fastbuild\|debug\|release`, `--json <path>`)                    |

Linux Nix is the routine lead resolver for updates, but a resolved version
becomes policy only when `config/dependency-contract.json` is updated explicitly.
Promote a monitor-only dependency into `config/dependency-contract.json` only
when cross-platform API/behavior drift, header ABI/ODR coupling, security
exposure, or persisted/user-visible semantics justify an explicit pin.

To inspect a resolved dependency, run `./ao check deps` against the consuming
build tree and query the owning resolver (`shell.nix`, the tree's
`vcpkg_installed` triplet, or the restored NuGet closure) rather than searching
`/` or substituting ambient host packages.

## Native resolution rules

### Linux (`shell.nix`)

`shell.nix` fetches the exact `config/nixpkgs.json` tarball hash, overrides
source-hashed packages (`lmdb`, `fast-float`, `lexy`, `fakeit`, `stb`, `spdlog`,
`cli11`, `rapidyaml`, `ftxui`), and asserts exact version parity with
`script/ao/{toolchain,bazel-toolchain,buildifier,prettier}.json`. Moving
`config/nixpkgs.json` across a tool version change requires updating the
corresponding tool contract and cross-platform locks in the same change. Linux
workflow lint consumes `actionlint` (with packaged ShellCheck and Pyflakes) from
this same Nix set ([workflow lint](linting.md#github-actions-workflow-lint)).

Linux audio links libdbus directly so its global locks and caches survive
PipeWire context teardown. With PipeWire 1.6.11 and libdbus 1.16.2, unloading
PipeWire's realtime module and SPA D-Bus plugin after portal or RTKit access
can orphan those allocations ([PipeWire #5558](https://gitlab.freedesktop.org/pipewire/pipewire/-/issues/5558),
[D-Bus #495](https://gitlab.freedesktop.org/dbus/dbus/-/issues/495)). The audio backend cannot call
[`dbus_shutdown()`](https://dbus.freedesktop.org/doc/api/html/group__DBusMemory.html)
on behalf of other process users.

Before removing the direct dependency, test without it on a host where the
process cannot set realtime scheduling directly, so PipeWire tries the portal
or RTKit. Run `bazel test --config=asan --nocache_test_results //:audio_tests //core/audio:backend_test`
and confirm the leak on the affected versions above before repeating the same
check with the candidate versions. Retire the Linux CI linkage check together
with the direct dependency.

### macOS and Windows vcpkg

`config/vcpkg/vcpkg-configuration.json` pins the default `baseline` floor, an
optional immutable `reference` commit supplying newer official version-database
recipes for targeted overrides, and package-scoped registries for split families
such as `boost*` / `vcpkg-boost`. `config/vcpkg/vcpkg.json` declares ports,
features, and exact overrides (which ignore other constraints and require an
explicit removal condition). Windows host `python3` in `vcpkg.json` is port-build
tooling only, separate from the portal's NuGet CPython.

#### Temporary overlay ports

Repository overlays under `config/vcpkg/ports/` are short-lived exceptions:

- **`config/vcpkg/ports/cli11`:** Both providers patch CLI11 2.7.2. Retire each
  patch when `//frontend/cli:cli_test` verifies its contract without it on both
  providers. For patches used by the TUI, also verify the startup-option cases in
  `//frontend/tui:library_startup_test` on Linux, macOS, and Windows. Remove the overlay
  and SDK revision check with the last patch.
  - `dotted-option-selection.patch` applies the fix proposed in
    [CLI11 #1527](https://github.com/CLIUtils/CLI11/pull/1527) to prevent repeated
    command callbacks and duplicate writes. On upgrade, verify that
    [dotted options alone](https://github.com/CLIUtils/CLI11/issues/1529) remain
    usage errors: Aobus distinguishes selected subcommands from parsed ones.
  - `reject-empty-attached.patch` lets the CLI reject `--title=` before it can
    consume `--dry-run` ([CLI11 #1531](https://github.com/CLIUtils/CLI11/issues/1531)).
    It also rejects mixed Windows separators so dotted options cannot store
    a rewritten value or consume the next argument in an immediate callback.
    The TUI opts in so `--library=` cannot consume `--database`, and a missing
    option value cannot consume another startup option such as `--help` or a
    Windows-style name. GTK keeps CLI11's default. Accepting `--title=` as an
    empty string would clear titles on previously invalid invocations;
    preserve the [CLI rejection rule](../reference/cli/command.md#command-inventory)
    when replacing the patch. The CLI checks separate required values before
    consumption: `--name --database=db` must fail, while the attached value
    in `--list.create.n=--database=db` must remain literal even when the
    parser rewrites the dotted short option. The TUI must still accept
    option-like literal paths such as `--config -store` and
    `--config ./--help`, as well as attached values such as
    `--config=--help`. Check that `--` returning to a parent still permits
    help but cannot switch libraries, and that a root `--` cannot hide
    commands from validation. A vector delimiter or a literal `--` in a
    credit must not trigger these checks.
  - `disable-vector-escape.patch` keeps CLI and TUI paths and CLI manifest
    URIs literal. On upgrade, verify that `[[aabb]]` selects that name, not
    `[ab]`, for positional, attached and separate arguments and `AOBUS_ROOT`.
    A single `{}` or `%%` is a valid path, but a duplicate path option with
    those two values must fail rather than pass as an empty vector.
- **`config/vcpkg/ports/stb`:** Replaces `stb_image_resize2.h` v2.10 (which
  triggers UBSan in vertical edge-region math) with the hash-verified v2.18
  header already pinned in `shell.nix` while freezing other `stb` headers at the
  baseline revision. Retire the overlay, its Bazel inputs, and its overlay
  version check when the official vcpkg `stb` port ships `stb_image_resize2.h`
  v2.18+ with the edge-region fix, and verify with macOS ASan/UBSan cover-art
  tests and full macOS/Windows gates.
- **`config/vcpkg/ports/ryml`:** Applies `escape-scalar-nul.patch` and
  `limit-alias-expansion.patch` (matching `shell.nix`). The emitter patch adapts
  the JSON and YAML escapes from [#732](https://github.com/biojppm/rapidyaml/pull/732)
  and [#737](https://github.com/biojppm/rapidyaml/pull/737), and explicit key
  placement from [#752](https://github.com/biojppm/rapidyaml/pull/752), to the
  0.16.0 Tree emitter. It also preserves JSON key spelling, handles long quoted
  keys and forces escapes even for preselected scalar styles, tabs and Unicode
  line breaks. Retire each patch only when official providers satisfy the
  [managed YAML contracts](../system/persistence/managed-files.md) across all
  three hosts: verify key spelling and control-character escaping with
  `//core/utility:yaml_emission_test` (using independent JSON/PyYAML parsing) and
  bounded alias budgets in `core/utility/src/RymlAdapter.cpp` with
  `//core/utility:utility_test` and `//app/runtime:runtime_test`. Remove the SDK
  revision check with the last patch.
- **`config/vcpkg/ports/ftxui`:** Applies two patches, matching `shell.nix`.
  `idle-timeout.patch` reports each idle millisecond to the terminal input
  parser once. FTXUI 7.0.3 passes the whole idle time on every poll and the
  parser adds the values up, so the TUI's frequent turns would end the 50 ms
  `Escape` disambiguation early and split escape sequences or UTF-8 characters
  that arrive over several reads. `consecutive-escape-sequences.patch`
  backports upstream #1345, without which an `Escape` still pending when a
  mouse report arrives turns that report into text. Retire each patch when an
  FTXUI release carries its fix and both Nixpkgs and the vcpkg baseline ship
  that release; verify with the split-input cases in `//frontend/tui:tui_test` on Linux
  and macOS. Retire the overlay's revision check in
  `script/ao/portal/bazel_dependencies.py` with the overlay.

Version contracts ignore the vcpkg port revision. On Windows and macOS, SDK
admission therefore checks `cli11`, `ftxui` and `ryml` against their overlay
versions and port revisions, and `stb` against its overlay version string.
When changing a patch without changing the upstream version, bump the port
revision so the check rejects SDKs built with the previous patch.

After an overlay change, rerun `./ao setup deps` (`ao.bat setup deps` on
Windows) for each [build tree](build.md#managed-build-trees) that uses the SDK.
Use the same `--path` or `--config` you used to provision it. If you selected
an external prefix, update that SDK or point the build at a compatible one.

### Windows App SDK and Runtime

`config/dependency-contract.json` pins top-level Windows App SDK and C++/WinRT
versions while `frontend/windows-winui/packages.config` locks the full signed
transitive NuGet closure. The host Windows App Runtime installer URL, SHA-256,
and minimum four-part version are governed separately; `ao.bat check winui`
accepts higher serviced versions registered for the current user in the same
Microsoft package family and architecture.

## Repository tooling

`script/ao/toolchain.json` pins exact Python, Ruff, mypy, Markdown and YAML parser
versions on Linux and Windows; macOS matches Ruff, mypy, and parser versions
exactly while accepting the contracted Homebrew Python major/minor.
`pyproject.toml` configures Ruff and mypy rules from that target version.

Buildifier (`script/ao/buildifier.json`) and Prettier + Node
(`script/ao/prettier.json`) come from `shell.nix` on Linux and from
SHA-256-verified archives under `<state-root>/tools/` on macOS and Windows,
prepared explicitly via `setup buildifier` and `setup prettier` ([linting](linting.md),
[authored-text formatting](linting.md#authored-text-formatting)).

### Python wheel sources and fetches

`script/ao/python-wheels.json` locks PyPI wheel filenames, URLs, and SHA-256
digests; `script/ao/generate_python_requirements.py` generates the three
`*-requirements.txt` pip locks from it. Bazel reads `python-wheels.json`
directly to stage an offline hash-checked wheelhouse for documentation and
macOS/Windows Python checks, separate from the portal's managed venv.

For offline preparation, prefetch the original wheel filenames into one local
directory and pass `--distdir=/path/to/wheels` to Bazel, or set
`PIP_NO_INDEX=1` and `PIP_FIND_LINKS=/path/to/wheels` for the portal venv.

### Ready host tools in Bazel

`@aobus_actionlint`, `@aobus_buildifier`, `@aobus_clang_format`, and
`@aobus_prettier` watch and invoke ready host-installed executables against the
local checkout rather than bundling tool trees into runfiles. Missing tools
leave the repository loadable for unrelated targets and fail closed when a
formatting or lint check requests them.

## Temporary exceptions and security response

Platform version skew is forbidden without a bounded exception in
`config/dependency-contract.json` recording a unique ID, dependency, platform,
allowed version, technical reason, owner, issue, creation date, UTC expiry date,
and exit condition. Expired entries fail `./ao check deps` and repository
admission. Keep availability exceptions within **30 days** and security-skew
exceptions within **14 days**; security fixes land on the first viable platform
immediately using immutable hashes rather than waiting for Nix lead order.

## Binary distribution

Before distributing binaries or bundles on any platform, audit actual linked
libraries, staged runtime DLLs, and bundled assets:

- Include the repository `LICENSE` (MIT), third-party notices, and
  `asset/brand/LICENSE.txt` whenever brand assets are bundled.
- **mpg123 (LGPL-2.1):** Linked statically on macOS and dynamically on Windows.
  Publishing binaries requires a validated LGPL-2.1 section 6 compliance package
  enabling recipients to modify `mpg123` and relink Aobus.
- **FDK-AAC:** Include the full upstream `NOTICE` text, make complete codec
  source and modifications freely available to recipients, and account for its
  explicit non-grant of patent licenses (`vcpkg.json` leaves `he-aac` disabled
  on the stripped port, whereas `shell.nix` builds upstream `fdk_aac`).
