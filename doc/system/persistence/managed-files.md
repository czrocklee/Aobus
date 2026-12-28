# Managed files, YAML, and atomic replacement

Managed application files combine three layers: `ao::rt::ConfigStore` caches and updates grouped YAML documents through explicit schemas, Core `ao::yaml` provides strict RapidYAML parsing and serialization primitives, and Core `ao::utility::AtomicFile` replaces target files atomically on POSIX and Windows.

## Grouped configuration store (`ao::rt::ConfigStore`)

`ConfigStore` (`app/runtime/include/ao/rt/ConfigStore.h`, `app/runtime/src/ConfigStore.cpp`) owns one lazily loaded top-level YAML mapping and is non-copyable, non-movable, synchronous, and unsynchronized (callers confine an instance to one executor or external lock). Two instances targeting the same path do not coordinate and will overwrite each other from cached whole-file snapshots.

### Open modes and lazy initialization

| Mode / constructor              | Missing file on first operation                                    | Mutations (`save`, `saveTogether`, `removeGroup`)                                                                        |
| ------------------------------- | ------------------------------------------------------------------ | ------------------------------------------------------------------------------------------------------------------------ |
| `OpenMode::ReadWrite` (default) | Initializes an empty mapping in memory without touching disk.      | Clones full tree, serializes target groups, replaces complete file via `writeAtomically()`, then updates cached `_root`. |
| `OpenMode::ReadOnly`            | Returns `NotFound` and remains unloaded.                           | Violates `AO_EXPECTS`.                                                                                                   |
| `ConfigStore::NoLocation`       | Initializes an empty mapping in memory (`hasLocation() == false`). | Updates cached `_root` in memory and returns success without resolving CWD or touching disk.                             |

When a backing file exists, the first operation checks any configured `optMaxFileBytes` ceiling before buffer allocation (`ValueTooLarge`), reads all bytes, parses in place, requires a top-level mapping (rejecting 0-byte files), and rejects keyless or duplicate top-level group names while retaining unknown sibling groups (`FormatRejected`). Failed initialization installs nothing and remains retryable; successful initialization caches `_inputBuffer` and `_root` for the store's lifetime without reloading external edits or auto-saving on destruction.

### Schema loading, batch saves, and limits

`ConfigSchema<Schema, T>` requires `serialize(ryml::NodeRef, T const&) -> Result<>` and `deserialize(ryml::ConstNodeRef, T const& seed) -> Result<T>`.

- **`contains(group)` / `load(group, value, schema)`:** `load()` returns `Result<bool>`: `false` when the group is absent (leaving `value` untouched without calling the schema), `true` after move-assigning the schema's isolated candidate into `value`, or the contextualized `Error` on initialization/schema failure.
- **`save()` / `saveTogether(configWrite(...), ...)`:** Clones `_root` into a private candidate, replaces each named group in call order (last descriptor wins on duplicate group names) while preserving untouched siblings, checks that container nesting below the root does not exceed `132` levels (`ValueTooLarge`), emits YAML, enforces `optMaxFileBytes` (`ValueTooLarge`), runs `writeAtomically()`, and moves the candidate into `_root` only after replacement succeeds. Any schema error, emission limit failure, `IoError`, or escaping exception leaves `_root` and the backing file unchanged (exceptions propagate untranslated).
- **`serializeUpdate(group, value, schema)`:** Returns the complete replacement bytes with the same schema, version and emission checks as a file save, without publishing the candidate to disk or the cache. The [GTK layout store](../shell.md#component-state-bindings-reset-promotion-and-layout-editor) uses a separate short-lived store per override and discards it before publishing those bytes. Never replace a file behind a shared store's cache.
- **`removeGroup(group)`:** Idempotent; succeeds without disk I/O if the group is already absent, and otherwise commits a whole-document candidate with the group removed.

<a id="protected-groups"></a>

### Protected and retained groups

- **Protected groups (`ProtectedConfigSchema`):** Schemas declaring `static constexpr std::uint32_t kVersion` guard [protected configuration](README.md#protected-configuration). Before invoking the schema on `load()` or `save()`, `ConfigStore` inspects `version` when the stored group is a mapping with a `uint32` `version` scalar. If `storedVersion > Schema::kVersion`, the store records the group (`hasNewerGroup(group) == true`), refuses `load()`, `save()`, `saveTogether()`, and subsequent `removeGroup()` calls with `NotSupported`, and carries the untouched newer group across sibling saves. On `save()`, failing to write `version == Schema::kVersion` aborts via `AO_INVARIANT`.
- **Retained unrestorable groups (`preserveGroup`):** Calling `preserveGroup(group)` (used by workspace restore when decoding fails for a reason other than absence) blocks `save()` and `saveTogether()` on that group with `InvalidState` while leaving sibling groups writable. Unlike `hasNewerGroup()`, `preserveGroup()` does not set `hasNewerGroup()` and is cleared by an explicit `removeGroup(group)`.

## Reusable YAML adapter (`ao::yaml`)

`RymlAdapter.h` and `Serialization.h` (`core/utility/include/ao/yaml/`, `core/utility/src/`) wrap RapidYAML without global state, reflection-based readers, or payload policy.

- **Parsing, callbacks, and file reads:** `parseInPlace(tree, buffer, state)` mutates and borrows `buffer` (which must outlive reads of source-backed nodes); `parseInArena(tree, source, state)` copies `source` into the tree arena. Both operations and `resolve()` borrow `ErrorCallbackState` only during the call, convert RapidYAML parse/resolve failures into `FormatRejected` (with line/column on syntax errors), and restore fail-fast `callbacks()` on every exit (RapidYAML callbacks outside those boundaries abort via AO fatal). `readFileResult(path, optMaxBytes)` reads regular files completely (`ValueTooLarge` before allocation when exceeding `optMaxBytes`; `IoError` on non-regular files or open/seek/read failures).

### Alias resolution

`resolve(tree, state, AliasExpansionBudget{nodes, scalarBytes})` enforces cumulative per-call alias copy ceilings inside the patched RapidYAML resolver before each copy, returning `FormatRejected` when exceeded (discard the tree on failure):

- Every alias-copied node counts (including scalar alias assignments and `1 + descendants` for collection aliases), along with logical copied key/value bytes.
- Literal non-alias data, uncopied `<<` merge entries, and quoted `"<<"` keys do not count; anchor lookups, CPU time, and nesting depth are not metered by this budget. Unbudgeted `resolve(tree, state)` imposes no copy cap; callers such as [library YAML transfer](../library/yaml-transfer.md) pass explicit budgets.

### Tree emission

Callers emit trees through RapidYAML's emitters over Aobus's patched RapidYAML build:

- Scalar keys and values escape `U+0000`–`U+001F` in both formats. YAML also escapes `U+007F`–`U+009F`, `U+2028`, `U+2029`, `U+FFFE` and `U+FFFF` in double quotes. This keeps readers that treat Unicode separators as line breaks from folding adjacent spaces. An embedded NUL emits as `\0` in YAML or `\u0000` in JSON, distinct from literal `"\\0"`.
- JSON object names retain their exact spelling, even for `nan` and `.nan`. Reflected string maps and library custom metadata use `setQuotedKey()` so YAML readers do not infer key types.
- `setKey()`, `setValue()`, `appendChild()`, and `writeScalar()` copy dynamic strings into the tree arena. String values (including string literals; raw pointer overloads are deleted) always emit double-quoted so `"true"` never collides with boolean `true`, and overwriting a node with an arithmetic or boolean scalar clears prior quote styles.
- Finite `float` and `double` scalars format via locale-independent `std::format` to preserve exact round-trip precision and signed zero without string quotes; nonfinite `.inf`, `-.inf`, and `.nan` retain RapidYAML spellings and are rejected by strict readers (`FormatRejected`).

### Strict scalars and structural helpers

- **Strict vs lenient scalars:** `tryParseScalar()` and `tryReadScalar()` require full string consumption, exact destination integer/float range, exact lowercase `true`/`false` for `bool`, and non-null scalars for `std::string`/`std::string_view` (explicit YAML null fails with `FormatRejected` rather than becoming `""` or a missing optional field), leaving the destination untouched on failure. `uuidScalar()` parses hyphenated UUIDs. `readBoolOr()` and `asInt()` silently return caller-supplied defaults only where a schema explicitly opts in.
- **Map, sequence, and context helpers:** `validateMapKeys()` requires a mapping and rejects keyless or duplicate entries under both `UnknownKeyPolicy::Reject` and `UnknownKeyPolicy::Allow`. `MapReader` and `MapWriter` record the first failure and skip remaining fields; optional `MapReader` methods leave destinations unchanged when the key is absent, and fail when present but malformed. `readSequence()` reports element errors at `context.<index>`. `writeStringMap()` and `readStringMap()` reject empty keys (`InvalidState` when serializing live state; `FormatRejected` when deserializing input). `boundedErrorContext()` and `fieldContext()` cap field paths at `160` bytes (`...` suffix).

## Atomic file replacement (`ao::utility::AtomicFile`)

`writeAtomically(targetPath, data)` and `publishAtomically(targetPath, data)` (`core/utility/include/ao/utility/AtomicFile.h`) write an opaque `std::string_view` (including empty or NUL-containing bytes) to a newly created owner-only temporary file in `targetPath`'s parent directory, close it, and replace `targetPath` in one OS call so readers observe either the previous target or the complete replacement.

| Step / property                    | `writeAtomically` (managed state & exports)                                                                                                                                                                                                         | `publishAtomically` (reproducible derived caches)                                                                  |
| ---------------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------ |
| Path & parent setup                | Rejects embedded NUL in `targetPath` (`IoError`); creates missing parent directories (retained if a later step fails). Relative POSIX paths require a stable process CWD throughout the call.                                                       | Same                                                                                                               |
| Private temp file creation         | POSIX: `mkstemp(".temp.XXXXXX")` + `fchmod(0600)` before writing. Windows: extended-length path + protected SDDL DACL (current token user + Local System only) + `CreateFileW(CREATE_NEW)` with up to 128 `.ao.tmp.<pid>.<tick>.<counter>` retries. | Same                                                                                                               |
| Pre-close data barrier             | Required (`fsync` on POSIX; `FlushFileBuffers` on Windows); failure aborts replacement and returns `IoError`.                                                                                                                                       | Skipped                                                                                                            |
| Target replacement                 | Handle closed before `rename` (POSIX) or `MoveFileExW(MOVEFILE_REPLACE_EXISTING \| MOVEFILE_WRITE_THROUGH)` (Windows).                                                                                                                              | Handle closed before `rename` (POSIX) or `MoveFileExW(MOVEFILE_REPLACE_EXISTING)` without write-through (Windows). |
| Post-replacement namespace barrier | POSIX attempts best-effort parent-directory `fsync` (errors ignored because replacement is already visible); Windows performs no separate directory flush.                                                                                          | Skipped                                                                                                            |

Boundaries and limits:

- Every returned `IoError` occurs before the replacement point, leaving any prior target untouched; uncommitted temporary files run best-effort RAII close and unlink without masking the primary `IoError` (a failed close, unlink failure, or crash can still leave temp artifacts; no sibling scavenging is performed).
- Replacement installs the new temporary file object and never preserves prior target permissions, ACLs, extended attributes, or alternate streams.
- Concurrent calls to the same target do not share temp files, lock, or detect lost updates; callers enforce single-writer ownership above `AtomicFile`, and neither function promises power-loss survival across every filesystem or mount configuration.

## Related documents

- [Persistence and versioning](README.md)
- [Application configuration](../../reference/persistence/application-config.md)
- [Managed file locations](../../reference/persistence/location.md)
- [Managed-state schemas](../../development/managed-state-schemas.md)
- [Library YAML transfer](../library/yaml-transfer.md)
