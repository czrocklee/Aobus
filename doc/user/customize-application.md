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

- **Edit shell structure:** Choose **View → Edit Layout…** (or click **Edit Layout…** on **Settings → Layout**) to open **Layout Editor**. Use **Apply** to preview changes in the live window, **Save** to write the customized preset ([layout document reference](../reference/shell/layout-document.md)), or **Cancel** to restore the state from before the editor opened.
- **Change missing-cover placeholders:** In **Layout Editor**, select the `track.table` (**Group Cover Placeholder**), `track.coverArt` (**Placeholder Style**), or `playback.image` (**Placeholder Style**) node and choose **Monogram**, **Music Note**, **Vinyl**, **Equalizer**, or **Soul** ([layout schema reference](../reference/shell/layout-schema.md)). Group headings, track detail, and Now Playing are configured independently and draw over the surrounding surface without a tile background.
- **Manage panel sizes vs layout defaults:** Dragging collapsible splitters in the workspace updates runtime component state without altering your authored layout document. Choose **View → Save Current Panel Sizes as Layout Defaults** to promote current splitter positions into the active layout preset, or **View → Reset Runtime Layout State** to return to the preset's authored defaults.

## Related documents

- [Get started](get-started.md)
- [Play music](play-music.md)
- [Keymap reference](../reference/shell/keymap.md)
- [Layout document reference](../reference/shell/layout-document.md)
- [Layout schema reference](../reference/shell/layout-schema.md)
- [Application config reference](../reference/persistence/application-config.md)
