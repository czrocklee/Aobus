---
name: write-tests
description: Write, restructure, or review Aobus C++/Objective-C++ and Python tests, or measure C++ coverage with ./ao measure coverage. Not for merely running tests or diagnosing failures.
---

# Write and review Aobus tests

**What wrong implementation would still pass?**

Name the [regression worth catching](../../../doc/development/test/scope.md#the-admission-rule)
and the [lowest layer](../../../doc/development/test.md#layer-selection) that can
observe it independently. For an update, would the test fail if the write did
nothing or changed a different item? Check the [result](../../../doc/development/test.md#structure-and-assertion-quality),
not just the return code.

Use the [test guide](../../../doc/development/test.md) for fixtures and
[register new files](../../../doc/development/test/validation-and-review.md#adding-new-files)
with their owning target. Apply `[concurrency]` based on [which threads or processes interact in production](../../../doc/development/test/concurrency-and-sanitizer.md#when-to-apply-concurrency),
even when one test thread drives both sides.

[Test reviews](../../../doc/development/test/validation-and-review.md#reviewing-tests-and-final-checklist)
and coverage measurement are read-only unless test edits are requested.

For [Linux Debug coverage](../../../doc/development/test/coverage-workflow.md#generating-and-inspecting-coverage),
`./ao measure coverage --scope <prefix>` narrows only the reported denominator,
not instrumentation or execution. The portal silently strips `LLVM_PROFILE_FILE`,
`GCOV_PREFIX`, and `GCOV_PREFIX_STRIP` from the environment.
Require exit zero and `"status": "passed"` in `receipt.json`;
`analysis-passed` is not a measurement.
