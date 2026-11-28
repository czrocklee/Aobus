---
id: linux-gtk.dialog-lifecycle
---

# GTK dialog-lifecycle specification

## Scope

This specification owns GTK window/dialog classification and the interaction lifetime of application-owned dialogs.
It defines the saved-List dialog composition boundary, the native Open Library chooser handoff, and layout-editor apply/save/cancel semantics.
The active-library switch and successor restart belong to the [GTK active-library lifecycle specification](active-library-lifecycle.md).

## Code boundary

`AppDialog` owns the shared custom-dialog header bar, content area, actions, response mapping, and transient message helper.
Application-owned `PreferencesWindow` is a non-modal top-level GTK window.
Object editors such as `SmartListDialog`, `TrackPropertiesDialog`, `TrackCustomViewDialog`, and `LayoutEditorDialog` retain modal commit/cancel semantics.
Native `Gtk::FileDialog`, `Gtk::AboutDialog`, and `Gtk::MessageDialog` remain desktop/GTK-owned.

No dialog directly replaces the runtime graph or mutates a shell layout store outside its owning workflow.

### Saved-List dialog assembly

`MainWindow` owns `ListNavigationController` for the lifetime of the window, not of a shell layout generation.
The controller is a bounded composition root for the List tree, its actions, and the create, edit, and delete dialogs.
It borrows the already-placed `AppRuntime` to keep this wiring together:

- It uses `rt::Library` to read the List tree and edit targets and follows selection through `rt::WorkspaceService` observations and `rt::ViewService` reads.
  It reports List selection and reads or saves per-List presentation preferences through `MainWindow` callbacks; it does not own workspace navigation or preference persistence.
- It constructs `SmartListDialog` with the library, views, `rt::TrackSourceCache`, `rt::CompletionService`, and workspace custom presets, plus the window-owned `TrackRowCache` for the preview.
  Neither the dialog nor the panel needs a write grant; the panel uses the library reader to build the tree.
- It uses `async::Runtime` and a controller-owned task scope for save and deletion workflows, passing its `LibraryEditing` borrow to UIModel List operations.
  It wires dialog responses and theme registration and configures the child dialogs as transient for and destroyed with the parent.

Destroying the dialog invalidates its guarded save-result presentation callback, but does not cancel the controller's save workflow.
The window revokes List action registrations before releasing the controller.
On destruction, the controller's task scope requests cancellation before the workspace subscription detaches; the runtime outlives the window.
If the controller is destroyed after the List write commits but before the save completion runs, the write remains committed.
In that case, cancellation skips the completion that would apply the submitted presentation preference and request selection of the saved List.

For this composition root, the `gtk-leaf` audit skips the exact paths `list/ListNavigationController.h` and `list/ListNavigationController.cpp` under `app/linux-gtk/`.
The exception does not extend to other files or checks, and does not authorize passing the runtime graph to leaves, taking direct storage or audio control, or adding unrelated runtime responsibilities to the controller.

## Terminology

- An **application window** is a reusable, non-modal application-owned top level.
- An **object editor** edits one draft and commits or cancels it as a unit.
- A **transient message** reports or confirms an operation without owning durable state.
- **Apply** previews a layout draft without making it the stored final document.

## Invariants

- Custom dialogs place visible cancel/close/apply/save actions in their `AppDialog` header bar and hide window-manager title buttons.
- Application-owned modal child dialogs are transient for and destroyed with their parent window.
- Preferences has one application-owned instance and is non-modal.
- The custom track-view editor stays modal without running a nested main loop. Application Quit needs no dialog response. The picker copies the label and presentation from the same live preset. Save queues one draft for the original active view; Cancel and native close can revoke it until the deferred commit. Hiding the picker within the same visible window preserves the editor and a queued Save. Removing the picker from that window, hiding the parent window, or retiring the binding discards the draft. Save also checks that the original view is still active at commit. After the preset is published, skipping selection does not remove it.
- Object editors do not commit a draft on cancel or ordinary close. Track Properties confirms before discarding a Credits draft; see [Properties composition](track-detail.md#properties-composition).
- Saved-List create/edit dialogs remain open with their draft intact when submission fails and close only after success or cancellation.
- Track Properties admits one asynchronous Save and freezes mutable fields and completion until settlement. Applied or NoOp keeps them frozen through close on the next GTK main-context turn. Busy reports that the write can be retried; failures and stale bindings also keep the draft open. A control is re-enabled only if its field permissions, staged clear, and current session allow it.
- Native chooser cancellation is a no-op.
- The export-mode response and native folder, open, and save completions can access `ImportExportCoordinator` only while its callback scope remains live.
- Open Library selecting the active normalized root reuses and presents the current window; selecting a different valid root requests a destructive successor-process restart.
- The Open Library dialog does not create an additional independent main-window/library pair.
- A new library root starts bootstrap scan after successful activation when the open policy requests it.
- Scan and import report progress through activity and notifications, not a modal dialog. The scan action is disabled from admission through settlement, including any bootstrap audio identity backfill. A second request neither starts nor queues another scan. Failure reports the error and releases the action for retry.
- A scan, backfill, import, export, or preview coroutine captures its stable task-service input and creates one `MainContextCallbackScope`-guarded presentation or confirmation closure before suspension.
- After awaiting the task, the coroutine invokes only that pre-created closure: it does not dereference the workflow owner, add another executor hop, or refresh committed data outside `LibraryChanges`.

## State model

Preferences retains current application preference models while visible and applies supported settings through their owners.
The Keyboard page additionally retains the last successfully applied keymap and any failed save candidate.
The layout editor retains a document draft, preview state, and the theme that was active when it opened.
The native folder chooser retains GTK async operation state until completion.
`ImportExportCoordinator` retains one callback scope for its export-mode response and native folder, open, and save completions, plus one cancellable shared by the native operations.

## Commands and transitions

Preferences opens from `app.preferences`, `Ctrl+,`, or the Edit menu.
Appearance changes apply immediately and persist through application preferences.
Keyboard changes persist the candidate before publishing live accelerators.
Output selection issues the playback command, then persists the exact requested route without requiring engine confirmation.
The output summary follows the live playback snapshot, not the settings file. While a route request is pending, it reports that state rather than presenting the last configured route as the active output.
Default layout-preset choice affects the next layout load; structural edits use the layout editor.
Ordinary close of Preferences with a failed shortcut candidate switches to the Keyboard page and prompts Retry, Discard, or keep editing.
Repeated close requests reuse the live prompt rather than stacking another one.
Closing the prompt itself answers it with keep editing, never with Discard.
Reopening Preferences while that candidate is pending keeps the existing Keyboard editor and postpones the new schema and keymap until Retry or Discard resolves it.
Every shortcut commit, including a Retry after reopening for another application window, uses the commit capability Preferences received at construction; the composition root resolves the active application window when that commit runs.
Hiding the target application window dismisses Preferences without that prompt and retires any live prompt, whose later response no longer steers the window.

Open Library launches a native folder chooser.
A successful folder selection is normalized and handed to the single active-library host.
Same-root selection may trigger a fast bootstrap scan and presents the existing window.
Different-root selection returns from the native completion, terminally retires the old playback session, fully releases the old pair and GTK composition, and then launches a strict explicit-root successor.
The successor activates with idle playback, records the new global path best effort, and optionally begins the carried bootstrap scan.

The layout editor uses:

- `Apply` to preview the current draft;
- `Save` to request persistence, close only after that workflow succeeds, and then restore the persisted application theme;
- `Cancel` to abandon the draft and restore the theme active when the editor opened.

Canvas position edits update the draft immediately, so Save need not wait for the preview. The editor coalesces position changes into one idle preview to let the reporting canvas finish dispatching before a rebuild.
Switching presets or publishing a newer preview supersedes the queued position preview. Property edits use a separate debounce timer; hiding the editor cancels both.

Its theme selector is preview-only; theme persistence belongs to Preferences.

## Failure and cancellation

Native file-dialog cancellation or dismissal is silent and creates no replacement.
Other native file-dialog failures are logged and presented in a parent-bound transient message at the initiating window.

The saved-List dialog shows a leading sample of the bound source and a separate total. Changes beyond the sample limit still update the total.
The error label keeps a failed write's diagnostic until a List field changes or the user tries again. Choosing a presentation preset does not clear the error: the preference is saved only after the List write succeeds. A background refresh, including a filter debounce scheduled before the failure, does not erase it. If the preview reports a different blocking diagnostic, the label shows it immediately on a separate line below the write error.
Create or Save clears the previous attempt's error, cancels any pending filter debounce, and refreshes the current draft's preview before admitting a write. Repeated responses while a write is pending do not start another write. A named draft with a blank local expression can still be submitted if its preview source is available, even if that source reports an inherited filter error. A Playlist draft also needs a membership tag.
A rejected local expression hides the preview and produces a filter diagnostic. For a valid non-empty expression over a broken saved-List parent chain, the filter diagnostic identifies the parent error. If the parent is missing or deleted, the preview diagnostic reports an unavailable source, not an invalid local expression. These preview failures disable Save and leave the draft open.
A rejected create or edit likewise retains the draft. A rejected deletion presents a parent-bound transient message without changing the tree or selection.

Deferred named-preset selection retains the target view identity; if focus changes before application or the runtime rejects the change, it leaves the current view unchanged and presents a parent-bound transient message. The picker records a per-List preference only after acceptance.
Active-pair terminal-retirement failure presents a parent-bound transient message and leaves the old pair visible.
After retirement, process-launch or successor-startup failure presents a standalone native diagnostic without reconstructing the old pair, as specified by the active-library lifecycle.
A Keyboard-page shortcut persistence failure retains the candidate, leaves live accelerators unchanged, and reports the error once on that page.
Layout-editor validation or persistence failure retains the draft and keeps the editor open.
A persistence failure presents a transient error message; partial multi-preset persistence and retry behavior belong to the [shell layout lifecycle](../../shell/layout-lifecycle.md).

Destroying a parent window also destroys its application-owned child dialogs and releases their signal connections; a native file dialog can retain its GTK-owned async state until the toolkit completion runs.
Object-editor cancellation is explicit draft abandonment, not runtime cancellation of an already committed command.
Destroying Track Properties retires result presentation but does not revoke a metadata write already admitted by the runtime; committed data still publishes through `LibraryChanges`.
Destroying `ImportExportCoordinator` first invalidates its callback scope and then requests cancellation through its shared `Gio::Cancellable`.
A custom export-mode response or native completion delivered after invalidation is a no-op and cannot launch, finish, or hand a selected path through the destroyed coordinator.
Cancellation is best-effort cleanup rather than the memory-safety proof.
Destroying `LibraryImportExportWorkflow` closes its presentation scope before cancelling spawned tasks.
An awaited task may still finish its runtime cleanup, but its guarded presentation closure becomes a no-op and cannot touch the destroyed workflow.
Optional progress, item-failure, and presentation callbacks contain and log their own exceptions without changing the task Result.

## Persistence and versioning

Preferences persists through application managed state.
Layout document, component state, shortcut, and active-library path formats belong to their focused references.
`AppDialog` itself owns no serialized state.

## Frontend observations

The Preferences surface contains General, Appearance, Playback/Output, Layout, and Keyboard pages.
Messages and confirmations may use `AppDialog::presentMessage` or a native GTK dialog according to whether application-owned actions are required.
The presentation picker keeps the original preset name after a [column-header sort](../../workspace/navigation.md#sort-a-view-by-column). The override is not a selectable preset; choosing that preset again clears it. Create Custom View copies the live table's group and within-group order into a definition with no header override, as [track-list presentation](../../presentation/track-presentation.md#grouping-and-sorting) specifies.

## Implementation map

- [`AppDialog.cpp`](../../../../app/linux-gtk/app/AppDialog.cpp) owns custom-dialog chrome, actions, and parent-bound destruction.
- [`PreferencesWindow.cpp`](../../../../app/linux-gtk/preference/PreferencesWindow.cpp) owns the non-modal preferences surface and pending-shortcut close confirmation.
- [`ImportExportCoordinator.cpp`](../../../../app/linux-gtk/portal/ImportExportCoordinator.cpp) owns native chooser handoff.
- [`LibraryImportExportWorkflow.cpp`](../../../../app/linux-gtk/portal/LibraryImportExportWorkflow.cpp) owns guarded post-await task presentation and delegates committed refresh to `LibraryChanges`.
- [`MainContextCallbackScope.h`](../../../../app/linux-gtk/common/MainContextCallbackScope.h) owns main-context callback-lifetime validation; `ImportExportCoordinator` supplies native cancellation as its close action.
- [`main.cpp`](../../../../app/linux-gtk/main.cpp) owns the active-library restart handoff.
- [`LayoutEditorDialog.cpp`](../../../../app/linux-gtk/layout/editor/LayoutEditorDialog.cpp) owns editor preview and commit interaction.
- [`TrackPropertiesDialog.cpp`](../../../../app/linux-gtk/tag/TrackPropertiesDialog.cpp) owns revision-bound metadata Save routing, outcome presentation, and deferred successful close.
- [`ListNavigationController.cpp`](../../../../app/linux-gtk/list/ListNavigationController.cpp) wires the List tree, its window actions, and saved-List dialogs to runtime and UIModel.
- [`SmartListDialog.cpp`](../../../../app/linux-gtk/list/SmartListDialog.cpp) owns the saved-List preview and submission admission.

## Test map

- [`PreferencesWindowTest.cpp`](../../../../test/linux-gtk/preference/PreferencesWindowTest.cpp) protects page construction, preference persistence, pending-candidate retention and postponed refresh on reopen, Retry through the currently resolved commit target or without one, the close prompt's Retry, Discard, Cancel, and close-request responses, single-prompt reuse and retirement on dismissal, and shortcut-candidate close versus target-hide dismissal.
- [`AppDialogTest.cpp`](../../../../test/linux-gtk/app/AppDialogTest.cpp) protects common window composition, parent-bound destruction configuration, and messages.
- [`MainContextCallbackScopeTest.cpp`](../../../../test/linux-gtk/common/MainContextCallbackScopeTest.cpp) protects callback invalidation before the configured close action.
- [`ImportExportCoordinatorTest.cpp`](../../../../test/linux-gtk/portal/ImportExportCoordinatorTest.cpp) protects chooser handoff, scan policy, and export-mode response invalidation.
- Layout-editor tests under [`test/linux-gtk/layout/editor/`](../../../../test/linux-gtk/layout/editor) protect draft, preview, and action behavior.
- [`TrackPropertiesDialogTest.cpp`](../../../../test/linux-gtk/tag/TrackPropertiesDialogTest.cpp) protects pending-draft freezing, repeated-Save rejection, managed-and-presented Save success, retained failure outcomes, unchanged-Credits close without a discard prompt, and post-publication owner teardown around admitted completion.
- [`ShellLayoutControllerTest.cpp`](../../../../test/linux-gtk/app/ShellLayoutControllerTest.cpp) protects persistence-failure feedback, editor retention, and position-preview ordering across layout replacement.
- [`SmartListDialogTest.cpp`](../../../../test/linux-gtk/list/SmartListDialogTest.cpp) covers immediate preview on population and how write and preview diagnostics appear together and change across edits, refreshes, and retry. [`ListNavigationControllerTest.cpp`](../../../../test/linux-gtk/list/ListNavigationControllerTest.cpp) covers Create rejecting a current draft before filter debounce and retrying after a writer rejection without discarding the draft.

## Related documents

- [Application shell architecture](../../shell/README.md)
- [Presentation architecture](../../presentation/README.md)
- [GTK active-library lifecycle](active-library-lifecycle.md)
- [Shell layout lifecycle](../../shell/layout-lifecycle.md)
- [Application managed-state reference](../../../reference/persistence/application-config.md)
