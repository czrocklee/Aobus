---
name: manage-gtk-lifetimes
description: Review or change GTK widget lifetimes, signals, Gio actions, view rebuilds, replaceable dependencies, async callbacks, or popover first layout in frontend/linux-gtk/. Skip pure UIModel policy and static layout or styling.
---

# Manage GTK lifetimes

**What can still call, retain, or display the old object after replacement?**

Trace the C++ owner, GTK parent, emitter, and receiver through [teardown](../../../doc/development/gtk-lifetime.md#view-generations).
A raw `this` capture alone isn't a finding in a synchronous or owner-bounded
callback. For a retained callback, identify [what prevents it](../../../doc/development/gtk-lifetime.md#signal-connections)
from reaching the receiver during or after teardown. Review without editing
unless fixes are requested.

## Replace a live object

A scoped connection stops late emissions but doesn't [follow a replacement](../../../doc/development/gtk-lifetime.md#replaceable-dependencies).
Show that emissions from the old source no longer affect the view and that
rebinding reflects the new state without waiting for another signal. Check
[what crosses generations](../../../doc/development/gtk-lifetime.md#cross-lifetime-data)
when a view rebuilds.

For [Gio actions](../../../doc/development/gtk-lifetime.md#action-maps-and-attached-groups),
disconnect handlers before removing names. A retained old action must be inert
and a same-name replacement must survive. Borrow the activation context, window,
and anchor only during the call.

## Retire during dispatch or suspension

If a callback would destroy its own widget, gesture, action registration, or
view generation, defer retirement on the GTK main context until dispatch
unwinds. The owner must be able to cancel that callback.

In an [owner-member coroutine](../../../doc/development/gtk-lifetime.md#signal-connections),
capture stable inputs and build one `MainContextCallbackScope`-guarded
presentation closure before awaiting a Runtime task. After `co_await`, call
only that closure, without reading the owner or scheduling a second hop.
[Closing a dialog](../../../doc/system/frontend/gtk.md#dialog-failure-and-cancellation)
can invalidate presentation without undoing a committed write.

## Prove the first open works

Populate size-determining content before presenting a [popover](../../../doc/development/gtk-lifetime.md#transient-attachments);
`show` or `map` can be too late. Refresh on reopen and while open, and make
detachment idempotent. Verify the same popover stays open through
[its own first native layout](../../../doc/development/test/uimodel-and-gtk.md#popover-first-layout);
draining events cannot prove that. Other [lifecycle tests](../../../doc/development/gtk-lifetime.md#validation)
should exercise replacement or retirement, not just construction.
