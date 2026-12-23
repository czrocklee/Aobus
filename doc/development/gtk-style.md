# GTK style

This guide governs GTK CSS, theme tokens, and Classic/Modern visual adaptation under `frontend/linux-gtk/`.
Semantic UI state belongs to [presentation](../system/presentation/README.md), declarative layout and adaptation belong to [shell](../system/shell.md), and window/dialog lifecycles belong to [GTK frontend](../system/frontend/gtk.md) and [GTK lifetime](gtk-lifetime.md).

## Themes, tokens, and responsibilities

Classic is the default dense theme. Shared fallback tokens live in `css/_variables.css`, theme-specific overrides apply under the `ao-theme-classic` and `ao-theme-modern` root classes, and shared structural selectors in `css/_common.css` consume semantic tokens rather than hardcoding per-theme values. User CSS acts strictly as an override layer and never owns built-in product invariants.

Keep layout, C++, and CSS responsibilities distinct:

- **Layout documents** select widget structure, expansion, alignment, and semantic CSS classes.
- **C++ components** own intrinsic measurement, allocation policy, and theme-class application (for example, control-bar artwork uses the shell image component's square target and parent allocation so the transport row, not source image dimensions, sets bar height).
- **CSS** owns visual appearance (color, radius, spacing, shadow, opacity, typography, motion) and hit-target styling. Introduce a Classic/Modern structural variant class only when the GTK widget tree genuinely differs; otherwise add or reuse a semantic token.

## Authoring and performance rules

- Name transition targets explicitly (`transition: background-color 120ms ease;`); never add new `transition: all` rules (treat remaining legacy sites as cleanup debt, not precedent).
- Restrict alpha compositing and heavy box shadows to large surfaces (shells, bars, floating controls, dialogs), never every virtualized track row.
- Register every transient top-level window or dialog with `ThemeCoordinator` and hold the returned registration token until the surface closes.
- When CSS unexpectedly alters minimum widget size, move structural sizing back to layout documents or C++ allocation policy.

## Validation

Verify affected surfaces under both `ao-theme-classic` and `ao-theme-modern` across top-level windows and dialogs.
Assert class/token binding or runtime theme switching directly in focused `GtkStyleRuntime`, `ThemeCoordinator`, or component tests in `//frontend/linux-gtk:gtk_test` rather than relying on screenshots alone, then complete [validation and review](test/validation-and-review.md).
