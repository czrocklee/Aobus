---
name: develop-lint-checker
description: Create, review, or debug custom Aobus clang-tidy checks in tool/lint/ and fixtures in test/lint/fixture/. Use run-lint for ordinary findings and product-code lint runs.
---

# Develop an Aobus lint checker

**Which nearly identical piece of code must not trigger this diagnostic?**

Find the rule the checker enforces. Use [resolved declarations and types](../../../doc/development/lint/checker-development.md#custom-checker-development)
to distinguish the cases, including [naming checks](../../../doc/development/lint/naming-checks.md).
Review or diagnose without editing unless changes are requested.

Register each new alias in [AobusLintModule.cpp](../../../tool/lint/AobusLintModule.cpp)
and its implementation in `lint_checker`'s [source list](../../../tool/lint/BUILD.bazel).
Each registered `aobus-*` alias needs exactly one matching [fixture directory](../../../test/lint/fixture)
with a nonblank `.cpp`, `.h`, or `.mm` file directly inside it, and vice versa.

Registration doesn't prove the distinction. Assert both sides with
[`POSITIVE` and `NEGATIVE` markers](../../../doc/development/lint/checker-development.md#fixture-contract).
Neither `//:tests` nor batch lint runs [these assertions](../../../doc/development/test/test-suite.md#tooling-and-lint-fixtures):

```bash
bazel test //test/lint:lint_test --nocache_test_results
```

For a [real compile action](../../../doc/development/linting.md#bazel-backed-reports),
use `./ao check lint --tidy-check <alias> <owned-source>` where the file's
mode enables the check. Fixture files have no compile owner.
