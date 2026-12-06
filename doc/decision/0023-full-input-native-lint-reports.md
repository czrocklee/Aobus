# Decision 0023: keep full declared inputs for native lint reports

Native C++ lint actions run stock `clang-tidy` with the full declared target input closure on every Bazel cache miss rather than dynamically pruning headers or tracing accessed files.

## Context

Broad `cc_library` header globs caused `clang-tidy` actions in `./ao check` to
rerun across downstream targets whenever an unincluded header changed.
Prototype experiments tried dynamic input pruning (`unused_inputs_list`),
include-scanner prefiltering, custom frontend drivers, and file-access tracing
to skip reruns after edits to unused headers.

## Decision

Retain Bazel's standard action cache keyed on full declared target inputs and
invoke stock `clang-tidy` with the Aobus lint plugin on every cache miss.
Accept redundant local lint reruns when shared targets change, and reduce
unnecessary fan-out by splitting coarse `cc_library` header targets along real
API boundaries rather than hiding declared inputs from `clang-tidy`.

## Alternatives considered

- **Prune unincluded files or directories via include pre-scanning:** dropping unincluded sibling headers suppressed fix-it notes (such as suggesting `Fragment.h` when `Fragment.cpp` was included), and pruning include directories altered `__has_include` resolution on relative `..` paths and hid failing header assertions.
- **Replace the `clang-tidy` driver with a custom wrapper:** reported false-clean results when the Aobus lint plugin was omitted, requiring a full-input stock verification pass anyway.
- **Trace stock `clang-tidy` file reads to mark headers unused:** missed newly created optional headers outside the prior trace, interacted unsoundly with sandbox-path macros such as `__BASE_FILE__`, and required a second traced invocation per miss without delivering any net whole-command speedup.

## Consequences

- `./ao check` never serves a stale false-clean lint report caused by missing peer headers, pruned search directories, or skipped plugin checks, at the cost of redundant `clang-tidy` executions when coarse header targets change.
- Reducing lint rebuild fan-out belongs to `BUILD.bazel` target granularity (splitting broad header globs along public API boundaries while preserving header lint coverage).
- Any future lint-caching proposal must prove byte-identical warnings, notes, and compiler errors across failure-and-repair edits against stock `clang-tidy` on cold and incremental local builds.

## Related documents

- [Bazel build graph](../development/bazel.md)
- [Linting](../development/linting.md)
- [Checker development](../development/lint/checker-development.md)
