# Decision 0021: own test executables by runtime and link needs

Aobus organizes `test/` directories by functional contract while assigning test sources to executables strictly by runtime device/service needs and binary-level link interposition, restricting Catch2 tags to `[concurrency]` and `[.manual]`.

## Context

Testing a subsystem such as `test/audio/backend` combines pure data and
fake-collaborator tests, device-free SDK and error-refusal checks, tests that
must open a live OS audio endpoint or service, and tests that depend on
binary-specific symbol interposition.
Forcing one executable per directory either drags live-device prerequisites and
link interposition into fast unit suites or splits one functional contract
across artificial directory trees.

## Decision

Test directories remain functional — grouping cases by the subsystem contract
they verify regardless of platform or target binary — and a single directory may
feed multiple test executables.
A test file joins a live-backend or specialized binary only when its cases
require success against a real OS audio endpoint/service or binary-specific link
interposition; device-free SDK, null, fake, refusal, and owned subprocess-probe
tests stay in core unit binaries.

Validation gates select targets by purpose (fast inner loop, full completion
suite, sanitizer runs, and concurrency runs), while automatic runs always
exclude hidden `[.manual]` cases unless explicitly filtered.
Repository test audits permit exactly two Catch2 case markers — `[concurrency]`
and `[.manual]` — and reject any other tag.
This decision originally placed executable ownership in CMake target definitions;
[Decision 0022](0022-single-native-build-backend.md) superseded that build-backend
mechanism with the Bazel build graph while retaining the executable boundary and
tag rules reconciled by `./ao check`.

## Alternatives considered

- **One test executable per directory or layer:** forces functional test suites to fragment across separate directories just to match OS branches, live-device gates, or link flags.
- **One monolithic test binary:** burdens every fast unit run with live endpoint availability, heavy transitive link closures, and incompatible link-interposition flags.
- **A broad Catch2 tag taxonomy for layers or components:** drifts away from build-graph closures and runtime prerequisites that target groups already express cleanly.

## Consequences

- File path alone does not determine which executable runs a test case; the configured Bazel test targets audited by `./ao check` are authoritative.
- Introducing or removing any Catch2 tag requires revising this decision and updating the repository test-hygiene audit.

## Related documents

- [Test suite](../development/test/test-suite.md)
- [Validation and review](../development/test/validation-and-review.md)
- [Bazel build graph](../development/bazel.md)
- [Decision 0022: use Bazel as the single native build backend](0022-single-native-build-backend.md)
