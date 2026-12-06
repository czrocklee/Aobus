# Develop Aobus

Start with the [contributor workflow](../../CONTRIBUTING.md), then pick only the
guides your change touches. Product architecture and runtime invariants live in
the [system guide](../system/README.md); historical trade-offs live in
[decisions](../decision/README.md).

## Build, hosts, and CI

- [Build and run](build.md): native Bazel quick start, `./ao` (`ao.bat`) commands, Linux feature flags, Release IPO and `profile` builds, and managed build trees.
- [Bazel build system](bazel.md): direct Bazel setup without the portal, toolchains, sanitizer and coverage profiles, the completion gate, lint reports, and action caching.
- [macOS development](macos.md) and [macOS portability](macos-portability.md): Homebrew/Xcode/vcpkg setup, isolated AppKit launches and smoke scenarios, Core Audio prerequisites, and active `libc++`/Clang workarounds.
- [Windows development](windows.md): Visual Studio `.vsconfig`, `ao.bat` and direct Bazel selectors, WinUI runtime and UIA/desktop probes, and pinned LLVM SDK provisioning.
- [CI and Release validation](ci.md): change-scope routing, reproducing native lanes locally, manual Release validation, artifacts, and workflow/R2 caches.

## Code, schemas, and UI

| Task                                                     | Guide                                                                              |
| -------------------------------------------------------- | ---------------------------------------------------------------------------------- |
| Write C++ and name types, files, and callables           | [Coding style](coding-style.md), [naming convention](naming-convention.md)         |
| Change ownership, boundaries, or application-layer seams | [Design review](design-review.md), [UIModel organization](uimodel-organization.md) |
| Measure public API declarations, edges, and fan-out      | [Concept metrics](concept-metrics.md)                                              |
| Wire GTK widgets, signals, actions, or styling           | [GTK lifetime](gtk-lifetime.md), [GTK style](gtk-style.md)                         |
| Add or translate user-facing UI strings and locales      | [Localization](localization.md)                                                    |
| Evolve persisted settings or session YAML/plist schemas  | [Managed-state schemas](managed-state-schemas.md)                                  |
| Evolve the LMDB library schema or library YAML format    | [Library format changes](library-format-changes.md)                                |
| Author, move, or review repository documentation         | [Documentation maintenance](documentation.md)                                      |

## Test, lint, dependencies, and delivery

- [Testing](test.md): test admission, layer selection, fixtures, async/concurrency/sanitizer workflows, UIModel/GTK testing, coverage, performance review, and completion check selection.
- [Linting](linting.md): scoped `./ao check lint`, triage, suppressions, formatting, custom `aobus-*` checker development, and naming-check rules.
- [Dependency governance](dependency-governance.md) and [dependency upgrade](dependency-upgrade.md): pin authorities (`dependency-contract.json`, `shell.nix`, `vcpkg`, `MODULE.bazel`), `./ao check deps`, binary-distribution obligations, and upgrade procedures.
- [Commit messages](commit-message.md): Conventional Commit format, scopes, and review preparation.
