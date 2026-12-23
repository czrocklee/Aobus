# Linting policy

This guide covers native C++/Objective-C++ lint and static analysis, Python and Starlark checks, workflow lint, and authored-text formatting.
Custom AST rules, fixture markers, and replay mechanics live in [checker development](lint/checker-development.md); mechanical placement and type-aware identifier proof live in [naming checks](lint/naming-checks.md).

Invoke checks through `./ao` (`ao.bat` on Windows) rather than calling `clang-tidy`, Ruff, mypy, or Buildifier directly, and keep lint edits scoped to the active task:

- `./ao check lint [paths]` runs C++ `clang-tidy`, Python Ruff/mypy, Buildifier semantic lint, naming/test audits, and workflow lint for one source scope without rewriting files or running global docs checks (separate from the whole-graph [completion gate](bazel.md#completion-gate)).
- `./ao check analyzer [paths]` runs path-sensitive `clang-analyzer-*` checks over real Bazel compile actions (`--report-only` makes lint and analyzer warnings advisory while compiler, tool, and admission errors still fail).
- `bazel test //test/lint:lint_test --nocache_test_results` verifies custom `aobus-*` checker fixtures.
- `./ao format [paths]` rewrites C++/Objective-C++, Python, Starlark, Markdown, JSON, YAML, and CSS; `./ao check format [paths]` verifies formatting read-only.

## Scope behavior

With no scope selectors, `./ao check lint` diffs against the merge base with local `main` (or `HEAD~1` when on `main` or when local `main` is unavailable) plus staged, unstaged, and untracked files.
`--commit <rev>` diffs against `<rev>`, and `--all` selects all governed sources.
Missing explicit paths fail closed before preparation; empty stage subsets skip cleanly.

The tools recognize `test/` and `testing/` as test directories at the repository root or directly under `core/<component>/`, `app/<component>/`, or `frontend/<component>/`. A deeper path such as `core/audio/src/test/` does not qualify.

- **`STRICT` mode** covers production C++/Objective-C++ under `core/`, `app/`, `frontend/`, and `tool/`.
- **`RELAXED` mode** covers recognized test directories with the same baseline minus test-noisy rules (unchecked optional access, discarded returns, positional table initializers, cognitive complexity, identifier length, magic numbers, C arrays/varargs, and test casts).
- **`test/lint/` exclusions:** normal tidy runs ignore non-fixture C++ under `test/lint/`, skip `test/lint/fixture/` in batch scans, and fail with `no native lint owner covers selected path(s)` if a fixture is passed explicitly (`//test/lint:lint_test` owns fixture diagnostics).
- **Frontend contexts:** GTK disables `cppcoreguidelines-owning-memory` and nonliteral-format warnings for widget trees and printf-style GLib APIs; WinUI scopes warnings to the selected source or header and accepts generated C++/WinRT include casing on Windows.

### Bazel-backed reports

The C++ stage of `./ao check lint` consumes Bazel native Debug lint-report actions on Linux, macOS, and Windows using pinned LLVM 23 `clang-tidy` (replaying actual compile flags, generated headers, and SDKs — including GCC flags when GCC is the Linux target compiler — with `-Wno-error` appended on Unix and `/WX` stripped on Windows so Clang-only warnings never become compiler hard errors):

- Repeat `--target` to select multiple compile owners. As the only scope selector, `--target` runs native reports for every translation unit and paired header main in those owners, skipping the naming and test audits and all non-native stages. With file or directory paths, `--commit` or `--all`, `--target` limits native reports without disabling other stages. For example, `./ao check lint --target //core/utility:utility core/utility/include/ao/utility/Base64.h` checks the header in its owner's context without requiring its sibling `.cpp` report.
- Unpaired headers and include fragments replay through an observed consuming translation unit; compatible files without a compile owner or consumer fail closed, while host-incompatible files defer in batch scans (Linux owns PipeWire, ALSA, POSIX, and GTK; macOS owns Darwin; Windows owns WASAPI, Win32, and WinUI; shared units run on every host).
- Whole-graph lint rejects different include names for the same authored header, even when the declaring targets have no common consumer. Reuse the owner's header target through `implementation_deps` and a test-only dependency rather than declaring a second name for white-box tests.
- Scoped and whole-graph lint reject competing include names in one compile context, even when they differ only in ASCII case. `aobus-include-convention` checks [literal includes](coding-style.md#formatting-and-source-layout) against the exact declared spelling. An X-macro `.def` fragment can appear after a declaration but follows the same spelling rule. An inactive branch needs a configuration that compiles it; a macro expansion is not a literal.
- Exit codes are `0` (clean), `1` (warnings), and `2` (selected compiler errors or incomplete attempts).
- `--tidy-check <alias>` runs only the selected native diagnostics. It skips `test-audit`, `name-audit`, and all non-native lint stages. File-mode exclusions still apply, so selecting a rule disabled in `RELAXED` mode does not enable it on test files.
- `./ao check lint` and `./ao check analyzer` are strictly diagnostic-only: `--tidy-arg` accepts only the diagnostic allowlist, rejecting `-fix`, `-fix-errors`, `-fix-notes`, `-export-fixes`, and standalone `@responsefile` tidy flags (while `--extra-arg=@responsefile` compiler responses remain valid).

## Objective-C diagnostics

Objective-C++ (`.mm`) production files stay `STRICT` under their exact ARC and macOS SDK compile commands ([Objective-C++ boundary](coding-style.md#objective-c-boundary)), adding curated Cocoa checks (`objc-avoid-nserror-init`, `objc-dealloc-in-category`, `objc-forbidden-subclassing`, `objc-missing-hash`, `objc-nsinvocation-argument-lifetime`, `objc-property-declaration`, `objc-super-self`, and `google-objc-avoid-throwing-exception`).
Custom checker changes must distinguish Objective-C methods and ivars from C++ methods and fields; an unmatched AST is not coverage.

`./ao check analyzer` runs a dedicated `ANALYZER` profile including `clang-analyzer-osx.*` Cocoa and Core Foundation path checks:

```bash
./ao check analyzer app/systemmedia/src/macos/MediaPlayerAdapter.mm --path /path/to/native/build
```

Batch scopes report incompatible `.mm` files as not analyzed; explicit selection without an exact compile command fails. Runtime Main Thread Checker validation stays separate; see [macOS development](macos.md).

## Triage

Classify each warning as a real defect, a project-style issue, a checker/config mismatch, or an unavoidable foreign API shape — treating lifetime, ownership, optional-access, concurrency, and special-member findings as real bugs unless local code proves otherwise.

| Diagnostic area                   | Contributor action                                                                                                               | Reference                                          |
| --------------------------------- | -------------------------------------------------------------------------------------------------------------------------------- | -------------------------------------------------- |
| Semantic naming                   | Rename the complete declaration and consumer set; preserve proved foreign overrides.                                             | [Naming checks](lint/naming-checks.md)             |
| Header definitions                | Move disallowed function bodies to the owning `.cpp`; never infer exceptions from size, getter names, or `inline`.               | [Checker development](lint/checker-development.md) |
| AO fatal and exception boundaries | Route through `AO_*` contracts or inventoried exception carriers; never suppress raw-fatal or raw-throw checks.                  | [Checker development](lint/checker-development.md) |
| Broad coroutine catches           | Transfer cancellation first via `rethrowIfOperationCancelled`, exhaustive `isOperationCancelled`, or `std::current_exception()`. | [Checker development](lint/checker-development.md) |
| Filesystem path text              | Convert explicitly with `pathToUtf8()`, `pathToGenericUtf8()`, `pathFromUtf8()`, `pathFromNative()`, or `path::native()`.        | [Checker development](lint/checker-development.md) |

- **Direct includes (`misc-include-cleaner`):** include direct symbol providers in both headers and `.cpp` files rather than relying on transitive or paired-header includes (inspect compile flags via [direct Bazel](bazel.md#direct-bazel-without-the-portal) `bazel aquery`, `pkg-config`, or `llvm-config` when needed). Suppress only when a C macro or required umbrella hides the provider, or add side-effect-only headers to project `IgnoreHeaders`.
- **Clean local idioms:** explicitly delete or define copy/move operations on RAII guards, mark unused overload parameters `Type /*value*/`, prefer `std::from_chars` over C output-parameter parsers, use `utility::layout::asLegacyPtr<T>(ptr)` at test C-pointer boundaries where appropriate, and tune upstream options on LLVM upgrades rather than scattering local suppressions.

### Suppressions

Use `NOLINTNEXTLINE(check-name)` or inline `NOLINT(check-name)` (never bare `NOLINT`, and `NOLINTBEGIN`/`NOLINTEND` only for compact contiguous blocks) strictly for foreign API shapes (`Glib::make_refptr_for_instance(new T)`, GLib/GTK macros, C ABI arrays/varargs, unavoidable test `reinterpret_cast`, or generated framework methods), adding a short English comment when the boundary is non-obvious.

`./ao check lint` and `//:native_policy` reject stale `NOLINT` directives naming checks disabled in the file's `STRICT` or `RELAXED` mode; remove local suppressions in the same commit that disables or narrows a check.

## Repository-wide suppression governance

Evaluate every suppression in this order:

1. **Stale:** the configured mode cannot emit the check or current code no longer triggers it -> delete the directive without changing code.
2. **Code issue:** a local behavior-preserving edit expresses the contract more clearly -> fix the code and delete the directive.
3. **Aobus checker mismatch:** an `aobus-*` check misclassifies a reusable project idiom -> refine the checker and add `POSITIVE`/`NEGATIVE` fixtures ([fixture contract](lint/checker-development.md#fixture-contract)).
4. **Upstream policy mismatch:** an upstream rule systematically misfires on project idioms (for example, macro-expanded cognitive complexity or `RecursiveASTVisitor`/CRTP non-virtual method refinement, and STL iterator `value_type`/`difference_type` aliases) -> configure or disable it globally with a policy test rather than adding local suppressions.
5. **Necessary local boundary:** foreign ABI, platform macro, or deliberate contract test -> retain the narrowest named `NOLINT` with a concise explanation.

Never disable checks file-wide or directory-wide, add umbrella includes to appease include-cleaner, invent global constants for one-off literals, or split clear local functions solely to lower complexity metrics.

## Python and Starlark hygiene

`./ao check lint` checks Python with pinned Ruff and mypy (`pyproject.toml` and `script/ao/toolchain.json`; see [dependency governance](dependency-governance.md)). Files under `test/script/` run through Ruff but are not mypy targets.
Format Python with `./ao format`, restrict `# noqa: RULE` and `# type: ignore[code]` to boundaries the type checker cannot model, and never widen annotations to `Any` unless the input is genuinely dynamic.
Rerun the [tooling suite](test/test-suite.md#tooling-and-lint-fixtures) when portal scripts change.

### Bazel/Starlark hygiene

`./ao format` formats `.bzl`, `.bazel`, and `BUILD`/`WORKSPACE` files (including `asset/BUILD.bazel` and `test/lint/BUILD.bazel`, excluding `.bazelrc`, `.bazelversion`, and lockfiles) using governed Buildifier without auto-lint rewrites.
`./ao check lint` runs configuration-isolated Buildifier semantic checks (ignoring ambient `BUILDIFIER_CONFIG`) where every warning fails; upstream default warnings remain enabled except `unnamed-macro` (repository graph macros bind fixed labels).

## Authored-text formatting

`./ao format` and `./ao check format` run pinned Prettier on `.md`, `.json`, `.yaml`, `.yml`, and `.css` files (including root docs and `.agents/skills/`).
Modifying `.prettierrc.json`, `.prettierignore`, `.gitignore`, or `script/ao/prettier.json` expands default and `--commit` Prettier scopes to all authored text.
[`.prettierrc.json`](../../.prettierrc.json) preserves prose line breaks and LF endings, while [`.prettierignore`](../../.prettierignore) excludes `test/data/library/` so frozen [library YAML fixtures](../reference/library/format/yaml.md) retain exact scalar spellings.

Provision Prettier on non-Nix hosts with `./ao setup prettier` ([dependency governance](dependency-governance.md)); damaged caches fail closed rather than falling back to ambient Node or npm.
Run `./ao check docs` for global link, anchor, and navigation checks and `./ao check format --docs` for global Markdown formatting (`--docs` cannot combine with path, `--all`, or `--commit` selectors).

## GitHub Actions workflow lint

On Linux, `./ao check lint` and the `workflows` Bazel target validate direct `.github/workflows/*.yml` and `*.yaml` files using `actionlint` (with packaged ShellCheck and Pyflakes) pinned in [`config/nixpkgs.json`](../../config/nixpkgs.json), without initializing C++ or managed Python SDKs.
On other hosts, `./ao check lint` reports that it skipped workflow lint. That stage returns zero without running `actionlint`; other stages can still fail.
Format workflow YAML with `./ao format`, and rerun `./ao check lint .github/workflows` or the `workflows` target on Linux after edits.

After any lint fix, rerun the narrowest `./ao check lint <paths>` scope (plus affected native builds and tests if code semantics changed) before completing [validation and review](test/validation-and-review.md).
