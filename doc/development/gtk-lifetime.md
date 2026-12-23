# GTK lifetime and wiring

This guide governs GTK object ownership, signal connections, Gio action export, replaceable dependencies, rebuildable widget generations, transient attachments, and async callbacks under `frontend/linux-gtk/src/` and `frontend/linux-gtk/test/`.
Cross-layer boundaries live in [presentation](../system/presentation/README.md), [shell](../system/shell.md), and [GTK frontend](../system/frontend/gtk.md).

GTK wiring aligns every connection and parent attachment with the shortest lifetime on which it depends:

```text
stable host or service
  -> disposable view generation
       -> transient attachment session
```

An inner scope must never outlive the outer scope supplying its emitter, receiver, parent, model, adjustment, controller, or anchor.

## Signal connections

Store member-level GTK and `sigc++` subscriptions in `sigc::scoped_connection` or another owner-bounded handle; never rely on member destruction order or assume the GLib main context stays idle between teardown steps:

- Connection lifetime must not exceed either endpoint. Unstored connections and raw `this` captures are valid only when `sigc::trackable` covers the receiver or ownership guarantees the emitter is disconnected or destroyed before the receiver and cannot emit during teardown (document non-obvious ordering beside the connection).
- Guard void callbacks retained outside a GTK-main-context owner with `MainContextCallbackScope`, and tie one-shot idle callbacks on `Glib::ObjectBase` receivers with `sigc::track_object` (neither replaces cross-thread synchronization).
- In an owner-member coroutine awaiting a Runtime task, capture stable service inputs and build one `MainContextCallbackScope`-guarded presentation closure before suspension. After `co_await`, invoke only that closure without dereferencing `this`, reading other owner members, or adding another main-context hop; closing the scope must make the closure a no-op, while committed library data continues arriving via `LibraryChanges`.

## Action maps and attached groups

Give every action installed into a longer-lived `Gio::ActionMap` or attached action group a scoped registration owner shorter than both the map/group and all captured handler targets:

- Construct the registration or rollback guard before the first `add_action()` so partial setup failures clean up exported actions.
- Retire by disconnecting activation handlers first, then removing an action name only if the map still holds the exact `Gio::Action` instance installed by that registration (making externally retained handles inert while preserving newer same-name replacements).
- Derived widgets that attach an action group must disconnect handlers, remove actions, and detach the group in their derived destructor before member or GTK base teardown.
- Never destroy an action registration synchronously inside its own activation handler; defer retirement until the GTK dispatch stack unwinds.
- Treat `ActionActivationContext` (including parent window, anchor widget, and component borrows) as valid only for the synchronous call.

## Replaceable dependencies

When a GTK property or host slot can replace an observed object (adjustments, models, selection models, active controllers, visible children, roots, or frame clocks), pair an outer slot watcher with an inner connection scope:

1. Observe the property or slot naming the active object.
2. Disconnect all signals from the previous instance.
3. Read and connect to the replacement instance.
4. Reconcile derived state immediately after rebinding.

## View generations

Treat each rebuildable GTK widget subtree as one disposable generation owning its widgets, controllers, factories, generation-local models, CSS providers, signal forwarders, and transient attachments. Retire a generation in strict order:

1. Stop model or event delivery into the retiring subtree.
2. Close and unparent transient children anchored inside the subtree.
3. Detach the generation root widget from its live parent.
4. Destroy the generation and its scoped connections as one unit.
5. Configure and attach the replacement generation.

Long-lived hosts must communicate across generations via stable IDs, values, commands, or host-level signals — never by retaining generation-local row/cell widgets, adjustments, controllers, or factories.

## Transient attachments

Pair every dynamic `set_parent()` with an explicit, idempotent `unparent()` path on which close, replace, cancel, and teardown all converge:

- Prefer short-lived attachment sessions over retaining parented widgets on long-lived controllers. Use `PopoverAttachment` for one-shot controller popovers (unparenting on either `closed` or anchor unmap and deferring destruction past the active GTK dispatch frame); keep persistent member popovers and multi-stage popovers on their owning controller.
- Populate size-determining popover contents from the current state before first presentation, ensure they are current on every reopen, and follow live model updates while open; a `show` or `map` handler can run after GTK sizes and auto-closes an undersized popup (see [popover first layout](test/uimodel-and-gtk.md#popover-first-layout)).
- Pop down and unparent an existing popover or menu before replacing it, never retain raw anchor pointers across generation rebuilds, and never destroy the dispatching widget, gesture, action, or generation synchronously inside its own callback (schedule an owner-cancellable main-context callback instead).

## Cross-lifetime data

Pass stable IDs, immutable values, or narrow commands across lifetime boundaries.
Use raw widget pointers synchronously to present transients without storing them afterward unless an attachment session enforces anchor lifetime.
Match the mechanism to the invariant: `weak_ptr` guards C++ owner memory (not GTK parent links), `sigc::scoped_connection` stops late emissions (not source replacement), and outer-watcher rebinding tracks replaceable sources.

When wiring or diagnosing GTK lifetimes, classify each participant (host, generation, transient), verify symmetric attach/detach and same-name action revocation, and compare initial construction with replacement/reopen paths when a bug disappears on resize or view switch.

## Validation

Cover GTK lifecycle changes at the lowest surface in `//frontend/linux-gtk:gtk_test` ([UIModel and GTK testing](test/uimodel-and-gtk.md)):

- **Replaceable sources:** verify the new instance drives updates and the retired instance no longer does.
- **Transient attachments:** open/close the transient, retire its anchor or generation, and verify zero GTK finalization warnings (`still has children`) or sanitizer faults.
- **Async workflows:** destroy the owner while suspended and verify the guarded presentation closure becomes a harmless no-op while Runtime cleanup finishes ([testing](test.md)).

Follow [validation and review](test/validation-and-review.md) and [concurrency and sanitizer validation](test/concurrency-and-sanitizer.md) (plus [GTK style](gtk-style.md) when theme registration is involved) before sign-off.
