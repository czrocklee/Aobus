# Coverage workflow

## Generating and inspecting coverage

Line-coverage measurement runs on Linux only in the Debug Bazel configuration (macOS and Windows
are rejected up front). Never guess uncovered lines from source or invoke `gcov`/`llvm-cov`
manually; run:

```bash
./ao measure coverage
```

Key options and measurement invariants ([build guide](../build.md), [Bazel guide](../bazel.md)):

- **Compiler and atomic counters:** GCC is the default target compiler; pass `--compiler=clang`
  for Clang/LLVM. Linux GCOV object compilation enforces `-fprofile-update=atomic`, and the
  portal strips ambient `LLVM_PROFILE_FILE`, `GCOV_PREFIX`, `GCOV_PREFIX_STRIP`, and
  `IGNORE_COVERAGE_COLLECTION_FAILURES` so host environment variables cannot skew or mask errors.
- **Suites and `--scope`:** `--suite default` (implicit) runs `core`, `application`, and
  `backend`; `--suite all` adds `cli`, `tui`, and `gtk`; or select a single named suite
  (`systemmedia`, `perf`, `tooling`, and `lint` are excluded). Repeatable
  `--scope <repo-relative-prefix>` narrows only the reported production lines under `lib/`,
  `include/`, `core/`, `app/`, or `frontend/`, without narrowing instrumentation or executed tests.
  Coverage excludes [recognized test directories](../linting.md#scope-behavior) from the denominator
  and rejects scopes targeting those directories or containing no measurable lines.
  Catch2 `--test_filter` is rejected because partial case runs invalidate module coverage denominators.
- **Strict verification and private headers:** every selected test runs once, unsharded and
  uncached. A `--run_under` wrapper validates each `.gcno`/`.gcda` pair and reconciles strict
  target-SDK `gcov` / `llvm-cov gcov` counts with Bazel's combined LCOV output, using
  [`bazel/rules_cc_coverage_private_headers.patch`](../../../bazel/rules_cc_coverage_private_headers.patch)
  so implementation-dependency virtual headers retain zero-hit and hit line mappings.
- **Receipts and exit codes:** each run writes `<tree>/coverage/run-<id>/coverage.lcov` and
  `receipt.json` (printing `report: <path>` on stdout on exit `0`, or `receipt: <path>` on
  stderr when available on failure; directory IDs are random, not chronological). Treat
  `status == "passed"` in `receipt.json` after exit `0` as the sole success proof; use
  `./ao check instrumentation` (`status == "analysis-passed"`) when checking profiling graph
  rules without compiling or running tests.

The project target is **`> 95%` line coverage** across measured C/C++ sources. Line coverage
never proves thread safety; use [concurrency and sanitizer validation](concurrency-and-sanitizer.md)
for cross-thread paths.

## Closing coverage gaps

Design cases around public contracts, invalid/corrupted inputs, boundary IDs, and non-zero
fixture fields (`rating = 5`, `codecId = 3`) rather than chasing line hits with assertion-free
calls. Common `#####` zero-hit patterns in Aobus include:

- **Deferred executor lambdas:** `executor.dispatch([this] { ... })` bodies stay unhit when a
  test never drains its `ManualExecutor`/`QueuedExecutor` or fires the mock callback.
- **Single vs batch fast paths:** mutation paths branching on `ids.size() == 1` vs
  `ids.size() > 1` need explicit cases for both cardinalities.
- **Set-difference branches:** `std::flat_set`, `std::ranges::unique`, and
  `std::ranges::set_difference` branches require overlapping input sets so `inserted`,
  `updated`, and `removed` buckets all populate.
- **YAML edge cases:** `ryml` optional/default/`has_child()` branches need missing keys, zero
  scalars, and malformed node kinds.

Follow a tight loop when raising coverage on a module:

1. Run `./ao measure coverage --scope <prefix>` and inspect uncovered `#####` regions in
   `coverage.lcov`.
2. Read the surrounding C++ contract to identify the missing behavioral condition.
3. Add a focused `TEST_CASE` or `SECTION` in the owning Catch2 test file.
4. Rerun `./ao measure coverage --scope <prefix>` to confirm the lines are exercised and the
   percentage exceeds `95%`.
