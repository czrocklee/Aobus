# Customize the GTK application

Configure themes, default shell layouts, audio output devices, keyboard shortcuts, missing-cover placeholders, and panel sizes in the Linux GTK desktop.

## Change Settings and keyboard shortcuts

1. Open **Edit → Settings…** or press `Ctrl+,`.
2. On **Appearance**, select the **Classic** or **Modern** theme.
3. On **Playback/Output**, select **Choose Output Device…** to pick your preferred audio output ([Play music](play-music.md)).
4. On **Layout**, select the **Classic** or **Modern** default layout preset.
5. On **Keyboard**, click **Add…** to capture a shortcut, remove an assigned chord, reset an individual action, or choose **Reset All** ([keymap reference](../reference/shell/keymap.md)):
   - Conflicting shortcuts prompt to **Reassign** or cancel. Recognized key names match case-insensitively (for example, `pgdn` and `PageDown`).
   - If saving shortcuts fails, your active bindings stay unchanged while **Retry** and **Discard** appear at the top of the page. Closing **Settings** with an unsaved shortcut failure asks whether to retry, discard, or keep editing.

## Customize layouts, cover placeholders, and panel sizes

- **Edit shell structure:** Choose **View → Edit Layout…** (or click **Edit Layout…** on **Settings → Layout**) to open **Layout Editor**. **Apply** previews changes in the live window. **Save** writes all edited [presets](../reference/shell/layout-document.md) and makes the selected one the default. **Cancel** discards drafts and restores the layout and theme you had when you opened the editor.
  - Select a child of **Center Box** to edit its **Slot**, or a child of **Tabs** to edit **Tab Title** and **Tab Icon**. Wrapping a child keeps its place in the parent. The editor assigns a free slot when you add a child to a Center Box.
  - If a preview fails, the window still shows the last successful preview. Check the error below the layout tree, correct the draft and try **Apply** again.
  - If saving fails, your drafts stay open. You can retry after fixing a layout or a file access problem. If the error lists files that could not be restored, check those files before closing the editor. **Cancel** cannot repair them.
  - Aobus must be able to read your preset preferences even if you keep the same preset. If a newer version saved them, use that version to edit layouts. If the [configuration file](../reference/persistence/application-config.md) needs repair, note your unsaved edits and quit Aobus before changing the file. Aobus caches preferences while running.
- **Change missing-cover placeholders:** In **Layout Editor**, select the `track.table` (**Group Cover Placeholder**), `track.coverArt` (**Placeholder Style**), or `playback.image` (**Placeholder Style**) node and choose **Monogram**, **Music Note**, **Vinyl**, **Equalizer**, or **Soul** ([layout schema reference](../reference/shell/layout-schema.md)). Group headings, track detail, and Now Playing are configured independently and draw over the surrounding surface without a tile background.
- **Manage panel sizes vs layout defaults:** Dragging collapsible splitters in the workspace updates runtime component state without altering your authored layout document. Choose **View → Save Current Panel Sizes as Layout Defaults** to promote current splitter positions into the active layout preset, or **View → Reset Runtime Layout State** to return to the preset's authored defaults.

## Related documents

- [Get started](get-started.md)
- [Play music](play-music.md)
- [Keymap reference](../reference/shell/keymap.md)
- [Layout document reference](../reference/shell/layout-document.md)
- [Layout schema reference](../reference/shell/layout-schema.md)
- [Application config reference](../reference/persistence/application-config.md)
