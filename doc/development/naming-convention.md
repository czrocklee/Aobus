# Naming conventions

This guide defines project-owned identifier, role, file, and function naming rules.
Mechanical placement audits and type-aware clang-tidy rules are documented in [naming checks](lint/naming-checks.md); Catch2 test names and tags are owned by [testing](test.md).

## Principles

A name states a contract, owner, lifetime, or boundary.
Choose the narrowest domain noun that holds across all supported cases, and omit role suffixes when a plain noun is sufficient:

- Never name a type after its storage shape, current caller, or implementation mechanism when a domain contract exists, and never add a wrapper solely to get a role-shaped name.
- Prefer domain-prefixed free functions for stateless behavior; state, identity, lifetime, or invariants justify a type.
- Keep established external API, framework, protocol, and file-format vocabulary at its boundary and translate it before exposing project-owned APIs.
- When renaming a public type during consolidation, update its file, symbols, variables, methods, tests, build targets, and docs in the same change.

## Enforcement

Semantic role and vocabulary choices belong to code review; `./ao check lint` naming audits, custom `aobus-*` checks, and `readability-identifier-naming` enforce the mechanical and type-aware subset (see [naming checks](lint/naming-checks.md#enforcement)). Never encode fuzzy semantic inference as a regex with exception lists.

## Identifier forms

- **Types, classes, enums, scoped enumerators, aliases, and concepts:** `PascalCase` (normal acronym casing: `ResourceId`, not `ResourceID`; concepts name capabilities without `C` prefix or `Concept` suffix, such as `Arithmetic`; constrained template parameters use descriptive `PascalCase`, reserving `T` for a single unconstrained type).
- **Functions, methods, parameters, non-static `const` or mutable locals, and passive `struct` fields:** `camelCase`.
- **Class non-static data members:** `_camelCase` (reconsider promoting a passive `struct` to a `class` once it acquires invariants or encapsulation).
- **`constexpr` variables and namespace, static, or class constants:** `kCamelCase`.
- **Spelling:** use `cancelled` in project identifiers (`canceled` only when matching an external API).

Spell words in full (`rowIndex`, `byteOffset`, `dictionaryId`, `transaction`, `argument`, `metadata`) except for this closed short-form set when no domain noun is more specific:

- `id`, `ids`, `min`, `max`, `lhs`, `rhs`
- `config`, one-call `ctx`, generic `val`, `str`, and `ao::Result` `res`
- tiny-loop `i`, `j`, iterator `it`, conversion `src`, `dst`, variadic `args`
- handle `db`, temporary `temp`, coordinates `x`, `y`, chrono points `tp` or `t0`..`tN`

### Pointer, optional, result, and time names

- **Managed pointers (`std::unique_ptr`, `std::shared_ptr`, `std::weak_ptr`, `Glib::RefPtr`):** end variables and members in `Ptr` (`_storePtr`, `providerPtr`). Never put `Ptr` on raw observer pointers (`_saveButton`, `targetWindow`), references, spans, iterators, handles, callbacks, or factory functions (`makeRuntime()`), and never use Hungarian `pX` / `_pX` prefixes.
- **Objective-C ARC pointers:** keep native spellings without `Ptr` (`_window`), prefix project Objective-C classes with `Aobus`, and preserve Cocoa `init` / `new` / `copy` / `mutableCopy` selector semantics.
- **Optionals (`std::optional<T>`):** prefix variables, parameters, and fields with `opt` (`optTrackId`), never functions or types.
- **Results (`ao::Result<T>`):** name variables, parameters, and fields `res`/`_res` or `*Res`/`_*Res` (`openRes`, `_openRes`), never `result` or `_result`; functions returning `ao::Result<T>` name the operation without a `Res` or `Result` suffix.
- **Time:** name `std::chrono` durations after the phenomenon (`timeout`, `elapsed`, `retryDelay`) and numeric counts with explicit units (`timeoutMs`, `frameCount`). Name the instant of a recorded or scheduled event with an event phrase followed by `At` (`clickedAt`, `writtenAt`, `expiresAt`); lint checks only that spelling, and review judges whether the phrase names an event. Keep `Time` for a thing's position on a timeline (`frameTime`) or an established external term (`lastWriteTime`), bare positional nouns (`start`, `end`, `deadline`, `now`) for span endpoints and limits, and `timestamp` for serialized/protocol fields.

## Choosing a role

Walk this order and stop at the first matching contract:

1. Passive data -> payload role (`State`, `Snapshot`, `Config`, `Options`, `Spec`, `Descriptor`, `Request`, `Reply`, `Outcome`, `Result`, `Progress`).
2. Authoritative state, derived read, or live conversation -> `Store`, `Cache`, `Source`, `Projection`, `Service`, or `Session`.
3. Toolkit-neutral UI state -> `ViewModel`, `InteractionModel`, `EditorModel`, or `FormModel`.
4. Pipeline step -> `Plan`, `Operation`, `Compiler`, `Evaluator`, `Builder`, or `Factory`.
5. Boundary crossing -> `Adapter`, `Bridge`, `Provider`, `Reader`, `Writer`, `Importer`, `Exporter`, `Parser`, `Formatter`, `Resolver`, or `Codec`.
6. Native UI surface -> `Widget`, `Dialog`, `Panel`, `Component`, `Controller`, `Coordinator`, `Host`, or `Bridge`.
7. Plain domain noun (use bare `Model` only as a last resort).

### Role table

| Family                     | Roles and contract                                                                                                                                                                                                                                                                  |
| -------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Authority and lifetime     | `Service` owns a Runtime side-effect boundary; `Session` owns a bounded active conversation; `Store` owns source-of-truth state or persistence access.                                                                                                                              |
| Derived reads              | `Source` supplies ordered membership or streams; `Projection` derives a read model; `Cache` retains invalidatable non-authoritative data.                                                                                                                                           |
| UIModel state              | `ViewModel` publishes UI state and actions; `InteractionModel` owns transient gestures; `EditorModel` / `FormModel` owns editable drafts and validation.                                                                                                                            |
| Pure definition and choice | `Schema` defines valid structure; `Catalog` is a static/semi-static inventory; `Policy` makes deterministic decisions; `Recommender` selects a default.                                                                                                                             |
| User flow and execution    | `Workflow` runs a short-lived multi-step operation; `Plan` describes computed work; `Operation` owns one stateful execution; `Compiler` lowers declarations; `Evaluator` executes a plan or rule.                                                                                   |
| Construction               | `Builder` constructs incrementally; `Factory` selects an implementation family (ordinary values use constructors or `make*` functions).                                                                                                                                             |
| Boundary adaptation        | `Adapter` reshapes an interface; `Bridge` crosses an external protocol/framework; `Provider` supplies a backend capability.                                                                                                                                                         |
| Data boundaries            | `Reader`/`Writer` perform scoped access; `Importer`/`Exporter` own durable interchange; `Parser` decodes syntax/bytes; `Formatter` produces display text; `Resolver` binds IDs using context; `Codec` converts editable text and typed values both ways.                            |
| Passive values and wiring  | `State` (passive current data), `Snapshot` (point-in-time copy), `Config` (required setup values), `Options` (optional knobs), `Spec` (requested shape), `Descriptor` (capability metadata), `Dependencies` (constructor collaborator bundle), `Context` (one-call borrowed input). |
| Frontend surfaces          | `Widget`, `Dialog`, `Panel`, and `Component` own native/terminal surfaces; `Controller` handles one surface's events; `Coordinator` sequences multiple owners; `Host` owns placement/lifetime.                                                                                      |
| Test support               | `Fixture` owns test setup lifetime; `TestSupport` shares setup/assertions; `Fake*`, `Mock*`, `Spy*`, and `Stub*` types belong in [recognized test directories](linting.md#scope-behavior).                                                                                          |

Reserve `View` for non-owning Core read views or workspace views, and bare `Editor` for frontend surfaces. Keep local framework idioms (`*Object`, `*Deleter`, `*Hash`, `*Proxy`, `*Tag`) scoped to their mechanisms.

## Files and ownership

Treat each public header as a cohesive feature capsule named after its principal contract; partition `.cpp` implementations by algorithm or platform without adding extra public headers, and group tests by behavior.
Use singular feature directories (see [UIModel organization](uimodel-organization.md) for `ao::uimodel`), and avoid catch-all filenames (`Common`, `Types`, `Utils`, `Helpers`, allowing plural `*Helpers` only in [recognized test directories](linting.md#scope-behavior), `tool/`, or `detail/`).
Never use static-only classes to simulate namespaces.
Name Python modules in `snake_case` (`build_env.py`, `appkit_process.py`), prefixing unit modules in `test/script/` with `test_`.

## Function names

- **Accessors:** name the value directly (`library()`, `rootPath()`, `trackCount()`), reserving `get*` for external retrieval, nontrivial work, or foreign API parity.
- **Direct `bool` functions:** prefix with `is*`, `was*` (recorded past outcome), `has*`, `can*`, `should*`, `supports*`, `needs*`, `matches*`, `accepts*`, `covers*`, or action `try*`. Exact conversions `asBool` and `readBoolOr` plus standard vocabulary (`empty`, `contains*`, `startsWith*`, `endsWith*`, `compare_exchange_strong`/`weak`) and proved foreign overrides remain valid; see [bool function proof](lint/naming-checks.md#bool-function-proof).
- **`ao::async::Task<T>` functions:** end every named coroutine, forwarder, or helper whose direct return type is `Task<T>` in `Async` (`sleepForAsync`, `whenAllAsync`), excluding lambdas and launchers returning `void`, `TaskHandle`, or `Future`; see [async function proof](lint/naming-checks.md#async-function-proof).
- **Consistent domain verbs:**
  - `find*` (optional miss), `lookup*` (keyed authority), `resolve*` (contextual binding), `require*` (fail-closed)
  - `read*`/`write*` (I/O or bytes), `load*`/`save*` (persistence), `fetch*` (async/remote)
  - `create*` (domain/persisted entity), `make*` (C++ value), `build*` (compound assembly)
  - `prepare*` -> `execute*` -> `apply*` -> `commit*` -> `publish*`
  - `update*` (explicit input), `refresh*` (recompute/reread), `reset*` (defaults), `clear*` (empty contents), `remove*` (membership), `delete*` (entity)
  - `open*`/`close*` (resource/session/window), `start*`/`stop*` (activity; use `initialize*` only when a framework requires post-construction setup)
  - `show*`/`hide*`, `present*` (top-level), `reveal*` (internal region), `dismiss*` (transient)
  - `cancel*` (cooperative), `abort*` (forced), `reject*` (inadmissible input)
  - `on*` (subscription/slot), `handle*` (event consumer), `emit*`/`notify*`/`post*`/`enqueue*` (producer), `register*` / `subscribe*` / `connect*`, past-tense facts (`*Changed`, `*Completed`, `*Failed`)
- **Escape hatches:** never encode ordinary C++ ownership in verbs (`own*`, `borrow*`, `retain*`). Use `*Unchecked` for skipped-validation internals and `*Unsafe` only for genuine lifetime, threading, or security hazards.

## Boundary vocabulary

Confine foreign spellings (LMDB `txn`, PipeWire `dict`/`param`, ALSA `params`, MP4 `meta`, persisted keys, CLI flags) to their adapter layers.
Use `layout` as a verb only for UI measurement/allocation; `*Layout` nouns remain valid for binary record layouts and declarative shell documents.

## Review

Ask three questions of any proposed public role:

1. What does it own?
2. What does it guarantee beyond the types it contains?
3. Which correctness contract is lost if it is deleted?

If none has a concrete answer, fold the declaration into its real owner or make it a free function.
Compare broader structural tradeoffs with [design review](design-review.md), verify layer contracts in [system documentation](../system/README.md), record high-reversal-cost rationale in [decisions](../decision/README.md), and follow [documentation maintenance](documentation.md) when updating docs.
