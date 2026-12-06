# How Aobus works

Aobus exposes GTK, WinUI, AppKit, TUI, and CLI frontends over shared application-runtime, UIModel, and Core C++ libraries. Start with the [system overview](overview.md) for code-layer boundaries, dependency direction, and composition roots, or go directly to the contract domain you are changing.

## Subsystems and domain models

| Question                                                                      | Contract                                    |
| ----------------------------------------------------------------------------- | ------------------------------------------- |
| How do library storage, scans, mutations, and live projections fit together?  | [Library](library/README.md)                |
| How do playback commands become a decoded audio stream?                       | [Playback](playback/README.md)              |
| How are track predicates, format expressions, and completions evaluated?      | [Query evaluation](query-evaluation.md)     |
| How are encoded audio containers and tags recognized and read?                | [Media reading](media-reading.md)           |
| How does artwork travel from media files and caches to frontend surfaces?     | [Cover art delivery](cover-art-delivery.md) |
| Who owns open views, navigation history, selection, and workspace restore?    | [Workspace](workspace.md)                   |
| Which policy belongs to runtime, UIModel, or a native frontend?               | [Presentation](presentation/README.md)      |
| How are shell layouts, component adaptation, and keyboard shortcuts composed? | [Shell](shell.md)                           |
| What differs across GTK, WinUI, AppKit, TUI, CLI, and MPRIS adapters?         | [Frontends](frontend/README.md)             |

## Cross-cutting contracts

- [System overview](overview.md): layer responsibilities, executable boundary rules, and end-to-end control flows.
- [Runtime execution and signals](execution.md): callback-executor affinity, worker pools, `LifetimeScope`, cooperative cancellation, and `Signal`/`Subscription` delivery.
- [Interactive session lifecycle](session-lifecycle.md): `AppRuntimeOwner` final placement, restoration, checkpoints, and ordered teardown across GTK, WinUI, AppKit, and TUI.
- [Desktop library lifecycle](desktop-library-lifecycle.md): shared `ao::desktop` root selection, startup planning, detached successor handoff, and durable-root playback gates.
- [Failure and reporting](failure-and-reporting.md): outcome channels, recovery authority, `Error` semantics, fatal diagnostics and sink lifetime, permitted exception transports, and `NotificationService`.
- [Persistence and versioning](persistence/README.md): persisted data classes, upgrade policy, LMDB operations, `ConfigStore`, `ao::yaml`, and atomic file replacement.
- [Unicode text](unicode-text.md): strict UTF-8 validation, NFC admission, locale-independent caseless keys, and extended grapheme cluster boundaries.

Exact command grammars, file schemas, and wire protocols live in the [reference guide](../reference/README.md). Build, test, and lint workflows live in the [development guide](../development/README.md), and architectural rationale lives in [decisions](../decision/README.md).
