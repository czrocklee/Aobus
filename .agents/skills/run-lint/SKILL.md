---
name: run-lint
description: Use for explicit lint, static analysis, or formatting requests (clang-tidy, analyzer, Ruff, mypy, Buildifier, actionlint), including fixes. Skip checks run solely to finish another task and custom checker development.
---

# Run Aobus lint and static analysis

Use the [portal](../../../doc/development/linting.md), not the underlying tools.
`./ao check lint`, `./ao check analyzer`, and `./ao check format` are read-only.
Edit only for requested fixes or formatting (`./ao format`). Reserve `--all`
for an explicit whole-repository request.

**Did the check actually run on the file in question?**

An empty report doesn't prove the selected check ran.
[`./ao check lint --tidy-check <alias> <path>`](../../../doc/development/linting.md#bazel-backed-reports)
skips the naming and test audits and cannot re-enable rules disabled by the
[file's mode](../../../doc/development/linting.md#scope-behavior), including
`RELAXED` in recognized `test/` and `testing/` directories. Verify the compile owner and the
[native host for Objective-C++](../../../doc/development/linting.md#objective-c-diagnostics).
For [workflow lint](../../../doc/development/linting.md#github-actions-workflow-lint),
run `./ao check lint .github/workflows` on Linux. Other hosts skip that stage
without failing the command.

[Triage](../../../doc/development/linting.md#triage) the finding before considering
[a suppression](../../../doc/development/linting.md#repository-wide-suppression-governance).
For `aobus-*` checker changes or `test/lint/fixture/` assertions, use
[develop-lint-checker](../develop-lint-checker/SKILL.md). Batch lint skips
fixtures; an explicit fixture file has no compile owner.
