# Dependency upgrade workflow

Follow this procedure from the repository root when changing native package or
tooling pins governed by [dependency governance](dependency-governance.md). Keep
unrelated upgrade classes — Nixpkgs snapshots, individual C++ libraries, Python
or formatter tools, and emergency security fixes — in separate pull requests.

## Capture a baseline

Record passing checks and dependency manifests on each affected host before
editing pins:

```bash
./ao check --extend
./ao check deps --json /tmp/aobus-deps-before.json
```

On Windows, run `ao.bat check --extend` and
`ao.bat check deps --json %TEMP%\aobus-deps-before.json`.

## Updating Nixpkgs

1. Choose the target Nixpkgs commit and compute its unpacked tarball hash:

   ```bash
   nix-prefetch-url --unpack https://github.com/NixOS/nixpkgs/archive/<revision>.tar.gz
   ```

2. Update `rev`, `ref`, and `sha256` in `config/nixpkgs.json`.
3. Evaluate the shell. If `shell.nix` rejects a moved Python, Ruff, mypy, Bazel,
   Buildifier, or Prettier/Node version, either pick a compatible snapshot or
   update the affected tool contract and cross-platform locks in the same PR.
4. Run `./ao check --extend --clean` and
   `./ao check deps --json /tmp/aobus-deps-after.json` on Linux.
5. Update `config/dependency-contract.json` explicitly if any governed package
   version is intentionally advancing, and audit monitor-only version diffs for
   API, license, patch, or security regressions.

## Updating a governed C++ dependency

1. **Update `config/dependency-contract.json`:** Set the new exact version (or
   justified bounded range) and required capabilities.
2. **Resolve on Linux:** Use the `config/nixpkgs.json` package or a
   hash-verified `shell.nix` override.
3. **Resolve on macOS and Windows (`config/vcpkg/`):** Choose the least
   intrusive vcpkg mechanism that satisfies the contract:
   1. approved default-registry `baseline`;
   2. `version>=` floor in `config/vcpkg/vcpkg.json`;
   3. exact `overrides` entry in `config/vcpkg/vcpkg.json` (pinning an immutable
      default-registry `reference` commit in `vcpkg-configuration.json` when the
      recipe is newer than `baseline`, with a recorded removal condition);
   4. package-scoped registry in `vcpkg-configuration.json` for split families;
   5. maintained versioned custom registry;
   6. temporary overlay port under `config/vcpkg/ports/` ([overlay rules](dependency-governance.md#temporary-overlay-ports)).

   Whenever the default `baseline` moves, update `vcpkg.revision`, `archiveUrl`,
   and `shasum -a 256` `archiveSha256` in `script/ao/macos-toolchain.json` to
   the exact same commit.

### Package-specific invariants

- **Boost:** Never override a single `boost-*` port. Move the `boost*` /
  `vcpkg-boost` scoped-registry `baseline` in `vcpkg-configuration.json` so all
  installed Boost ports share one release.
- **Windows App SDK and C++/WinRT:** Update `config/dependency-contract.json`
  (including the Windows App Runtime URL, SHA-256, and minimum version when
  needed), regenerate the complete transitive `frontend/windows-winui/packages.config`
  closure, verify `NuGet.Config` signer fingerprints, and smoke
  `bazel run //frontend/windows-winui:aobus-winui` in an interactive desktop session.
- **`fast_float`:** Update `dependency-contract.json`, `shell.nix`, and vcpkg
  together, and run `bazel test //core/utility:utility_test --test_filter="FromChars - *"`
  on all three hosts (subnormals, underflow/overflow, ties-to-even).
- **LMDB:** LMDB 1.0 data/lock files are incompatible with 0.9; move all three
  hosts together, cross-check `shell.nix`'s archive digest against the vcpkg
  port's SHA-512, and require a format-migration decision before any incompatible
  storage upgrade.
- **`spdlog`:** Verify SDK admission confirms `SPDLOG_USE_STD_FORMAT` and
  rejects `SPDLOG_FMT_EXTERNAL`.
- **ICU:** Keep `script-transliteration` declared, run Unicode/catalog/collation/transliteration
  suites on all three hosts (rebaselining Kana and Mandarin Han aliases if ICU
  data changed), and compare Release [performance baselines](test/performance.md)
  on Linux and Windows plus the macOS Release gate.

### Recovering a regenerated macOS vcpkg archive

If GitHub regenerates tarball compression for the unchanged commit in
`script/ao/macos-toolchain.json`, verify tree identity in a temporary directory
outside the checkout before updating `archiveSha256`:

```bash
audit="$(mktemp -d)"
rev="<revision>"
url="<archiveUrl>"
git init "$audit/repo"
git -C "$audit/repo" remote add origin https://github.com/microsoft/vcpkg
git -C "$audit/repo" fetch --depth=1 origin "$rev"
test "$(git -C "$audit/repo" rev-parse FETCH_HEAD)" = "$rev"
mkdir "$audit/expected" "$audit/actual"
git -C "$audit/repo" archive FETCH_HEAD | tar -xf - -C "$audit/expected"
curl --fail --location --output "$audit/vcpkg.tar.gz" "$url"
tar -xzf "$audit/vcpkg.tar.gz" --strip-components=1 -C "$audit/actual"
git diff --no-index --no-ext-diff --exit-code "$audit/expected" "$audit/actual"
shasum -a 256 "$audit/vcpkg.tar.gz"
```

## Updating the macOS LLVM toolchain archive

Homebrew builds no Intel macOS bottles, so the `macOS LLVM toolchain` workflow
builds relocatable LLVM archives for both macOS architectures from the
llvm-project source pinned in `script/ao/macos-llvm-toolchain.json`.
`script/ao/macos-llvm-build.sh` follows Homebrew's macOS `llvm` configuration,
including its `libc++` availability annotations, without the PGO bootstrap,
MLIR, Polly, OpenMP, Z3, zstd, libffi, or targets other than AArch64 and X86.

1. Update `version` and `sourceSha256`, cross-checking the checksum against the
   llvm-project release signature or the Homebrew `llvm` formula, and reset
   `revision` to 1. Increment `revision` instead when only the build recipe
   changes.
2. Open a pull request; the workflow builds both archives on the CI runner
   images.
3. After merge, run the workflow on `main` with **publish** set. It attests each
   archive's build provenance and creates the `macos-llvm-<version>-<revision>`
   release; it fails rather than replace an existing release.
4. Verify each published archive with `gh attestation verify`, then pin the
   `llvm` `version`, `releaseUrl`, and per-architecture `archiveSha256` in
   `script/ao/macos-toolchain.json` from the release's SHA-256 list.
   `./ao setup llvm-sdk` installs only the archive that matches its pin.

## Updating Python, Ruff, mypy, or the documentation parser

1. Update exact versions in `script/ao/toolchain.json` (and update
   `pythonFormula` / `pythonMajorMinorVersion` in `script/ao/macos-toolchain.json`
   if the Python major/minor changed; leave `pyproject.toml` language-target
   settings unchanged on patch bumps).
2. Update `script/ao/python-wheels.json` with official PyPI wheel filenames,
   URLs, and byte-computed SHA-256 digests across `x86_64-pc-windows-msvc`,
   `x86_64-apple-darwin`, and `aarch64-apple-darwin`.
3. Regenerate and verify all three `*-requirements.txt` files (never hand-edit
   them):

   ```bash
   python3 script/ao/generate_python_requirements.py
   python3 script/ao/generate_python_requirements.py --check
   ```

4. Align `shell.nix` / `config/nixpkgs.json` to the exact same tool versions,
   separating large new lint/type cleanups from the pin commit.

### Resolving wheel candidates with uv

Use `uv` offline-verifiable discovery from the repository root when refreshing
`python-wheels.json`:

```bash
roots=$(mktemp)
py_ver=$(python3 -c 'import json; print(json.load(open("script/ao/toolchain.json"))["python"])')
python3 script/ao/generate_python_requirements.py --uv-input native > "$roots"
uv --no-config --no-cache --no-python-downloads pip compile "$roots" \
  --python "$(command -v python3)" --python-version "$py_ver" \
  --python-platform x86_64-pc-windows-msvc --default-index https://pypi.org/simple \
  --only-binary :all: --format pylock.toml
```

Repeat for `x86_64-apple-darwin`, `aarch64-apple-darwin`, and `--uv-input docs`.
Match each downloaded wheel against its saved PyPI Simple v1 JSON
(`Accept: application/vnd.pypi.simple.v1+json`) via
`python3 script/ao/generate_python_requirements.py --match-wheel "$wheel" "$metadata"`,
and verify the complete staged directory offline with
`python3 script/ao/generate_python_requirements.py --verify-wheelhouse "$wheelhouse"`.

## Validate and roll back

Run clean Debug and Release gates plus dependency reports on every affected
host:

```bash
# Linux (prepend ./ao setup deps on macOS; use ao.bat on Windows)
./ao check --extend --config debug --clean
./ao check --extend --config release --clean
./ao check deps --config debug --json /tmp/aobus-deps-debug.json
./ao check deps --config release --json /tmp/aobus-deps-release.json
```

Attach a concise before/after governed version summary to the PR and retain full
JSON reports as CI/build artifacts rather than pasting transitive graphs into
the PR description. Roll back non-security regressions by reverting the entire
alignment commit together; never revert a security fix to a vulnerable version
(use a bounded [platform exception](dependency-governance.md#temporary-exceptions-and-security-response)
if a single host must temporarily hold back).
