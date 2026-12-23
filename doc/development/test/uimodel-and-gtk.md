# UIModel and GTK testing

Test interactive presentation at the lowest layer that expresses the contract: put deterministic
UI policy in `//app/uimodel:uimodel_test` and keep `//frontend/linux-gtk:gtk_test` focused on widget binding,
event/input routing, lifecycle teardown ([GTK lifetime](../gtk-lifetime.md)), and targeted layout
invariants.

| Layer / surface         | What belongs here                                                                                                  |
| ----------------------- | ------------------------------------------------------------------------------------------------------------------ |
| `uimodel` (`RenderLog`) | Default/priority/fallback state, grouping, validation, transient vs persistent state, signal payloads, idempotence |
| GTK adapter             | Service/model binding into labels, sensitivity, CSS classes, list models, drafts, and user-action dispatch         |
| Interactive / dialog    | `show()` / `present()` + `drainGtkEvents()` only when realization, focus, or popup lifecycle is part of the test   |
| Full-window smoke       | At most one construct/bind/show/hide section under Xvfb; never chase branch coverage through `MainWindow`          |

## UIModel tests

When a view model or projection exists (`TransportViewModel`, `OutputDeviceViewModel`,
`AobusSoulViewModel`, `ActivityStatusFeedProjection`), prove all `input state -> view state`
transitions, signal payloads, and no-op non-emission in `app/uimodel/test/` with zero GTK includes:

```cpp
auto changedLists = std::vector<ListId>{};
auto sub = preferences.signalChanged().connect([&](ListId id) { changedLists.push_back(id); });

auto const albums = rt::TrackPresetId{rt::BuiltinPreset::Albums};
preferences.setPresentationIdForList(listId, albums);
preferences.setPresentationIdForList(listId, albums);

REQUIRE(changedLists.size() == 1);
CHECK(changedLists.front() == listId);
CHECK(preferences.presentationIdForList(listId) == albums);
```

## GTK adapter tests

Before writing a GTK assertion, ask three questions:

1. **Whose code does it test?** Delete gtkmm round-trips (`set_text`/`get_text`, `get_visible()`
   after `show()`, default allocation `> 0`, `&ref != nullptr`, or sections with zero assertions).
2. **Can a view model express it?** Move pure `input -> view state` rules to `uimodel` and leave
   the widget a thin binding test.
3. **Behavior or incidental shape?** Avoid pixel constants, theme colors, deep `dynamic_cast`
   walks, and controller-list inspection unless structure or geometry is the component's own
   contract (custom flow/grid layout, collapsible split panes, clamping, ellipsizing room, or
   declarative size-request rules — placed in an explicitly named geometry `SECTION`).

## Driving GTK behavior

Drive widgets through the highest-fidelity public entry point available, asserting final
observable state:

1. Real Runtime service or fake provider firing the production callback chain.
2. Public gtkmm signal or method (`signal_clicked()`, `signal_response()`).
3. `g_signal_emit_by_name(...)` reflection only as a last resort when no public hook exists.

Reuse the narrow support headers available through `//frontend/linux-gtk:gtk_test_support`.
Move helpers shared by two or more test files there and reuse audio fakes from
`core/audio/testing/BackendTestSupport.h`:

- `GtkApplicationTestSupport.h`: `ensureRegisteredGtkApplication()`, `drainGtkEvents()`, event
  pumping, and `GtkWindowFixture`.
- `GtkSessionBusTestSupport.h`: `requireOwnedGtkSessionBus()` checks ownership without GTK or
  D-Bus side effects. The separate `:gtk_session_bus_test_support` target lets the process probe
  use this check without linking the other test helpers.
- `GtkWidgetTestSupport.h`: widget lookup, CSS-class assertions, and signal helpers.
- `GtkLayoutTestSupport.h`: allocation hosts and explicit measurement helpers.
- `GtkRuntimeTestSupport.h`: `GtkRuntimeFixture`, track mutations, and Runtime settlement.
- `GtkNativeInputTestSupport.h`: X11/XTest/XInput physical pointer injection across public
  widget/surface coordinates when GDK gesture arbitration (such as `GtkRange` drag vs click
  cancellation or track-row tag cells) is the contract rather than direct `GestureClick`
  emission.

Prefer narrow semantic widget accessors (`CHECK(status.label().get_text() == ...)` and
`CHECK(status.dismissButton().get_visible())`) and follow
[testability seams](../test.md#testability-seams) over brittle widget-tree crawling.

### Process isolation and diagnostics

Both `./ao check` and `bazel test //frontend/linux-gtk:gtk_test` run under the `gtk` context wrapper
([direct Bazel](../bazel.md#direct-bazel-without-the-portal)), which provisions per-shard private
Xvfb displays (`AOBUS_OWNED_GTK_DISPLAY`), no-activation session buses (`AOBUS_OWNED_GTK_BUS`),
and private audio services:

- Native-input cases skip without `AOBUS_OWNED_GTK_DISPLAY`, and bus-using cases call
  `requireOwnedGtkSessionBus()` first without tearing down the shared process bus; never set
  ownership env vars against a personal desktop session or run the raw `gtk_test.native` binary
  expecting managed endpoints.
- `ao_gapplication_probe` borrows the owned session bus with per-invocation GUID application IDs
  and rejects unowned launches before making D-Bus calls.
- GLib warnings and criticals are fatal, including during post-Catch2 teardown.
  [`GtkTestMain.cpp`](../../../frontend/linux-gtk/test/GtkTestMain.cpp) permits one narrow upstream
  GTK 4.24.0 exception — the exact `Gdk` structured warning
  `"gdk_frame_timings_submitted() called on submitted frame."`
  ([GNOME/gtk!10035](https://gitlab.gnome.org/GNOME/gtk/-/merge_requests/10035)) under an owned
  X11/Cairo test session — printing an explicit notice while keeping every other warning,
  critical, error, and sanitizer finding fatal. Remove that exception and its probes once a
  future GTK pin passes `//frontend/linux-gtk:gtk_test` cleanly with and without ASan.

### Popover first layout

Discovering a popover in the widget tree proves attachment, not presentation (`Gtk::MenuButton`
retains closed popovers), and `drainGtkEvents()` does not await a frame.
To prove a popover survives initial sizing without auto-closing, trigger the real open path, pump
events with a deadline until the popover's own first native surface layout or `closed` signal
fires, `REQUIRE` that the same popover remains mapped/open afterward, and assert its rendered
contents or action.

## Testable GTK design

Keep GTK tests small by keeping decision logic in view models, splitting god-object windows into
narrow session/layout/dialog collaborators, keeping pure helpers free of GTK types, and injecting
callback structs or narrow interfaces per [testability seams](../test.md#testability-seams).
