# Decision 0004: adopt layout documents for WinUI shell composition

WinUI composes its Modern and Classic shells from the shared `LayoutDocument` language while retaining Windows-owned presets, XAML resources, native builders, and responsive state.

## Context

The native Windows frontend originally kept complete Modern and Classic shell subtrees alive simultaneously in static XAML and mirrored their named elements across controller branches.
GTK already built its shell from the version-1 `LayoutDocument` grammar, but its presets, CSS classes, widget factories, and authored responsive breakpoints were specific to GTK and mismatched WinUI `ResourceDictionary` styles, `DataTemplate` lookup, `ListView` recycling, and Windows desktop settings.

## Decision

WinUI adopts the shared `LayoutDocument` syntax, parser, template expansion, stable component IDs, and schema validation while owning its Modern and Classic presets, component catalog, native XAML construction (`ListView`, compiled `DataTemplate` resources, `styleKey`), responsive width policy, and generation lifecycle.
GTK retains its own presets, `cssClasses`, and widget runtime without a shared cross-platform build plan or responsive classifier.

Exactly one Windows shell generation is live at a time: switching presets builds and validates a complete candidate tree, reconciles long-lived session and semantic view state into it, publishes the new generation, and retires the previous native subtree, controllers, and view-scoped async work via generation tokens.
`winui::ShellState` and `winui::DesktopSettings` remain the sole authorities for Windows responsive modes and persisted pane geometry rather than routing pane state through the generic component state store.

## Alternatives considered

- **Keep two static XAML shell subtrees:** duplicates resident native controls and mirrors controller wiring for every structural shell change.
- **Port GTK's layout runtime and presets to Windows:** forces GTK CSS, widget placement, and breakpoint rules onto incompatible WinUI controls and XAML styling.
- **Share a frontend-neutral build plan and responsive classifier:** either leaks native control placement into the neutral layer or erases genuine differences between Windows width policy and GTK preset axes.
- **Persist Windows pane state in the generic component state store:** splits atomic `DesktopSettings` snapshots across competing persistence owners.
- **Replace compiled XAML templates and `ListView` with runtime XAML or `ItemsRepeater`:** bundles an unrelated virtualization, keyboard, and selection migration into shell composition.

## Consequences

- Modern and Classic shells vary structurally without maintaining two simultaneous XAML trees or mirrored named-element controllers.
- Sharing the document grammar does not imply identical presets, component schemas, or responsive breakpoints across GTK and WinUI.
- Preset switches reconstruct the native control tree atomically: failed candidates leave the active generation untouched, while successful switches may reset transient focus, hover, and scroll state.
- Built-in Windows layout presets become shipped contracts requiring parse, expansion, and schema validation tests.

## Related documents

- [Shell](../system/shell.md)
- [Windows frontend](../system/frontend/windows.md)
- [Layout document](../reference/shell/layout-document.md)
- [Layout schema](../reference/shell/layout-schema.md)
- [Windows desktop state](../reference/windows/desktop-state.md)
