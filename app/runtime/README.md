# Application runtime

`//app/runtime:runtime` composes Core mechanisms into frontend-neutral application behavior.
GTK, TUI, WinUI, and AppKit consume this layer directly or through UIModel. The CLI calls Runtime directly. Toolkit objects and rendering policy belong outside Runtime.

## Work in this layer

- Use `CoreRuntime` for the non-interactive library and command graph. Use `AppRuntimeOwner` to compose the interactive graph and borrow its services through `AppRuntime`.
- Keep application truth here: library commands and publication, sources and projections, workspace/view state, playback, notifications, and managed application state.
- Let composition roots supply platform paths, executors, and platform facilities. Runtime derives per-library locations but does not discover desktop state directories or run a frontend event loop.
- Preserve stable placement and teardown ordering before adding a borrower or subscription. The [session lifecycle contract](../../doc/system/session-lifecycle.md) owns those requirements.

The [system overview](../../doc/system/overview.md) explains dependency direction; [subsystem topics](../../doc/system/README.md) own the detailed behavior and tests.
Use [design review](../../doc/development/design-review.md) for change review.

## Headers and consumers

Repository consumers depend on `//app/runtime:runtime` and include headers from `app/runtime/include/ao/rt/` as `<ao/rt/...>`.
Implementation-private headers live in `src/`. White-box tests use restricted targets for the headers they need.
Shared test fixtures live in `testing/`; the Runtime suites and their private helpers live in `test/`.
These are application interfaces, not an installed or independently versioned Core SDK.
Public Core headers live under `core/<component>/include/ao/`; application dependencies must not leak back into Core.

[`BUILD.bazel`](BUILD.bazel) owns sources and target visibility; the shared [architecture audit](../../script/ao/portal/guardrails.py) checks layer boundaries across sources and tests.
