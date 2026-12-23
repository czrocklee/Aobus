---
name: run-lint
description: Run lint or static analysis, check or apply formatting, triage or fix findings, or verify which checks ran (clang-tidy, analyzer, Ruff, mypy, Buildifier, actionlint). Skip routine completion checks and checker development.
---

# Did the requested check run on this file?

Use the [portal](../../../doc/development/linting.md), not the underlying tools.
`./ao check lint`, `./ao check analyzer` and `./ao check format` don't fix
source files. Edit only for requested fixes or formatting (`./ao format`).
Reserve `--all` for an explicit whole-repository request.

Exit zero can mean a stage was skipped or `--report-only` allowed findings.
In `./ao check lint`, [`--tidy-check`](../../../doc/development/linting.md#bazel-backed-reports)
skips the naming and test audits and all non-native stages. So does `--target`
when used without paths, `--commit` or `--all`.
Selecting a check doesn't enable it if the
[file's mode](../../../doc/development/linting.md#scope-behavior) excludes it.
Verify the compile owner and [native host](../../../doc/development/linting.md#objective-c-diagnostics).

[Workflow lint](../../../doc/development/linting.md#github-actions-workflow-lint) runs
only on Linux. [Python lint](../../../doc/development/linting.md#python-and-starlark-hygiene)
runs Ruff but not mypy on `test/script/`.

[Triage](../../../doc/development/linting.md#triage) the finding before considering
[a suppression](../../../doc/development/linting.md#repository-wide-suppression-governance).
If the question turns on what an `aobus-*` checker matches, use
[develop-lint-checker](../develop-lint-checker/SKILL.md). Batch lint skips
`test/lint/fixture/`; an explicit fixture file has no compile owner.
