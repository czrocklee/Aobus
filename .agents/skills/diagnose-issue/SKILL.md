---
name: diagnose-issue
description: Diagnose build failures, failing or flaky tests, crashes, hangs, and sanitizer reports (ASan, UBSan, TSan), or verify a fix. Skip static code review and test authoring.
---

# Diagnose an Aobus issue

Preserve the original reproducer. A passing retry doesn't explain an intermittent
failure. Look for a cause that explains both outcomes. Edit source only when
a fix is requested.

Check that the [owning target and filter](../../../doc/development/test/test-suite.md#ordinary-selection-and-focused-filters)
actually ran the failing case. Even inside shell quotes, Catch2 treats a comma
as OR unless escaped as `\,`. Running an existing binary directly neither
validates edited C++ nor starts the [private Linux fixtures](../../../doc/development/test/test-suite.md#complete-validation-and-native-prerequisites).

For [races and hangs](../../../doc/development/test/concurrency-and-sanitizer.md#review-model-and-race-matrix),
trace who can still run and what each participant is waiting for. Follow
[GTK lifetimes](../manage-gtk-lifetimes/SKILL.md) for signals, replacement,
and teardown. Reproduce and verify [sanitizer findings](../../../doc/development/test/concurrency-and-sanitizer.md#sanitizer-findings)
with `bazel test --nocache_test_results` and the applicable `--config=asan`
or `--config=tsan`. On Linux and macOS, `--config=asan` also runs UBSan.
Checking compile flags alone never runs the case.
