---
id: persistence.yaml-adapter
---

# Reusable YAML adapter

## Scope

This specification owns the current behavior of the Core `ao::yaml` mechanisms in [`RymlAdapter.h`](../../../include/ao/yaml/RymlAdapter.h) and [`Serialization.h`](../../../include/ao/yaml/Serialization.h): RapidYAML callback construction, in-place and arena parsing, optional limits on alias copying, callback and source lifetime requirements, complete-file reading, borrowed node views, map and sequence validation, explicit map readers and writers, explicitly directed sequence traversal, required-child lookup, bounded field context, arena-owned key and value writes, and strict scalar conversion.
It also describes the scalar escaping shared by callers of the governed RapidYAML writer.

It does not own a YAML document schema, reflection-derived aggregate mapping, enum or identifier representation, reflected emission, group behavior, atomic file replacement, semantic validation, version migration, or a caller's public error translation.
Those contracts belong to the grouped store, model schema, payload specification, format reference, and semantic owner above this adapter.

The adapter is not a persistence service.
It provides reusable parsing and tree helpers to managed configuration, library interchange, layout documents, component state, CLI test support, and other code that owns its own document boundary.

## Code boundary

The [system architecture](../overview.md) places reusable parsing mechanisms in Core libraries.
The [persistence and managed-state architecture](README.md) places `ao::yaml` below application runtime, UIModel, frontend stores, paths, and application schemas.

The public implementation is split between declarations and type-dependent templates in [`include/ao/yaml/RymlAdapter.h`](../../../include/ao/yaml/RymlAdapter.h) and [`include/ao/yaml/Serialization.h`](../../../include/ao/yaml/Serialization.h), plus concrete definitions in [`lib/utility/RymlAdapter.cpp`](../../../lib/utility/RymlAdapter.cpp) and [`lib/utility/Serialization.cpp`](../../../lib/utility/Serialization.cpp).
These surfaces are exposed through the `ao_utility` public include and RapidYAML dependency configured by [`lib/utility/BUILD.bazel`](../../../lib/utility/BUILD.bazel).
It cannot depend on application runtime, UIModel, a frontend, logging policy, or an application payload type.

Managed-state schemas are owner-local application code layered above the adapter.
[`Reflect.h`](../../../include/ao/yaml/Reflect.h) is a separate one-way reflected output mechanism; `ConfigStore` never selects it, and it is not a managed-state reader or schema authority.

## Terminology

- A **callback state** is an `ErrorCallbackState` owning the source name used in parse and alias-resolution diagnostics.
- A **source buffer** is the mutable `std::vector<char>` passed to in-place parsing.
- A **tree arena** is memory owned by a `ryml::Tree` for copied input, keys, and values.
- A **borrowed view** is a `std::string_view`, `ryml::csubstr`, or `ryml::substr` that does not own its referenced bytes.
- A **scalar conversion** parses one complete scalar into an arithmetic or string value without applying payload semantics.
- A **field context** is a bounded diagnostic path assembled from owner-supplied map and field names.
- An **unknown-key policy** tells `validateMapKeys()` either to reject keys outside an owner-supplied allowlist or to permit dynamic keys while still rejecting duplicates.
- A **map writer** creates one mapping and writes only the literal scalar or child fields requested by its caller.
- A **map reader** validates one caller-supplied key policy and assigns only the required or optional scalar and child fields requested by its caller.
- A **sequence helper** traverses one explicitly selected sequence through a caller-supplied element writer or reader; it does not discover an aggregate schema.
- A **translation boundary** is an adapter operation that converts its private RapidYAML callback carrier, or a caller that interprets a returned failure, according to the public outcome contract.

## Invariants

- `parseInPlace()`, `parseInArena()`, and `resolve()` borrow the callback state only for the duration of the call. They leave the tree with fail-fast callbacks on every exit, including exception unwinding.
- `parseInPlace()` mutates and borrows the supplied source buffer; the buffer must outlive the parsed tree's use of source-backed nodes.
- `parseInArena()` copies the supplied source into the tree arena; the input `string_view` need not outlive the call.
- Arena-copied keys and values remain valid only while the owning tree and the corresponding arena storage remain valid.
- Node key and scalar views are borrowed and never extend tree or source lifetime.
- Numeric conversion accepts only complete scalar consumption and a value representable by the destination type.
- A failed strict scalar conversion does not modify the caller's destination value.
- Boolean conversion accepts only the exact lower-case strings `true` and `false`.
- String conversion rejects YAML null and accepts a present non-null scalar, including an empty string.
- Map-key validation rejects entries without keys and duplicate keys under both unknown-key policies.
- `MapReader` retains its first structural, scalar, nested-value, or sequence failure and performs no later field assignments after that failure.
- A missing optional `MapReader` scalar or nested value preserves its destination; a malformed present value is a failure.
- A present YAML null is not a missing optional string; strict conversion returns `FormatRejected` and preserves the destination.
- `MapWriter` retains the first nested-value or sequence-writer failure and appends no later fields after that failure.
- Sequence deserialization requires a sequence and reports element failures with a bounded numeric index in the caller's context.
- Caller-provided field context is bounded to 160 bytes, including the `...` truncation suffix. This is not a limit on the complete parser or I/O diagnostic.
- The adapter does not assign schema meaning, validate enum membership, select defaults, or decide whether a malformed value may be skipped.
- The adapter has no shared global callback state, parser singleton, lock, asynchronous work, or cancellation point.

## State model

There is no process-wide parser state. A tree can outlive its parse's diagnostic state, but a cached in-place document still needs its input buffer for as long as any source-backed node is used. `ConfigStore` retains that buffer with the tree. An arena-parsed tree instead owns its input bytes.

## Commands and transitions

### Callback construction

`callbacks()` returns fail-fast callbacks for ordinary tree operations. A RapidYAML callback outside the recoverable parse or alias-resolution boundary enters the AO fatal facility.

### Parsing

`parseInPlace(tree, buffer, state)` parses the complete mutable buffer in place. `parseInArena(tree, source, state)` copies the source into the tree before parsing. After a successful parse, `resolve()` can resolve aliases.

All three operations return `Result<>`. RapidYAML diagnostics at these boundaries become `FormatRejected` with the source name and reason. Parse diagnostics include YAML line and column when available. Basic and tree-visit diagnostics report the source name and reason without coordinates. Unrelated exceptions are not translated. Fail-fast callbacks are restored on every exit and do not retain the callback state. A tree left by a rejected operation is not a usable document.

### Alias resolution

`resolve()` accepts an optional cumulative budget for one call. It counts alias-copied nodes, including scalar reference assignments, and logical bytes of copied keys and values.
The patched RapidYAML resolver charges each copy before making it. Each use of an aliased scalar counts even if the resolver reuses the same backing bytes.
A collection alias spends one node for the destination and one for each copied descendant. Literal data that is not copied through aliases does not count. Map merges charge only the entries actually copied. A quoted `"<<"` key is an ordinary key, not merge syntax.

Exceeding either ceiling returns `FormatRejected`. Anchor-name lookups and merge-key comparisons are unmetered, including work done before a copy is rejected. The budget does not limit the source size, parsing, CPU time, total memory, or nesting depth. `resolve(tree, state)` has no alias copy budget by default; callers such as [library YAML transfer](../library/yaml-transfer.md#alias-resolution-and-input-size) choose their own limits.

### Tree emission

Callers use RapidYAML's emitters directly.
Aobus applies the [same source patch](../../../config/vcpkg/ports/ryml/escape-scalar-nul.patch) to its governed RapidYAML builds, so the writer handles NUL escaping for all callers without changing the source tree or its scalar bytes.

The writer emits a NUL byte in a mapping key or scalar value as `\0` inside a double-quoted YAML scalar or as `\u0000` inside a JSON string.
A literal backslash followed by `0` remains two characters: in double quotes, `"\\0"` represents those characters, not NUL.
The rule applies to scalar payloads, not YAML syntax tokens such as tags, anchor names, and alias names. It does not add support for arbitrary binary input.

### File reading

`readFileResult(path, optMaxBytes)` reads a regular file as binary bytes. It sizes the buffer from the stream's inspected extent and requires a complete read of that extent.
It returns:

| Condition                                                                                           | Result                                    |
| --------------------------------------------------------------------------------------------------- | ----------------------------------------- |
| A path is found not to be a regular file, or open, size inspection, seek, or complete read fails    | `IoError` with path context.              |
| The inspected size exceeds `optMaxBytes` or cannot be represented by the buffer or stream size type | `ValueTooLarge` before buffer allocation. |
| Complete read succeeds, including a zero-length file                                                | The byte vector.                          |

The ceiling defaults to absent; the adapter does not select a document-size policy.
The helper does not impose text serialization, terminator, newline, or YAML validation.
Allocation, path-string conversion, and unrelated standard-library exceptions are not broadly converted to `IoError`.

There is no throwing file-read compatibility wrapper.
Callers use `readFileResult()` and preserve or deliberately translate its `Error`.

### Tree and node helpers

`toCsubstr()` borrows the input bytes without copying. `findChild(node, key)` returns the matching child reference or an unreadable reference when absent.
`setKey()` and `setValue()` copy their input into the tree arena, so the caller's string storage need not outlive the call.

`scalarView()` and `keyView()` return an empty view when the node lacks the corresponding value or key.
An empty returned view alone therefore does not distinguish absence from a present empty scalar; callers use RapidYAML's `has_val()` or `has_key()` when that distinction matters.

`requireMap(node, context)` and `requireSequence(node, context)` return `FormatRejected` unless the node has the requested kind.
They do not reinterpret null, a scalar, or the other container kind.

`validateMapKeys(node, allowedKeys, context, policy)` first requires a mapping, then rejects keyless and duplicate entries.
With `UnknownKeyPolicy::Reject`, it also rejects every key outside `allowedKeys`.
With `UnknownKeyPolicy::Allow`, dynamic keys are accepted but duplicate detection remains active.
The helper validates structural membership only; it does not require allowlisted fields to be present.

`requireChild(node, key, context)` returns the readable child or `FormatRejected` when absent.
`requireScalar<T>(node, key, context)` composes required-child lookup with strict scalar conversion.

`appendChild(node, key)` creates a child and copies the key into the owning tree arena.
`writeScalar()` writes strings, booleans, and arithmetic values.
String values, including C++ string literals, are copied into the arena and emitted double-quoted. For example, writing the C++ literal `"true"` emits YAML `"true"`, while writing the `bool` `true` emits YAML `true` without quotes. Overwriting a quoted value with a number or Boolean does not retain its quotes. Character arrays use their extent, excluding a final terminator; raw pointers require an explicit string view. Integral formatting uses RapidYAML/c4.
Finite floating values use the shortest locale-independent `std::format` representation, copied into the arena without marking the value as a string.
Finite `float` and `double` values round-trip through their corresponding scalar readers without losing precision, including the sign of zero; emission must not inherit the platform-dependent precision of RapidYAML/c4's default floating formatter.
Nonfinite values retain RapidYAML's `.inf`, `-.inf`, and `.nan` spellings, which the strict scalar reader rejects with `FormatRejected`; finite precision handling does not change that existing rejection boundary.

`MapWriter(node)` establishes `node` as a mapping.
`scalar(key, value)` appends one arena-owned scalar field; `value()`, `sequence()`, and `scalarSequence()` append an explicitly named nested value through the caller-selected writer.
The map writer retains the first nested-writer failure, skips later fields, and returns that result from `finish()`.
The writer does not enumerate members, infer field names, or decide whether a field should be omitted.

`MapReader(node, allowedKeys, context, policy)` validates the mapping and key policy at construction.
`requiredScalar()`, `requiredValue()`, `requiredSequence()`, and `requiredScalarSequence()` require and assign explicitly named fields.
The corresponding optional operations assign only a present valid value and otherwise preserve the supplied destination.
The reader retains the first failure and skips later assignments.
`finish(value)` returns that failure or the supplied complete value, while `result()` lets a schema validate or deserialize nested children before completing its candidate.

`writeSequence(node, values, elementWriter)` establishes a sequence and invokes the caller's writer once per element in order, stopping on the first returned error.
`readSequence<T>(node, context, elementReader)` first requires a sequence, reserves its result, and invokes the reader with `context.<index>` for each child in order.
`writeScalarSequence()` and `readScalarSequence<T>()` are the corresponding strict-scalar specializations.

`writeStringMap()` and `readStringMap<Map>()` traverse an explicitly selected string-keyed mapping through a caller-supplied value writer or reader.
They reject empty keys, copy emitted keys into the tree arena, and apply duplicate-key validation on deserialize; they do not infer a map field or payload schema.
An empty key supplied by the serialize range is invalid live state and returns `InvalidState`; an empty key in deserialized YAML is malformed persisted input and returns `FormatRejected`.

`boundedErrorContext()` truncates arbitrary context to `kMaximumErrorContextBytes`, currently 160 bytes.
`fieldContext()` appends a dot-separated field and applies the same bound.

### Scalar conversion

`tryParseScalar(text, value)` has these current modes:

- signed integral destinations parse through `std::int64_t`, require complete consumption, and check destination minimum and maximum;
- unsigned integral destinations parse through `std::uint64_t`, reject negative and other invalid text through `from_chars`, require complete consumption, and check the destination maximum;
- floating-point destinations parse directly into the destination type and require complete consumption;
- boolean destinations accept only exact `true` or `false` text.

Empty input is rejected for arithmetic destinations.
The parsed temporary is assigned to the caller only after all checks succeed.

`tryReadScalar(node, value)` first requires a scalar value and then applies the corresponding strict conversion.
The string-view overload borrows the node's storage; the string overload copies it.
Both string overloads reject YAML null rather than converting it to empty text.

`scalarAs<T>(node, context)` returns the converted scalar or `FormatRejected` with caller-supplied context.
`uuidScalar()` requires a non-null scalar in hyphenated UUID form and returns the parsed bytes or `FormatRejected`.

`readBoolOr(node, defaultValue)` and `asInt<T>(node, defaultValue)` are lenient accessors.
They return the supplied default for absence or malformed scalar text and provide no diagnostic that fallback occurred.
Boolean reads check the scalar's text, not its YAML quoting style: both `true` and `"true"` supply the text `true`. `readBoolOr` uses its default for numbers and other text rather than applying truthiness coercion.
The model or payload owner decides where such fallback is permitted.

## Failure and cancellation

The low-level channel depends on the operation:

| Operation family                                                       | Failure channel                                                                                        |
| ---------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------ |
| RapidYAML parse or resolve diagnostic, or alias copy budget exceeded   | `Result<>` with `FormatRejected`.                                                                      |
| RapidYAML callback outside those operations                            | AO fatal invariant.                                                                                    |
| Complete-file read                                                     | `Result` with `IoError`, or `ValueTooLarge` for a configured/representational size violation.          |
| Strict `tryParseScalar` or `tryReadScalar`                             | `false`, with destination retained.                                                                    |
| Node-kind, key, child, `MapReader`, sequence, or `scalarAs` validation | `Result` with `FormatRejected` and bounded caller context.                                             |
| Caller-supplied sequence or string-map writer or reader                | The first returned error, without adapter-side logging or translation.                                 |
| Empty string-map key                                                   | `InvalidState` while serialization live state; `FormatRejected` while deserialization persisted input. |
| Lenient `readBoolOr` or `asInt`                                        | Caller-supplied default.                                                                               |

A public configuration, interchange, layout, or component-state boundary preserves the parse result or adds owner context while retaining `FormatRejected`.
Wrong node kinds, unsupported schema versions, and semantic rejection are not parser errors at this layer.

All operations are synchronous and expose no cooperative cancellation point.
The adapter does not log, notify, retry, or retain a failed document.

## Persistence and versioning

This mechanism has no serialized schema, format version, compatibility window, migration, canonical field order, or document ownership.
RapidYAML syntax acceptance is not an Aobus payload compatibility promise.

The [grouped configuration store specification](config-store.md) owns explicit owner-schema invocation through this mechanism.
The [application managed-state surface](../../reference/persistence/application-config.md) owns managed group and version registration.
The [library YAML format](../../reference/library/format/yaml.md) owns library interchange shape.

## Frontend observations

The adapter publishes no state, event, activity, progress, or notification.
A frontend file adapter may log or fall back only according to the specification that owns that document and workflow.

## Implementation map

- [`RymlAdapter.h`](../../../include/ao/yaml/RymlAdapter.h) declares callback state, parsing, file reading, arena and borrowed-view helpers, strict scalar reads, and lenient accessors; type-dependent scalar conversions remain templates there.
- [`RymlAdapter.cpp`](../../../lib/utility/RymlAdapter.cpp) defines the concrete low-level operations in `ao_utility` and calls `resolve_with_budget()` for bounded resolution. The [RapidYAML patch](../../../config/vcpkg/ports/ryml/limit-alias-expansion.patch) enforces the budget inside the resolver.
- [`Serialization.h`](../../../include/ao/yaml/Serialization.h) declares concrete serialization helpers and provides the type-dependent map and sequence templates.
- [`Serialization.cpp`](../../../lib/utility/Serialization.cpp) defines concrete node and key validation, bounded field context, required-field lookup, and arena-owning scalar writes once in `ao_utility`.
- [`lib/utility/BUILD.bazel`](../../../lib/utility/BUILD.bazel) exposes the Core include path and RapidYAML dependency through `ao_utility`.
- [`ConfigStore.cpp`](../../../app/runtime/ConfigStore.cpp), [`LibraryYamlImporter.cpp`](../../../app/runtime/library/LibraryYamlImporter.cpp), [`ShellLayoutComponentStateStore.cpp`](../../../app/linux-gtk/app/ShellLayoutComponentStateStore.cpp), and [`LayoutPresets.cpp`](../../../app/linux-gtk/layout/document/LayoutPresets.cpp) are representative parsing boundaries.
- Owner-local runtime, UIModel, and frontend schemas reuse these primitives; [`Reflect.h`](../../../include/ao/yaml/Reflect.h) remains a separate one-way output helper.

## Test map

- [`RymlAdapterTest.cpp`](../../../test/utility/RymlAdapterTest.cpp) protects complete scalar consumption, numeric range, unsigned-negative rejection, canonical booleans, null-string rejection, bounded context, file-byte ceiling boundaries, missing-file `IoError`, directory rejection, empty-file reading, arena source lifetime, and callback filename ownership.
  It checks exact and one-short node and byte budgets for scalar, key, and collection aliases and merges, including merges that copy nothing at zero budget.
  It checks the source name in diagnostics, with YAML coordinates for a parse error and without coordinates for budget rejection.
- [`YamlSerializationTest.cpp`](../../../test/utility/YamlSerializationTest.cpp) protects owned and quoted text (including string literals), UUID scalar parsing, exact finite float/double round trips at adjacent and representational boundaries, signed zero, unchanged nonfinite spelling and rejection, node kinds, required children, duplicate and unknown keys, map-reader assignment, explicit-null rejection, failure order, map-writer failure order and arena ownership, sequence index context, bounded field context, and dynamic string-map boundary classification.
- [`ConfigStoreTest.cpp`](../../../test/runtime/ConfigStoreTest.cpp) protects translation of malformed YAML through a containing store and retry after initialization failure.
- Library transfer, layout model, and component-state tests protect their domain-specific use of the adapter without making those schemas part of this contract.

Current focused tests do not directly protect the in-place buffer lifetime, callback restoration on every exit, or each individual file-read failure stage.

## Related documents

- [Persistence and managed-state architecture](README.md)
- [System architecture](../overview.md)
- [Grouped configuration store specification](config-store.md)
- [Atomic file replacement specification](atomic-replacement.md)
- [Outcome channel specification](../failure/outcome-channel.md)
- [Application managed-state surface](../../reference/persistence/application-config.md)
- [Managed-state schema development guide](../../development/managed-state-schemas.md)
- [Library YAML format](../../reference/library/format/yaml.md)
- [Library YAML transfer specification](../library/yaml-transfer.md)
