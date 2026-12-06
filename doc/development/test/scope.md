# Deciding what to test and check

This page governs whether a test, production runtime check, or CI/gate step belongs in Aobus, and when to delete one.
Once a test is warranted, follow [testing](../test.md) to write it.

## The admission rule

Every test, runtime check, or gate step must satisfy all four conditions:

1. **Concrete failure:** it targets a realistic regression in this repository or a defect that already occurred.
2. **Nothing cheaper catches it:** ask whether the type system, a failing build, a lower-layer test, a tool's exit code, an existing gate, or ordinary execution would already fail if the behavior broke. Add the check only when failure would otherwise produce a false green or silent corruption.
3. **Independent oracle:** it checks against an oracle independent of the implementation under test — never a restated Starlark flag list or a copy of the production algorithm.
4. **Proportional cost:** its code size, execution time, fixture maintenance, and upgrade fragility are justified by the risk it prevents.

A real build and execution of a configuration always supersedes an analysis-only check of the same graph.

## Trust boundary

Pinned tools and dependencies (Bazel and its rule sets, Nix store tools, compilers/linkers, governed SDKs, and the Python standard library) plus in-run outputs already produced by project code are **trusted**.
User input, user-editable files, persisted databases/YAML, network responses, and loosely specified external processes are **untrusted**.

Keep tests and checks on the project's side of this boundary — verifying what Aobus passes to a trusted tool and how Aobus consumes its documented output, never re-testing whether the tool honors its own specification. Cross the boundary in only two cases, retiring the test as soon as the workaround or patch is removed:

- **Observed upstream defect** in the pinned version: test Aobus's workaround and cite the upstream issue.
- **Local repository patch** (such as [`bazel/rules_cc_coverage_private_headers.patch`](../../../bazel/rules_cc_coverage_private_headers.patch)): test the patched contract.

Tool and dependency upgrades are validated by running the native gates on the new pin, not by maintaining standing tool-conformance suites.

### What to cover and what to omit

Cover caller-observable project contracts, persisted/interchanged formats, failure/cancellation/teardown paths, [concurrency races](concurrency-and-sanitizer.md), untrusted-input parsers, real bug regressions, and tooling boundaries where a mistake yields a false green or wrong artifact (target/file/CI selection, CLI-to-tool flag translation, environment isolation and cache invalidation, consumed generated manifests, and nonzero exit propagation).

Omit impossible internal inputs that never cross a trust boundary, redundant mode/platform cross-products expecting identical outcomes, unconsumed diagnostic wording or receipt fields, and meta-tests of test harnesses whose own failure already breaks the gate.

## Runtime checks

Validate untrusted input once at its entry boundary and fail there using the appropriate channel in [error handling](../coding-style.md#error-handling) (or an ordinary Python exception in repository scripts); reserve fail-closed termination for security and data-integrity invariants. Never re-validate trusted internal outputs:

- Do not hash or snapshot inputs mid-run to guard against concurrent edits during a repeatable command.
- Do not keep standing dual-pipeline reconcilers; fix the bug and retain at most a focused unit regression.
- Do not parse undocumented tool wording or emit unread checksums and provenance fields.

Prefer the cheapest effective safeguard in order: making illegal states unrepresentable via types/construction/single source of truth -> compile-time assertions (such as [`SanitizerProfile.cpp`](../../../test/helper/SanitizerProfile.cpp)) -> failing builds or lower-layer unit tests -> boundary runtime checks -> action-graph queries as a single-site last resort.

## Removal

Tests and checks are not an append-only ratchet. Delete any case or check that fails [the admission rule](#the-admission-rule), stating what coverage changes and updating any documented guarantee it alters. Audit cases named `"cannot..."` / `"never..."` / `"fails closed..."` over trusted inputs and tests whose comments spend more effort disclaiming what they do not prove than stating what they verify.
