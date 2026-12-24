# Test validation and review

Use this guide when registering new test files, selecting required completion checks for a
change, or reviewing test suites.

## Adding new files

When adding a new C++, Objective-C++, or Python test file:

1. Place it under the matching layer directory (`core/library/test/`, `core/lmdb/test/`,
   `core/media/test/`, `core/utility/test/`, `core/async/test/`, `core/query/test/`,
   `core/audio/test/`, `app/runtime/test/`, `app/uimodel/test/`, `app/desktop/test/`,
   `app/i18n/test/`, `app/systemmedia/test/linux/`, `frontend/linux-gtk/test/`, `frontend/cli/test/`,
   `frontend/tui/test/`, `frontend/macos-appkit/test/`, `frontend/windows-winui/test/`, or `test/script/`).
   Use `core/audio/test/linux/` for Linux-only audio tests without a platform-specific filename.
2. Register C++/Objective-C++ cases in the owning executable's `BUILD.bazel` (declaring
   platform- or frontend-conditional targets once with explicit `target_compatible_with` rules).
   Keep all `TEST_CASE` and `TEMPLATE_TEST_CASE` registrations in lowercase `*Test.cpp`,
   `*Test.mm`, or `*Benchmark.cpp` files ([testing](../test.md)).
3. Reuse narrow `*TestSupport.h` headers in the owning layer rather than duplicating helper
   types in nested namespaces or creating umbrella headers, and put concrete fixture methods in
   paired `.cpp` files.
4. Split large test files by behavior domain (for example, raw binary layout vs fixture CRUD, or
   round-trip semantics vs dialog lifecycle) rather than arbitrary line count, without doing
   unrelated drive-by splits.

`./ao check lint` runs the lexical registration audit without a build tree, while `//:native_policy`
in `./ao check` verifies that every compatible registration source belongs to an executed
`cc_test` or built `cc_binary` ([Bazel guide](../bazel.md)). When moving cases across binaries,
compare `--list-tests` inventories on every affected platform, and keep throwaway reproducers
in `/tmp` outside the checkout.

## Validation

Iterate during coding and review rounds with focused `bazel build` and `bazel test` targets
(testing platform-specific code early on its native host).
Before opening a ready-for-review PR, marking a draft ready, or delivering a final local commit
(and again whenever review fixes invalidate an earlier run), complete the row matching your
change:

| Change or task                                              | Required completion evidence                                                                                                                                                                                                                                                               |
| ----------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| Read-only review or diagnosis                               | Source inspection plus the relevant validator or focused reproducer; no build is required solely to finish a review.                                                                                                                                                                       |
| Documentation or agent instructions                         | `./ao check docs` and `./ao check format --docs`, verified agreement with live code and assets, and [representative routing checks](../documentation.md#validation) when skill triggers change. Skill scripts also follow the Python row.                                                  |
| Python portal or automation scripts                         | `./ao check --extend` on Linux plus `ao.bat check --extend` on Windows when Windows paths/processes are affected; iterate with [`//test/script:tooling_tests`](test-suite.md#tooling-and-lint-fixtures) and native host probes.                                                            |
| C++ implementation, headers, or tests                       | Full native `./ao check --extend` (`ao.bat check --extend` on Windows), including whole-graph lint, plus native runs on every host whose code, toolchain, or frontend is affected.                                                                                                         |
| Build graph, dependencies, native test orchestration, or CI | Tooling checks plus the affected native build/test matrix, including `--config=release` or sanitizers when configuration or runtime behavior requires them ([CI guide](../ci.md)).                                                                                                         |
| Catalog-only copy in an existing maintained locale          | Build affected frontends to regenerate catalogs, run `bazel test //app/i18n:i18n_test` plus affected semantic/adapter tests ([text catalog](../../system/presentation/text-catalog.md)), and inspect normal and narrow UI widths (including native Windows UI when WinUI renders the key). |
| UI, localization, or audio behavior                         | The applicable code gate above plus visual, catalog, or audible verification (new locales, locale-selection changes, signature changes, or WinUI projection changes require native Windows parity probes).                                                                                 |

Apply [design review](../design-review.md) alongside these gates when changing ownership, public
boundaries, or abstractions:

- Neither bare `./ao check` (scoped lint) nor standalone [`./ao check lint`](../linting.md#scope-behavior)
  replaces a required `./ao check --extend` [completion gate](../bazel.md#completion-gate), and
  sanitizer runs never substitute for native lint.
- **Memory-safety and concurrency fixes:** run [fresh uncached ASan](concurrency-and-sanitizer.md#sanitizer-findings)
  for memory-safety fixes, and run `--test_filter='[concurrency]~[.]'` plus uncached
  `--config=tsan` on affected hosts for C++ concurrency changes ([concurrency validation](concurrency-and-sanitizer.md#validation)).
- **Focused iteration:** filter the owning executable (`bazel test //core/query:query_test --test_filter='FieldCatalog - *'`),
  letting the Linux wrapper start declared [private fixtures](../bazel.md#direct-bazel-without-the-portal)
  automatically. Reuse passing full-gate results only while all inputs, configs, and scopes stay
  unchanged; report any unrun host check explicitly when handing back work.
- For line-coverage targets, follow [coverage workflow](coverage-workflow.md) rather than
  guessing uncovered branches from source inspection.

### Formatting before validation

Use `./ao check format <paths>` or `./ao check lint <paths>` for read-only checks.
Once edits are complete, run `./ao format <changed-paths>` (`ao.bat format` on Windows) and
review the diff before running completion checks, keeping formatting separate from builds and
re-reading any reformatted file before making further edits.

## Reviewing tests and final checklist

When auditing existing tests or tags, read every `TEST_CASE`, `SECTION`, and referenced helper in
full (keyword searches are triage only; maintain an external per-case ledger in `/tmp` for
exhaustive audits). Confirm before sign-off:

- Every added test or runtime check satisfies the [admission rule](scope.md#the-admission-rule)
  at the lowest layer that proves the contract.
- Case names state `"Component - behavior under condition"`, carrying no tag except
  `[concurrency]` or `[.manual]`.
- Assertions check concrete public postconditions and literal expected values without `sleep_for`
  timing loops, recomputed production comparators, gtkmm getter round-trips, or stale commented
  code.
- Collaborator and observation choices follow [testability seams](../test.md#testability-seams),
  new files are registered per [adding new files](#adding-new-files), and the required
  [validation](#validation) gate has passed.
