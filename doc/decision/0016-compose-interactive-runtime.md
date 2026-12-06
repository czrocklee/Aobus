# Decision 0016: compose the interactive runtime

`AppRuntimeOwner` owns `CoreRuntime` by private composition rather than inheritance and lends fixed-address `AppRuntime`, `LibraryCommands`, and `LibraryJobs` borrows to interactive frontends.

## Context

Modeling the interactive runtime as a subclass of `CoreRuntime` implicitly exposed protected Core storage primitives to interactive code, required virtual initialization and shutdown hooks, and allowed frontend features such as smart-list previews to bypass runtime services and touch `MusicLibrary` directly.
At the same time, passing broad nullable dependency structs through shell and layout builders obscured each component's actual collaborators, while the CLI needed the smaller storage/async graph without playback, workspace, or interactive cache lifetimes.

## Decision

`AppRuntimeOwner` is the final interactive composition handle: its private implementation owns one `CoreRuntime` as its first member ahead of interactive collaborators (`ResourceByteMemoryCache`, `ViewService`, playback services, `WorkspaceService`, and session persistence) so reverse destruction and explicit `shutdown()` always retire interactive borrowers before Core.
`AppRuntimeOwner` lends non-owning `AppRuntime`, `LibraryCommands`, and `LibraryJobs` references that stay at fixed addresses across owner moves, while `AppRuntime` neither inherits from, converts to, nor exposes `CoreRuntime` or raw `MusicLibrary`.

`CoreRuntime` remains the standalone composition root for CLI and offline workflows, and both roots construct exclusively through `Result`-returning factories.
Frontend wiring passes exact collaborator references at construction or component registration, restricting build-context structs to generation-bounded values rather than introducing service locators or retained nullable dependency bags.

## Alternatives considered

- **Public or protected inheritance from `CoreRuntime`:** keeps implicit substitutability or initialization/shutdown coupling and turns raw-storage encapsulation into an unenforced review convention.
- **Expose a `core()` accessor on a composed runtime:** recreates full `CoreRuntime` authority leakage behind one extra method call.
- **One universal runtime for CLI and GUI:** burdens CLI commands with unused playback, workspace, config-store, and cover-cache lifetimes.
- **Service locator or DI container:** turns compile-time constructor dependencies and lifetime ordering into unchecked runtime lookups.
- **Retained nullable dependency aggregates:** hides each view component's true capability surface behind optional fields.

## Consequences

- Interactive frontends can reach only audited `AppRuntime` services and explicitly granted mutation/job capabilities, while the CLI retains a minimal runtime graph.
- Adding a cross-frontend capability requires an explicit forwarding method on `AppRuntime`, and member/shutdown order inside `AppRuntimeOwner` is a strict lifetime invariant.
- Component registration sites spell concrete constructor arguments explicitly, making capabilities and lifetimes compiler-checked.

## Related documents

- [System overview](../system/overview.md)
- [Session lifecycle](../system/session-lifecycle.md)
- [Shell](../system/shell.md)
- [Design review](../development/design-review.md)
