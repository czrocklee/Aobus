---
name: develop-lint-checker
description: Create, review or debug custom Aobus clang-tidy checks in tool/lint/ and fixtures in test/lint/fixture/. Investigate why a matcher fires or misses a case. Use run-lint for ordinary findings.
---

# Which nearly identical piece of code must not trigger this diagnostic?

Identify the policy independently of the matcher. For symbol identity, use
[resolved declarations and types](../../../doc/development/lint/checker-development.md#custom-checker-development),
not spelling. For [naming checks](../../../doc/development/lint/naming-checks.md#semantic-function-and-value-proof),
distinguish what the declaration guarantees from what one instantiation does.
Review or diagnose without editing unless changes are requested.

Each new `aobus-*` [registration](../../../tool/lint/AobusLintModule.cpp) needs a
matching [fixture directory](../../../test/lint/fixture). Passing the registry check
doesn't mean the matcher ever fired. Assert both sides with
[`POSITIVE` and `NEGATIVE` markers](../../../doc/development/lint/checker-development.md#fixture-contract).
A warning on the right line can give the wrong advice. When the wording matters,
use `// POSITIVE | required text`.

Neither `//:tests` nor batch lint runs the [fixture assertions](../../../doc/development/test/test-suite.md#tooling-and-lint-fixtures):

```bash
bazel test //test/lint:lint_test --nocache_test_results
```

Windows defers `.mm` fixtures. For a [real compile action](../../../doc/development/linting.md#bazel-backed-reports),
use `./ao check lint --tidy-check <alias> <owned-source>` where the file's
mode enables the check. Fixture files have no compile owner.
