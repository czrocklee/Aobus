---
id: development.dependency-upgrade
---

# Dependency upgrade workflow

This document is the contributor procedure for changing Aobus dependency and
development-tool pins. The governing policy is described in
[dependency governance](dependency-governance.md).

Run every command from the repository root. Ordinary builds/tests/runs use
pinned native Bazel with the [native SDK setup](bazel.md#direct-bazel-without-the-portal).
Project commands use `./ao` on Linux/macOS and `ao.bat` on Windows. Read
[macOS development](macos.md) or [Windows development](windows.md) before using
the corresponding native host.

## Before starting

Classify the change:

1. Nixpkgs batch update;
2. one governed C++ dependency;
3. a monitor-only dependency;
4. Python/Ruff/mypy tooling;
5. emergency security update.

Do not combine unrelated classes merely because they all contain version
numbers. In particular, a Ruff update and a Boost update should normally be
separate pull requests.

Capture the current state before editing:

```bash
./ao check --extend
./ao check deps --json /tmp/aobus-dependencies-before.json
```

Run that sequence on each affected native host. Keep platform reports distinct,
for example `/tmp/aobus-dependencies-linux-before.json` and
`/tmp/aobus-dependencies-macos-before.json`.

On Windows:

```bat
ao.bat check --extend
ao.bat check deps --json %TEMP%\aobus-dependencies-before.json
```

The report embeds the native and test SDK manifests: each records the admission
configuration (platform, Debug/Release configuration, linkage, provider name and
version with hashed evidence), the admitted packages and their interfaces, and
the verified digest of every recorded native input. Package versions live in the
hashed provider identity inputs, not as report fields. Do not infer the old
graph from a new lockfile after the update.

## Updating Nixpkgs

1. Select the intended Nixpkgs revision for Linux.
2. Update the revision, ref, and source hash in `config/nixpkgs.json`.
3. Compute the unpacked tarball hash rather than copying an unverified value:

```bash
nix-prefetch-url --unpack \
  https://github.com/NixOS/nixpkgs/archive/<revision>.tar.gz
```

4. Review the selected package versions before entering the new environment through `./ao`.
   Evaluation fails early if the package set no longer provides the exact Python, Ruff, mypy, Bazel, or Buildifier versions from the toolchain contracts.
   One package set supplies the native dependencies and these tools together: either keep the current Nixpkgs pin, or update the affected tool contracts deliberately in the same change together with their cross-platform locks; do not bypass the assertions.
5. Build and generate the new dependency report:

```bash
./ao check --extend --clean
./ao check deps --json /tmp/aobus-dependencies-after.json
```

6. Run the clean build, dependency report, and gate on Linux.
7. Review every governed dependency change. The Nix result is a candidate; it
   changes policy only when `config/dependency-contract.json` is edited explicitly.
8. Review monitor-only changes for API, security, license, patch, and build-option
   risk even though version skew is not a hard failure.

If the Nixpkgs batch changes too many independent high-risk inputs, reduce the
revision jump or split targeted package changes from the package-set update.

## Updating a governed C++ dependency

### 1. Change the contract deliberately

Update the dependency's policy in `config/dependency-contract.json`. State whether the
policy remains exact or changes to a bounded range. Do not broaden a range only
to make CI green.

### 2. Resolve it on Linux

Normally the accepted version comes from the pinned Nixpkgs package. If the
package set cannot supply the accepted version, either retain the current
contract or add a targeted, source-hash-verified Nix override. Do not use an
ambient package outside `shell.nix`.

Resolve and report the dependency against `config/nixpkgs.json`.

### 3. Resolve it on macOS and Windows

Use the least forceful shared vcpkg mechanism that preserves the contract:

1. an approved default registry baseline;
2. a direct `version>=` constraint when a minimum is sufficient;
3. a top-level override for a single exact port;
4. a package-scoped registry for a coherent package family;
5. a versioned custom registry when the official registry lacks a maintained
   version;
6. a repository overlay port only as a short-lived emergency measure.

When an exact override needs an official recipe newer than the accepted
default baseline, pin the default registry's immutable `reference` commit
whose version database carries that recipe, keep the baseline floor
unchanged, and confine the change to the overridden ports; see
[dependency governance](dependency-governance.md#macos-and-windows-vcpkg).

When the default registry baseline changes, update the vcpkg revision, archive
URL, and verified archive SHA-256 in `script/ao/macos-toolchain.json` in the
same change. Manually verify that the macOS tool revision equals the default
registry baseline in `config/vcpkg/vcpkg-configuration.json`. Compute the archive
hash from the downloaded bytes with `shasum -a 256`; do not copy an unverified digest.

### Recovering a regenerated macOS vcpkg archive

GitHub generates commit archives on demand. The files for a commit remain
stable, but the compressed archive bytes may be regenerated differently and
invalidate the SHA-256 recorded in `script/ao/macos-toolchain.json`.
The mismatch must remain a hard failure until the new archive is independently
verified against the pinned Git commit.

Use a scratch directory outside the repository and substitute the revision and
URL already recorded in the macOS lock:

```bash
AOBUS_VCPKG_AUDIT="$(mktemp -d)"
AOBUS_VCPKG_REVISION="<revision>"
AOBUS_VCPKG_URL="<archiveUrl>"
git init "$AOBUS_VCPKG_AUDIT/repository"
git -C "$AOBUS_VCPKG_AUDIT/repository" remote add origin https://github.com/microsoft/vcpkg
git -C "$AOBUS_VCPKG_AUDIT/repository" fetch --depth=1 origin "$AOBUS_VCPKG_REVISION"
test "$(git -C "$AOBUS_VCPKG_AUDIT/repository" rev-parse FETCH_HEAD)" = "$AOBUS_VCPKG_REVISION"
mkdir "$AOBUS_VCPKG_AUDIT/expected" "$AOBUS_VCPKG_AUDIT/actual"
git -C "$AOBUS_VCPKG_AUDIT/repository" archive FETCH_HEAD \
  | tar -xf - -C "$AOBUS_VCPKG_AUDIT/expected"
curl --fail --location --output "$AOBUS_VCPKG_AUDIT/vcpkg.tar.gz" "$AOBUS_VCPKG_URL"
tar -xzf "$AOBUS_VCPKG_AUDIT/vcpkg.tar.gz" \
  --strip-components=1 -C "$AOBUS_VCPKG_AUDIT/actual"
git diff --no-index --no-ext-diff --exit-code \
  "$AOBUS_VCPKG_AUDIT/expected" "$AOBUS_VCPKG_AUDIT/actual"
shasum -a 256 "$AOBUS_VCPKG_AUDIT/vcpkg.tar.gz"
```

Only after the tree comparison succeeds may the archive SHA-256 change without
changing the pinned revision. Preserve the old cached archive as review
evidence, explain why the upstream bytes changed, then run clean macOS Debug
and Release gates plus `./ao check deps`. A project-controlled immutable
release asset may replace the generated URL in a later change, but an unhashed
Git clone is not an equivalent supply-chain check.

An override ignores other version constraints. Every new override needs a
reason and an exit condition in the pull-request description. Remove an
override when the normal baseline satisfies the contract. The active `stb`
overlay has additional source and native-check retirement requirements in
[dependency governance](dependency-governance.md#temporary-overlay-ports).

### Boost

Do not pin only one `boost-*` port. Boost is split into many vcpkg ports, and a
single override can create a mixed release family. Update the Boost-scoped
registry baseline in `config/vcpkg/vcpkg-configuration.json` to a vcpkg commit whose baseline
contains the contracted Boost release for all selected ports. Keep the scoped
package selection broad enough for `boost*`, `boost-*`, and the `vcpkg-boost`
helper used by current releases.

Verify all Boost library ports installed for Aobus, not only `boost-headers`.
Record recipe helpers such as `vcpkg-boost`, but do not compare their independent
version schemes to the Boost release number.

### Windows App SDK and C++/WinRT

For Windows App SDK or C++/WinRT upgrades:

1. Select the exact top-level releases in `config/dependency-contract.json`.
2. Regenerate `app/windows-winui/packages.config` with every transitive NuGet
   package and exact version; do not leave transitive selection to an IDE.
3. Confirm `NuGet.Config` still contains the current official nuget.org
   repository signer fingerprints and source mapping.
4. Update the Windows App Runtime identity, installer URL, and SHA-256 in the
   contract when the SDK requires a new runtime.
5. Run `ao.bat check winui`, explicitly reprovision the selected SDK, then
   `ao.bat check --extend --clean`, dependency verification for the configured trees,
   and an interactive RDP smoke launch of
   `bazel run //app/windows-winui:aobus-winui`. The clean build exercises the application
   target; the probes are `testonly` and `manual`, so the shipping and default build
   selections structurally exclude them. `check` builds all eight native probes and
   runs the two console checks; GUI probes remain manually entered.

The NuGet package graph and installed Windows App Runtime are related but
separate. Updating one without auditing the other is incomplete.

### FTXUI and other single ports

An exact override is acceptable when the target version exists in the selected
registry versions database. Use the version scheme declared by the port, such
as `version-semver` for FTXUI.

### fast_float

Treat the fast_float version and decimal-conversion behavior as one contract.
Update its exact version in `config/dependency-contract.json`, its source tag and hash
in `shell.nix`, and the shared vcpkg resolution together. Run
`bazel test //test:utility_test --test_filter="FromChars - *"` on Linux,
macOS, and Windows, including representable subnormals,
true underflow and overflow, unchanged output on errors, and ties-to-even
rounding. Do not replace those cases with performance-only evidence.

### LMDB

Treat the LMDB release as the library's storage format, not only as an API.
LMDB 1.0 changed the data and lock file formats and cannot open an environment
written by 0.9, so every platform moves together and a format change needs an
explicit migration decision. Update its exact version in
`config/dependency-contract.json`, its source tag and hash in `shell.nix`, and the
vcpkg resolution together. Nixpkgs still packages 0.9, so the Linux derivation
builds the same GitHub archive the vcpkg port verifies; compare the archive's
SHA-512 with the port's before accepting a new hash. The contract checks the
imported LMDB interface both resolvers feed. Run the complete native gate
(`./ao check --extend` on Linux and macOS, `ao.bat check --extend` on Windows) so LMDB primitives,
library/storage consumers, and frontend library consumers are covered together.

### spdlog

Treat the spdlog version and formatting backend as one contract. A matching
version is insufficient unless the installed SDK metadata and dependency
verification also confirm `SPDLOG_USE_STD_FORMAT` and reject
`SPDLOG_FMT_EXTERNAL`.

### ICU

Treat ICU data behavior as part of the governed capability contract, not only as a library version and imported interface.
An ICU upgrade must run the Unicode, catalog, collation, and completion-transliteration fixtures on Linux, macOS, and native Windows.
In particular, rebaseline the fixed Kana and explicitly Mandarin Han aliases because transform output can change with ICU data even when the Aobus source is unchanged.

Run the Release performance review on Linux and native Windows, run the macOS
Release gate, and compare first-use transform construction, the 50,000-track
ASCII snapshot, the 5,155-track CJK-heavy snapshot, and the four cached lookup
shapes where performance baselines exist.
Keep `script-transliteration` declared in `config/dependency-contract.json`, and exercise both lazy transform constructors so a missing packaged transform is not mistaken for a valid imported interface.

## Updating Python, Ruff, mypy, or the documentation parser

`script/ao/toolchain.json` is the version policy source.

1. Update the intended exact versions there.
2. If the Python major/minor changes, update both `pythonFormula` and
   `pythonMajorMinorVersion` in `script/ao/macos-toolchain.json`. The portal
   tests require them to match the major/minor selected by
   `script/ao/toolchain.json`; a patch-only Python update leaves the Homebrew
   lock unchanged.
3. Update `script/ao/python-wheels.json` with the required parser and native
   checker wheels, including the native transitive dependencies. Use the
   [maintainer resolution workflow](#resolving-wheel-candidates-with-uv) to
   identify candidates for Windows x86_64 and macOS x86_64 and arm64. Record each
   original filename, official PyPI URL and SHA-256 computed from the wheel
   bytes, not from an unverified listing. Keep the selected wheels compatible
   with the contracted Python ABI and target platform.
4. Run `python3 script/ao/generate_python_requirements.py` with the governed
   Python and review all three generated `*-requirements.txt` files. Do not
   edit them by hand. Add `--check` to compare the checked-in files without
   rewriting them; the repository tooling tests verify the catalog and locks.
5. Ensure the pinned Linux Nixpkgs set — or a targeted Nix derivation —
   supplies the same exact versions. Because one package set feeds the native
   dependencies too, this may couple the tool upgrade to a native pin move,
   which then follows the [Nixpkgs update](#updating-nixpkgs) validation.
   macOS must match Ruff and mypy but remains outside the exact Python
   patch-level contract.
6. Run the complete check, including each host's compatible tooling tests:

```bash
./ao check --extend
```

```bat
ao.bat check --extend
```

Use the [standalone tooling suite](test/test-suite.md#tooling-and-lint-fixtures)
while iterating. A lock check does not prove that wheels install and run on
all affected hosts.

7. Review new Ruff diagnostics and mypy behavior as policy changes. Keep the
   pin change and any large mechanical cleanup in distinct, understandable
   commits.

Do not change Ruff `target-version` or mypy `python_version` merely because the
managed interpreter patch release changed. Those settings express the minimum
Python language target.

The generator keeps the shared parser lock as a single `-r docs-requirements.txt`
include in each native lock. The portal fingerprints such includes when
selecting a managed environment. See [wheel fetches](dependency-governance.md#python-wheel-sources-and-fetches)
for downloader and cache boundaries.

### Resolving wheel candidates with uv

Use the governed Python and uv (tested with 0.11.26) from the repository root.
uv is only a maintainer tool; the generator's normal mode and `--check` do
not call it.

1. **Discover online.** Ask uv for a candidate report from public PyPI. For
   example, in Bash with no `UV_*` overrides:

   ```bash
   roots=$(mktemp)
   python_version=$(python3 -c 'import json; print(json.load(open("script/ao/toolchain.json"))["python"])')
   python3 script/ao/generate_python_requirements.py --uv-input native > "$roots" &&
     uv --no-config --no-cache --no-python-downloads pip compile "$roots" \
       --python "$(command -v python3)" --python-version "$python_version" \
       --python-platform x86_64-pc-windows-msvc --default-index https://pypi.org/simple \
       --only-binary :all: --format pylock.toml
   ```

   Use `x86_64-apple-darwin` or `aarch64-apple-darwin` for the macOS reports.
   For docs, use `--uv-input docs` with the same representative Windows
   platform. Inspect each `wheels` list. If uv lists both a native and a pure
   wheel, choose intentionally for that target; do not admit both. Use the
   exact wheel filename version spelling in `toolchain.json` for governed pins.

2. **Match the staged bytes.** Download reviewed wheels under their original
   filenames. Save the official PyPI Simple JSON for each new artifact's
   project (`https://pypi.org/simple/<normalized-name>/`, request header
   `Accept: application/vnd.pypi.simple.v1+json`). Run locally:

   ```bash
   python3 script/ao/generate_python_requirements.py --match-wheel "$wheel" "$metadata"
   ```

   This prints the filename, official URL and SHA-256 only when exactly one
   metadata record matches the local bytes and filename. Review the target
   groups and edit `python-wheels.json` yourself.

3. **Reconcile offline.** Keep all catalog wheels in `$wheelhouse`, a local
   directory. Run:

   ```bash
   python3 script/ao/generate_python_requirements.py --verify-wheelhouse "$wheelhouse"
   ```

   This verifies archive hashes and asks uv to resolve each of the four groups
   with only the catalog's approved candidates. It fails on ambiguous,
   missing or extra selections without fetching wheels, installing packages
   or editing the catalog. It cannot discover an unstaged release or prove
   a native install works.

## When vcpkg does not carry the contracted version

Do not silently leave either vcpkg host on another version.

Choose one explicit outcome:

1. keep the contract at the highest version available on every affected
   platform;
2. add a bounded platform exception;
3. add a versioned custom registry for a maintained long-term need;
4. use an overlay port for a short-lived emergency.

A platform exception in `config/dependency-contract.json` must include a unique ID,
the dependency and platform, allowed version, reason, owner, issue, creation
date, expiry, and exit condition. Normal availability exceptions expire within
30 days. Expired exceptions fail `./ao check deps`.

## Security updates

The normal Nix lead order does not delay a security fix. Upgrade whichever
platform can consume the fix first, then do one of the following for the lagging
platform:

- consume an upstream or distribution backport;
- disable the affected feature;
- apply a source-hash-verified targeted patch;
- add a bounded exception with compensating controls.

Security-driven skew should normally reconcile within 14 days and sooner when
the vulnerability policy requires it. Even an emergency change must preserve
immutable sources and hashes and pass the minimum clean build and smoke tests.

## Validation for dependency pull requests

Dependency changes need clean Debug and Release validation because stale
provider and action-cache state can hide selection and ABI errors.

Linux:

```bash
./ao check --extend --config debug --clean
./ao check --extend --config release --clean
./ao check deps --config debug --json /tmp/aobus-dependencies-linux-debug.json
./ao check deps --config release --json /tmp/aobus-dependencies-linux-release.json
```

macOS, using host-local build state:

```bash
./ao setup deps
./ao check --extend --config debug --clean
./ao check --extend --config release --clean
./ao check deps --config debug --json /tmp/aobus-dependencies-macos-debug.json
./ao check deps --config release --json /tmp/aobus-dependencies-macos-release.json
```

Windows, in a new build directory or CI cache generation:

```bat
ao.bat setup deps
ao.bat check --extend --config debug --clean
ao.bat check --extend --config release --clean
ao.bat check deps --config debug --json %TEMP%\aobus-dependencies-windows-debug.json
ao.bat check deps --config release --json %TEMP%\aobus-dependencies-windows-release.json
```

Confirm in the report:

- each manifest matches the requested platform and configuration, and every
  recorded native input digest was re-verified during the run;
- the admitted packages and their recorded interfaces cover the governed
  dependency set;
- on Linux, the provider identity records the selected Nixpkgs revision and
  Nix store identities; on macOS and Windows, it records the installed vcpkg
  prefix, triplet, status digest, and per-package versions and features;
- no exception is expired or broader than one dependency and platform; the
  resolver rejects an expired exception while producing the manifest.

The report is current admission evidence, not execution evidence or a
provenance history: it contains no compilation or runtime results and no tool
versions. Independent requirements remain in force even though the report does
not carry them: every governed dependency satisfies the contract, required
imported interfaces pass, all selected Boost library ports belong to one
release family, and the actual Ruff and mypy versions match the tooling
contract on every platform, including macOS. The governed resolver, the native
gates, and the tooling checks enforce these; compare each host's tool versions
against `script/ao/toolchain.json` yourself.

The pull request should summarize governed before/after versions and link the
full reports as CI artifacts. Do not paste an unreviewable full transitive graph
into the pull-request body.

## Rollback

Keep the previous known-good pins and dependency reports available through Git
history and CI artifacts. The default rollback is to revert the complete
dependency-alignment change so the contract and every affected resolver remain
coherent.

Do not blindly revert a security update to a known-vulnerable release. If only
one platform must roll back, create a bounded platform exception, record the
security impact, and open the reconciliation work immediately.

## Pull-request checklist

- [ ] The change has one clear dependency/tooling purpose.
- [ ] The before/after governed dependency summary is attached.
- [ ] `config/dependency-contract.json` changed only when project policy changed.
- [ ] The affected Nix pin and all vcpkg source revisions and hashes are immutable.
- [ ] New vcpkg overrides have a reason and exit condition.
- [ ] Boost ports use one scoped-registry release family.
- [ ] Linux clean Debug and Release gates pass.
- [ ] macOS clean Debug and Release gates pass for cross-platform dependencies.
- [ ] Windows clean Debug and Release gates pass.
- [ ] Dependency reports are retained as CI artifacts.
- [ ] Security and license changes were reviewed.
- [ ] Every platform exception has an owner, issue, expiry, and exit condition.
- [ ] Final contributor/design documentation remains accurate.
