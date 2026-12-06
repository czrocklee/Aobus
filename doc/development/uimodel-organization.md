# UIModel organization

This guide governs folder layout, namespace scoping, frontend neutrality, and authored-copy classification for `app/include/ao/uimodel/`, `app/uimodel/`, and `test/uimodel/`.
Behavioral contracts live in [presentation](../system/presentation/README.md), [shell](../system/shell.md), and [text catalog](../system/presentation/text-catalog.md); general naming rules live in [naming conventions](naming-convention.md).

## Namespace and capsule mirror

Public UIModel declarations use the flat `ao::uimodel` namespace; folder paths never add public namespace segments.
The only permitted nested namespaces are `ao::uimodel::detail` in headers/sources and `ao::uimodel::test` in tests.
Because folders add no namespace prefix, public identifiers must carry unambiguous domain prefixes (`TrackColumnState`, `ActivityCompactState`, `ComponentSchema` rather than `ColumnState`, `State`, or `Schema`).

Feature capsules mirror top-level ownership across all three roots:

```text
app/include/ao/uimodel/<feature>/
app/uimodel/<feature>/
test/uimodel/<feature>/
```

`script/ao/portal/guardrails.py` (`uimodel-organization`) enforces the closed layout: root `FrameClock.h`, `field/`, `input/`, `layout/`, `library/`, `playback/`, `preference/`, `presentation/`, and `status/` (with singular nested subpaths such as `library/presentation`, `playback/now-playing`, and `status/activity`).
Update `UIMODEL_LAYOUT` in `guardrails.py` only when adding a justified capsule.
Mirroring applies to feature directories, not 1:1 files: group public headers as cohesive capsules, partition `.cpp` files as needed, and organize `*Test.cpp` files by behavior.

Follow the [role decision tree](naming-convention.md#choosing-a-role): `ViewModel` owns UI-facing state plus actions, `InteractionModel` owns transient input gestures, and `EditorModel` or `FormModel` owns stateful drafts and validation. Pure mappings stay free functions rather than static-only classes.

## Dependency boundary and frontend neutrality

UIModel may own view projections, UI-local state machines and stores, editor codecs and patches, neutral action state, picker/menu/detail models, and Runtime subscriptions held by view models.
It must never depend on GTK/GDK/Glibmm/Gio, FTXUI, WinRT/XAML, or AppKit/Cocoa/CoreGraphics types, CSS, platform event loops, LMDB transactions or store views, or audio player/engine/backend headers (apart from the value headers `RecordingDate.h` and `Credits.h`; see [design review](design-review.md)).

Compiling as portable C++ does not make one frontend's vocabulary shared:

- Code that names or serves one frontend (`app/windows-winui/include/ao/winui/layout/LayoutSchema.h`, GTK theme surfaces, or TUI frame policies) belongs to that frontend's target and namespace (`ao::winui`, `ao::gtk`, `ao::tui`), never `ao::uimodel`.
- Target ownership is separate from host test gating: WinRT-free Windows policy in `app/windows-winui:model` stays Windows-owned while compiling into `//test:winui_test` on every host, reserving native Windows gating for true WinRT/XAML dependencies.
- When frontends extend a shared traversal, pass the frontend variation as data (such as `LayoutDialect`) rather than branching on frontend names.
- `guardrails.py` (`uimodel-neutrality`) rejects frontend-prefixed filenames (`Gtk*`, `WinUi*`, `Tui*`, `AppKit*`, etc.) and frontend toolkit symbols in UIModel code; comments explaining why a neutral field is optional for a given frontend remain valid.

## Feature capsules

| Capsule           | Responsibility                                                                                       |
| ----------------- | ---------------------------------------------------------------------------------------------------- |
| `field`           | Shared track-field display formatting.                                                               |
| `input`           | Toolkit-neutral key chords and keymap state.                                                         |
| `layout`          | Neutral layout `document`, `component`, and `shell` session state.                                   |
| `library`         | Shared `LibraryEditing` plus `list`, `presentation`, `track`, `detail`, `property`, and `task` UI.   |
| `playback`        | Published `command`, `now-playing`, `transport`, `seek`, `output`, `quality`, and `soul` UI models.  |
| `preference`      | User-preference deltas mapped onto platform-supplied appliers without owning config storage.         |
| `presentation`    | Cross-feature immutable authored-copy catalog (feature-specific projections stay in their capsules). |
| `status/activity` | Platform-neutral activity feed and compact/detail status projection.                                 |

## Authored-copy classification

Classify every user-visible string below a frontend before choosing its representation:

- **Shared Aobus copy:** labels, descriptions, placeholders, report templates, and pluralized summaries consumed by interactive frontends. Represent inputs semantically and resolve via `i18n::requiredText` / `i18n::requiredFormat` or a feature formatter over `MessageCatalog`.
- **User or external data:** track metadata, user list/preset names, file paths, and OS device names. Keep as raw UTF-8 data and escape only at the frontend rendering boundary.
- **Language or protocol text:** query grammar, stable IDs, persisted keys, and CLI machine output. Keep in the owning grammar/schema and never translate.
- **Diagnostic text:** error messages and logs owned by failure producers; UI control flow must never parse diagnostic strings.
- **Frontend-local copy:** copy specific to a single frontend stays in that frontend's namespace/consumer rather than inflating shared UIModel types.

Never store both a semantic input and its resolved English string in Runtime state, and never branch on localized output to pick recovery, severity, grouping, sorting, or persistence behavior. Keep shared icon kinds semantic, mapping GTK `-symbolic` names and TUI glyphs in frontend adapters. Closed enum mappings must be exhaustive; open extension IDs require explicit fallbacks.

## Adding UIModel behavior

1. Place declarations in the owning feature capsule under `ao::uimodel` and tests under `ao::uimodel::test` (carrying no Catch2 tag unless `[concurrency]` or `[.manual]` applies; see [testing](test.md)).
2. Keep toolkit types and single-frontend vocabulary in the frontend target, injecting narrow callbacks or data dialects where needed.
3. Cover shared semantic copy and open-ID fallbacks with focused `//test:uimodel_test` cases, and complete validation per [validation and review](test/validation-and-review.md).
