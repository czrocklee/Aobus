# Managed-state schemas

Use this workflow when adding or modifying an application-managed YAML state payload.
Persisted group inventories, field defaults, and restore behavior live in [application configuration](../reference/persistence/application-config.md), [persistence versioning](../system/persistence/README.md), and [managed files](../system/persistence/managed-files.md).

## Schema contract

Every managed-state payload uses an explicit schema colocated with its semantic or format owner — never Boost.PFR, unannotated member names or declaration order, enum ordinals, `raw()` conventions, `ao/yaml/Reflect.h` (one-way diagnostic formatting only), or the removed `ConfigTraits.h` surface.
The schema must make these choices explicit in C++ source:

- literal serialized keys, root/nested node kinds, and duplicate/unknown-key policy
- stable string or numeric encodings for IDs and closed enums
- required fields, owner-seeded optional defaults, and version dispatch before version-specific siblings
- structural and cross-field validation returning a complete candidate without mutating live caller state on failure

Core [`Serialization.h`](../../core/utility/include/ao/yaml/Serialization.h) and [`RymlAdapter.h`](../../core/utility/include/ao/yaml/RymlAdapter.h) stay domain-neutral (`guardrails.py` rejects `CoreIds.h`, `ao/rt/`, `ao/uimodel/`, and logging includes under `core/utility/include/ao/yaml/`, as well as `namespace ao::yaml` or `Reflect.h` in application roots).

## Authoring workflow

1. Identify the semantic owner, writer authority, backing file, literal group key, seeded defaults, and restore commit point, updating the owning `reference/` and `system/` pages alongside code.
2. Implement an owner-local struct satisfying `ao::rt::ConfigSchema<T>`:

   ```cpp
   Result<> serialize(ryml::NodeRef output, T const& value) const;
   Result<T> deserialize(ryml::ConstNodeRef input, T const& seed) const;
   ```

3. **Serialize:** write literal keys via `MapWriter` (`writeStringMap()` or node helpers for dynamic string maps) so the destination RapidYAML arena owns every copied dynamic key or string buffer.
4. **Deserialize:** read into local variables via `MapReader` (`readStringMap()` or structural helpers), dispatching `version` before version-specific fields (returning `NotSupported` on unknown future versions unless specified otherwise), then validate enums, IDs, ranges, and cross-field invariants before returning one complete `T` candidate.
5. **Protected configuration groups** (listed in [persistence versioning](../system/persistence/README.md)): satisfy `ao::rt::ProtectedConfigSchema<T>` by declaring `static constexpr std::uint32_t kVersion` and writing it as `version` (`ConfigStore` rejects newer groups before schema parsing and refuses single or batch saves that would overwrite them). Advance `kVersion` on any incompatible or additive change at most once per release, replacing the initial `kVersion == 1` compile-time assertion with a reader for every released version, and surface `hasNewerGroup` at startup via `uimodel::reportNewerConfig`.
6. Wire `ConfigStore::load()` (`Result<bool>`: `false` leaves seeded state untouched when absent; `true` installs the validated candidate) and `save()`, using `saveTogether(configWrite(...), configWrite(...))` when sibling groups share an atomic commit boundary.

## Required test evidence and validation

Prove schema contracts directly at the owner layer ([testing](test.md)) rather than relying solely on file round trips:

- canonical round trip, exact emitted keys, absent-group seeding, and missing/optional field handling
- wrong root/nested node kinds, duplicate/unknown keys, closed enum/ID/range rejection, and dynamic-string arena lifetime
- version dispatch, supported legacy versions, and protected-group refusal on newer versions (leaving the file byte-identical across `load`, `save`, and `saveTogether`)
- zero live-state mutation on `deserialize` failure, zero file/document mutation on returned or thrown `serialize` failure, and atomic `saveTogether` rollback

Run focused owner tests while iterating, then complete `./ao check --extend` (`ao.bat check --extend` on Windows) per [validation and review](test/validation-and-review.md) and [linting](linting.md).
