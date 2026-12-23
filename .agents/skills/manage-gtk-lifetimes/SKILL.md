---
name: manage-gtk-lifetimes
description: Diagnose, review or change GTK widget lifetimes, signals, Gio actions, view rebuilds, replaceable dependencies, async callbacks or popover layout and dismissal. Skip pure UIModel policy and static styling.
---

# What can still call, retain, or display the old object after replacement?

Trace the C++ owner, GTK parent, emitter, and receiver through [teardown](../../../doc/development/gtk-lifetime.md#view-generations).
A raw `this` capture alone isn't a finding in a synchronous or owner-bounded
callback. For a retained callback, identify [what prevents it](../../../doc/development/gtk-lifetime.md#signal-connections)
from reaching the receiver during or after teardown. Review without editing
unless fixes are requested.

## Replace a live object

A scoped connection doesn't [follow a replacement](../../../doc/development/gtk-lifetime.md#replaceable-dependencies).
[Verify](../../../doc/development/gtk-lifetime.md#validation) that the old source
can no longer change the view and that the new state appears even if the
replacement never emits a signal. Check [what crosses generations](../../../doc/development/gtk-lifetime.md#cross-lifetime-data)
when a view rebuilds.

For [Gio actions](../../../doc/development/gtk-lifetime.md#action-maps-and-attached-groups),
disconnect handlers before removing names. A retained old action must be inert
and a same-name replacement must survive. Borrow the activation context, window,
and anchor only during the call.

## Retire during dispatch or suspension

Disconnecting a handler doesn't unwind a call already in progress. If a callback
would destroy its own widget, gesture, action registration or view generation,
defer destruction until dispatch unwinds. The owner must be able to cancel
the deferred GTK main-context callback.

In an [owner-member coroutine](../../../doc/development/gtk-lifetime.md#signal-connections),
capture stable inputs and build one `MainContextCallbackScope`-guarded
presentation closure before awaiting a Runtime task. After `co_await`, call
only that closure, without reading the owner or scheduling a second hop.
[Closing a dialog](../../../doc/system/frontend/gtk.md#saved-list-dialog-assembly)
can invalidate presentation without undoing a committed write.

## Prove the first open works

Before presenting a [popover](../../../doc/development/gtk-lifetime.md#transient-attachments) for the first time,
populate its size-determining content from the current state. `show` or `map`
can be too late. Keep content current on reopen and while open.
Make detachment idempotent. Verify the same popover stays open through
[its own first native layout](../../../doc/development/test/uimodel-and-gtk.md#popover-first-layout).
Draining events doesn't prove that, and the first layout can't rule out a
failure during a later update.
