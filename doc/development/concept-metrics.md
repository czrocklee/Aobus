# Concept metrics

`./ao measure concepts` (`ao.bat measure concepts` on Windows) measures Aobus's
public C++ API surface and native include fan-out across one configured build
cohort. Evaluate changes across the complete vector together with behavioral and
ownership gains rather than treating any single count as an automatic veto
([Decision 0017](../decision/0017-evaluate-concept-metrics-as-a-vector.md)).

## What the vector measures

`script/ao/policy/concept_scope.py` (schema 4) defines the denominator over core
(`include/ao`, `core/*/include/ao`) and application
(`app/{desktop,i18n,runtime,systemmedia,uimodel}/include/ao`) public headers:

| Component                                | Definition                                                                                                                                                            |
| ---------------------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Public declarations                      | Public types, templates, and callable overloads (free functions and explicit public members; excludes implicit, anonymous-namespace, enumerator, field, and private). |
| Directed AST type edges                  | Edges from public bases, aliases, parameters, and return types per overload, plus an owner edge on each member callable so methods and free functions match.          |
| Construction-chain hops                  | API boundaries crossed by the named leaf chains in `CONSTRUCTION_CHAINS` (update `script/ao/policy/concept_scope.py` in the same commit when moving a tracked leaf).  |
| Include weight & `compilerIncludeFanOut` | Standalone C++ header-mode AST project-header count and bytes, plus first-party target compile actions whose **fresh compiler-reported include closure** hits it.     |

Header counts, role-suffix counts (`*Service`, `*Coordinator`, `*Controller`,
etc.), and collaborator-aggregate field counts (`*Context`, `*Dependencies`,
`*Collaborators`) are reported as secondary context.

## Workflow

Run with a ready native SDK and the admitted Clang analysis toolchain:

```bash
./ao measure concepts --config debug --jobs 16
ao.bat measure concepts --config debug --jobs 16
```

`--config` accepts `fastbuild` (default), `debug`, or `release` (`profile` and
sanitizers are rejected); `-p`/`--path` selects the build tree, `--vcpkg-prefix`
selects an installed native SDK on macOS/Windows, and `-j`/`--jobs` bounds
native dependency and header-AST passes.

The command verifies SDK digests, builds prerequisites across
`//:check_products`, `//:check_native_tests`, `//:check_runs`, and compatible
`//:check_tests` leaves without running tests, and atomically writes
`<tree>/concept-report.json` (plus `--json <path>` when requested). Failed runs
never overwrite an existing `concept-report.json`. Do not edit source files
during acquisition.

Successful contexts discard temporary preprocessed bodies once input hashes are
verified, while failed contexts retain preprocessed streams, dependency JSON,
and raw ASTs in the build tree for diagnosis; verify free disk space before a
full-cohort measurement.

## Compare baselines

1. Capture before and after `concept-report.json` artifacts outside the checkout
   using identical host, `--config`, and feature flags (never compare schema-4
   `compilerIncludeFanOut` against legacy `rebuildFanOut` schemas).
2. Compare declaration and type-edge totals, named `CONSTRUCTION_CHAINS` hops,
   and per-header `headerIncludes` and `headerFanOut` rows and percentiles.
3. When public headers are added or deleted, also compute percentiles over the
   **shared-header intersection** and list added/removed headers so deleting a
   low-fan-out header cannot mask growth in surviving headers.
4. Judge local increases against concrete ownership, capability, or lifetime
   improvements ([design review](design-review.md)), and run the required
   [completion checks](test/validation-and-review.md#validation) before
   sign-off.

## Related documents

- [Decision 0017](../decision/0017-evaluate-concept-metrics-as-a-vector.md): rationale for vector evaluation over single-metric gates.
- [Design review](design-review.md): evaluating abstractions, boundaries, and simplification claims.
- [Naming convention](naming-convention.md): role suffixes and public naming rules.
- [Dependency governance](dependency-governance.md): governed SDK and toolchain pins.
