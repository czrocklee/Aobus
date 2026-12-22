# Design review

Use this guide proportionately when reviewing changes that alter ownership, public boundaries, lifetimes, abstractions, or layer placement across Runtime, UIModel, and frontends.
Raw line, file, and class counts do not substitute for behavioral evidence or the complete [concept vector](concept-metrics.md); a smaller diff can create broader caller obligations, while a larger implementation can isolate a difficult contract.

## Classify the change

Identify the kind of change before choosing review depth or validation evidence:

- **Fix:** restores an existing contract or invariant.
- **Architecture change:** moves factual authority, responsibility, dependency direction, or lifetime ownership.
- **Organization-only change:** rearranges code without changing behavior or authority. Moving an include under `detail/` or splitting a large `.cpp` file is organization-only when callers still coordinate the same state transitions or rely on the same representation.
- **Product behavior change:** alters an observable contract and updates its owning `system/` or `reference/` document.

A patch can span categories; never label a behavior or authority shift as organization-only merely because public syntax stays stable.

## Factual authority and lifetimes

Each mutable fact has one factual authority.
Other representations are valid as caches, projections, or snapshots only when their source, freshness, and invalidation or expiration boundary are explicit (for example, the live library view versus a playback context captured for an in-flight operation).

Draw construction and teardown in address order and verify the [published-lifetime](coding-style.md#composition-and-published-lifetimes) and [threading](coding-style.md#threading-and-callbacks) contracts alongside [concurrency validation](test/concurrency-and-sanitizer.md):

- Identify who starts work, who cancels it, what completion means, where failure surfaces, and which owner or executor must outlive the operation.
- Ensure every lifecycle-bearing object reaches its final address before publishing callbacks, subscriptions, provider registrations, restored state, or borrowed references.
- Give move-only composition roots `noexcept` move construction, deleted move assignment unless replacement has a proved contract, and inert moved-from destruction.
- When state is shared (`std::shared_ptr`), name the independent participant that may outlive the facade and the borrowed owner or executor that bounds its lifetime ceiling.
- Verify retire-before-cancel plus the drain or join step that keeps raw owner memory alive through every admitted callback; a weak or generation admission token alone never proves raw owner liveness.

## Responsibility and boundaries

A boundary earns its existence when it protects an independent responsibility, state model, contract, lifetime, or set of illegal states and makes changes more local and provable:

- Pass leaf consumers the narrowest capability their responsibility requires. Composition roots may know the full object graph because constructing and wiring that graph is their job; neither push composition knowledge into leaves nor hide graph construction behind indirection without an independent contract.
- Hide replaceable mechanism behind interfaces, never caller-relevant semantics such as completion, failure, cancellation, ownership, or borrowing. Prefer a narrow concrete API when mechanism substitution is not part of the contract.
- Keep independent interface dimensions orthogonal. When parameters, flags, or `std::optional` fields constrain one another, replace coupled fields past an input parser with an enum, `std::variant`, or narrower operation.
- Place tests at the lowest layer in [test authoring](test.md) that proves the contract, and choose injection or observation points using [testability seams](test.md#testability-seams). Never add production indirection solely to mirror test setup.

## Layer placement across Runtime, UIModel, and frontends

Physical target dependencies are necessary but insufficient; place surviving behavior by authority under the [system overview](../system/overview.md):

- **Runtime** ([execution](../system/execution.md), [failure and reporting](../system/failure-and-reporting.md)) owns cross-frontend source-of-truth state and service coordination. Commands update their authoritative snapshot and revision before publishing observations; no-op or rejected commands never manufacture a revision. Worker and backend callbacks marshal to the owning executor before mutating service state, and observational callbacks never let subscriber presence or return values choose Runtime policy.
- **UIModel** ([presentation](../system/presentation/README.md), [UIModel organization](uimodel-organization.md)) owns deterministic, toolkit-neutral presentation and interaction policy (drafts, gestures, view state, and UI-local preferences). It must never open storage transactions, control the audio engine, own retry or recovery loops, or reconstruct cross-service policy. View models accept stable values or narrow command ports and publish only when immutable view state changes.
- **Interactive frontends** translate platform input into one UIModel or Runtime action and semantic output into native widgets or terminal cells. The CLI calls Runtime directly without linking UIModel implementations. Interactive frontends share Runtime authority for equivalent actions: playback launch crosses as `ViewId` plus `TrackId` rather than a frontend-built row vector, presentation pickers pass typed preset IDs through [workspace commands](../system/workspace.md) (parsing text keys only at serialization/input boundaries), and table headers pass `ViewId` plus one `TrackColumnSort` to `ViewService::setColumnSort()` without altering `presetId`. Frontend code checking file availability includes `<ao/library/FileStatus.h>`, not manifest storage-layout headers.

Reject these shapes during review unless an owning `system/` contract documents an explicit seam:

- Frontend code opening LMDB transactions, constructing storage-backed sources, or running timers for Runtime persistence or retry policy.
- UIModel code including toolkit, LMDB store, player, engine, or backend headers, or platform types crossing into Runtime state.
- Public failure observers selecting recovery policy, or duplicated ordering, succession, filtering, or recovery logic across frontends.
- Whole-object `shared_ptr<Impl>` used only to survive one callback stack, or callback/provider binding before final placement.

### Standing boundary allowances

`./ao check` enforces layer rules through `script/ao/portal/guardrails.py`. Update the owning `system/` contract and guardrail together when a boundary genuinely changes; never add unowned local exceptions. These standing rules reflect intentional boundaries rather than migration debt:

- **`uimodel_core`:** permits `ao/library/RecordingDate.h` and `ao/library/Credits.h` as [presentation value types](../system/presentation/README.md), never library storage or write authority.
- **`gtk-leaf`:** permits `list/ListNavigationController.h` and `list/ListNavigationController.cpp` as the bounded [GTK Saved-List dialog composition root](../system/frontend/gtk.md), which never passes `AppRuntime` to leaf widgets.
- **TUI terminal title:** compiles format expressions via Core and evaluates the playing track through the Runtime library facade, whereas list predicates and transient filters use Runtime sources ([query evaluation](../system/query-evaluation.md)).

## Evaluating abstractions

Apply the public-role questions in [naming conventions](naming-convention.md#review).
Shared semantics or an independent contract, lifetime, or illegal-state boundary can justify an abstraction; surface similarity alone does not.
Compare a proposed abstraction against leaving code in place, extracting a free function or concrete helper, composing existing types, or splitting an implementation `.cpp` across caller obligations, failure paths, testability, and maintenance cost.

Investigate overengineering warning signs by checking the protected contract rather than shape alone:

- A generic framework with one consumer and no independent lifetime or boundary contract.
- Speculative extension hooks without a current extension requirement.
- Pass-through forwarding layers that add no policy, invariant, lifetime control, or dependency boundary.
- A base interface accumulating flags or hooks for unrelated cases, or platform exceptions leaking into shared models.

## Reviewing simplification

A simplification or refactor proposal must name the responsibility the current structure protects, where that responsibility moves, and which caller obligations (sequencing, cancellation, error handling, or lifetime) become implicit.
Deleting types is not simplification when it scatters the same coordination across callers.
Distinguish **hard dependencies** required for correctness or interface existence from **soft scheduling preferences** such as convenient implementation order.

Proportionate refactor proposals state the concrete problem, smallest sufficient change, behavioral and structural acceptance criteria, and [validation evidence](test/validation-and-review.md).
Concept-debloat refactors publish a comparable before-and-after vector via [concept metrics](concept-metrics.md) and evaluate the complete vector alongside ownership and behavior under [Decision 0017](../decision/0017-evaluate-concept-metrics-as-a-vector.md).
Valid review outcomes are **Implement**, **Narrow**, **Investigate**, or **Leave unchanged**.
