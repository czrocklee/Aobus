# Decision 0022: use Bazel as the single native build backend

Aobus builds all native products, generated assets, lint actions, and tests from one first-party Bazel graph while retaining Nix, vcpkg, and NuGet as external dependency resolvers.

## Context

Day-to-day C++ development across Core, four frontends, the CLI, custom
Clang-Tidy plugins, and generated i18n/layout resources depends heavily on fast
incremental edit-build-test cycles and expressive custom build rules.
Maintaining CMake slowed custom rule authoring and incremental target selection,
while adopting Bazel raised the question of whether to keep CMake alongside it
or replace external package managers at the same time.

## Decision

Use a single first-party Bazel build graph (with `fastbuild` for ordinary
development and CI) for all native targets, resource codegen, lint aspects, and
test ownership ([PR #151](https://github.com/czrocklee/Aobus/pull/151)).
Keep Nix on Linux, vcpkg on macOS and Windows, and pinned NuGet packages for
WinUI as external dependency providers imported into Bazel via governed
repository rules rather than migrating third-party C++ builds into Bzlmod.

Bazel target declarations become the sole authority for
[Decision 0021](0021-own-test-executables-by-runtime-needs.md) test-executable
ownership, audited directly against the completion graph.

## Alternatives considered

- **Stay on CMake alone:** avoids migration work, but retains the incremental workflow and scripting ergonomics the maintainers chose to replace.
- **Maintain CMake and Bazel in parallel:** doubles maintenance and review across every source list, platform `select` branch, codegen pipeline, and test-ownership check.
- **Build third-party dependencies inside Bazel/Bzlmod:** discards mature Nix, vcpkg, and WinUI NuGet binary ecosystems when repository import rules already bridge governed SDKs cleanly.

## Consequences

- Native compilation, codegen, lint reports, and test-ownership audits share one Starlark source of truth with no secondary build manifest to synchronize.
- Contributors maintain custom Starlark rules and platform SDK import definitions rather than stock CMake presets, and graph membership alone still never substitutes for executing a test target.

## Related documents

- [Bazel build graph](../development/bazel.md)
- [Build workflow](../development/build.md)
- [Dependency governance](../development/dependency-governance.md)
- [Test suite](../development/test/test-suite.md)
- [Decision 0021: own test executables by runtime and link needs](0021-own-test-executables-by-runtime-needs.md)
