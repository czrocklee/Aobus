# Use the Windows desktop

Open a local music library in the native Windows WinUI application (`Aobus.exe`), switch seamlessly between **Modern Mode** and **Classic Mode**, customize columns and panes, control playback, and apply custom semantic themes.

## System and storage requirements

- Windows 11 24H2 or Windows Server 2025 (x64) with the unpackaged Aobus WinUI build and its Windows App Runtime dependency.
- Store your music root on a **local filesystem** on the Windows machine. Network shares—both mapped drive letters and UNC paths—are unsupported because they do not provide safe database locking ([library database](../reference/library/storage/database.md)). Connecting over Remote Desktop to a Windows host whose library resides on that host's local disk is supported.

## Open, switch, and scan libraries

1. Start `Aobus.exe`. Modern mode opens by default (using a harmless empty fallback library on first run).
2. Choose **More → Open Library…** in Modern mode, or **File → Open Library…** (or the toolbar **Open** button) in Classic mode, and pick your music folder.
   - Reselecting the active folder does nothing.
   - Selecting a different folder saves session state, closes the current `Aobus.exe` process (stopping active playback and requesting cancellation of running tasks), and starts a new process and window for the chosen folder. If the folder has no Aobus database yet, an initial scan begins automatically.
3. After files beneath the root change—or to retry a failed initial scan—choose **More → Scan Library** in Modern mode, or **File → Scan** (or the toolbar **Scan** button) in Classic mode. Wait for an active scan to finish before starting another; see [Manage a library](manage-library.md) for scan behavior and CUE sheets.

## Switch between Modern and Classic modes

Switching between **Modern Mode** and **Classic Mode** keeps playback, the active library, the open List and presentation, and any running scan or YAML transfer alive without interruption (Classic reports background transfer completion in its status bar).

| Action                | Modern Mode                                                | Classic Mode                                                         |
| --------------------- | ---------------------------------------------------------- | -------------------------------------------------------------------- |
| Switch shell mode     | **More → Classic Mode**                                    | **View → Modern Mode**                                               |
| Open / scan library   | **More → Open Library…** / **Scan Library**                | **File → Open Library…** / **Scan** (or toolbar **Open** / **Scan**) |
| Import / export YAML  | **More → Import Library Data…** / **Export Library Data…** | **File → Import Library Data…** / **Export Library Data…**           |
| Show or hide columns  | **More → Columns…**                                        | **View → Columns…**                                                  |
| Toggle Track Details  | **Track Details** button in browser bar                    | **View → Track Details**                                             |
| Open Track Properties | **More → Properties…**, row menu, or `Alt+Enter`           | **View → Properties…**, row menu, or `Alt+Enter`                     |
| Reveal playing track  | **Playback options → Reveal Current Track** or `Ctrl+L`    | **Playback → Reveal Current Track** or `Ctrl+L`                      |
| Reload custom theme   | **More → Reload Theme**                                    | **View → Reload Theme**                                              |
| Primary click on Soul | Play / Pause                                               | Open output device selector                                          |

## Browse Lists, columns, and panes

- **Lists and view history:** Select **All Tracks** or a saved List in the **Library** pane (expand parents to browse nested Lists). In Modern mode, use the presentation button above the table to choose **Songs**, **Albums**, **Artists**, **Genres**, **Years**, classical presets, **Manual Order**, or custom presets. Revisit previous views with the Modern back button, `Alt+Left`/`Alt+Right`, or mouse Back/Forward buttons. Right-click **All Tracks** or a List for **New List…**, **Edit List…**, and **Delete List** / **Delete List and Descendants…** ([Organize music with Lists and Playlists](organize-with-lists.md)).
- **Filtering:** Type in **Filter tracks** using Quick or Expression mode ([Understand filtering and suggestions](manage-library.md#understand-filtering-and-suggestions)), and choose **Create List from current filter** when the filter is non-empty and valid ([Filter tracks and save a List](manage-library.md#filter-tracks-and-save-a-list)).
- **Sorting and columns:** Click a sortable header to sort (in grouped views, sorting reorders tracks within each group rather than reversing groups; reselect the current presentation to clear a temporary column sort). Drag a header's right edge to resize it, right-click a header for **Move left** / **Move right**, and open **Columns…** to show or hide fields per List across presentations without losing saved column widths or positions (you cannot uncheck the last visible column).
- **Navigation and Track Details panes:** Drag the splitter on either inline pane to resize it (saved in [Windows desktop state](../reference/windows/desktop-state.md)). On medium or narrow windows, **Track Details** opens as a floating overlay and the navigation pane compacts automatically. Missing cover art uses fixed placeholders on Windows (monogram in group headings, vinyl in **Track Details**, equalizer in Now Playing).

## Edit tracks, play music, and transfer backups

- **Metadata, Credits, and Manual Order:** Press `Alt+Enter` (or click a **Credits scope:** button in **Track Details**) to edit fields, [Credits](edit-metadata.md#edit-credits), shared tags, and custom metadata in **Properties…** ([Edit track metadata](edit-metadata.md)). Right-click track rows for **Add to Playlist**, **Remove from _Playlist_ (_tag_)**, and **Manual Order** (`Alt+Up`, `Alt+Down`, `Alt+Home`, `Alt+End`, and **Reset Order**; Windows uses menu and keyboard commands rather than row drag handles; see [Organize music with Lists and Playlists](organize-with-lists.md)).
- **Playback and Soul:** Double-click a track row to start playback, control transport from Now Playing or Windows media keys/SMTC, press `Left`/`Right` on the focused seek slider (five-second steps; disabled when duration is `--:--`), and choose a WASAPI endpoint from the output selector (if a preferred named endpoint is disconnected at launch, Aobus waits rather than routing through the default speakers). Right-click Soul for the system menu, hold it for full-screen Soul, or hover it to read the **Audio Pipeline** ([Inspect playback quality](play-music.md#inspect-playback-quality)).
- **YAML backups:** Run **Export Library Data…** or **Import Library Data…** when **Properties** and List dialogs are closed (only one transfer runs at a time). On import, **Merge (keep records outside the backup)** applies immediately after file selection, whereas **Restore (replace the backup scope after preview)** displays **Confirm Restore** before applying ([Back up and restore](backup-and-restore.md)). Closing the window during a transfer requests cancellation rather than rolling back an already-submitted commit.

## Apply a custom theme

Create `%LOCALAPPDATA%\Aobus\windows-theme.yaml` matching the schema in [Windows desktop state](../reference/windows/desktop-state.md), then choose **Reload Theme**. Delete the file and choose **Reload Theme** to return to the built-in Windows appearance.

## Troubleshooting

- **No track columns are visible in this presentation.:** Click **Columns…** beside the message and check at least one field; your other saved column choices remain intact.
- **Aobus could not start: after switching libraries:** The successor process could not open the selected folder and exited; relaunching `Aobus.exe` reopens the previously saved library if available. Unlike an open failure, a scan failure keeps the selected folder open for **Scan Library** / **Scan** retry.
- **Network share refused:** Mapped drive letters and UNC paths have the same locking limitation; copy the library onto a disk local to the Windows host.
- **Theme reload failed:** Fix the reported field, type, or color in `windows-theme.yaml` (the previous valid theme stays active until fixed), or remove the file and choose **Reload Theme**.
- **Properties disabled or busy:** If the library changed underneath **Properties…**, choose **Reload → Discard Changes** or reopen the dialog. On **Library is busy. Try again.**, wait for the active task to finish and click **Save** again.
- **Import failed::** Check Modern's notification details or hover Classic's status bar for YAML syntax, version, path, or concurrent-change diagnostics; failed imports apply no partial changes.
- **Missing audio devices or media keys:** Verify that the Windows Audio service and target endpoint are enabled; if media keys fail over Remote Desktop, test in a local console session because RDP clients can intercept media keys.

## Related documents

- [Manage a library](manage-library.md)
- [Organize music with Lists and Playlists](organize-with-lists.md)
- [Edit track metadata](edit-metadata.md)
- [Play music](play-music.md)
- [Back up and restore](backup-and-restore.md)
- [Windows desktop state](../reference/windows/desktop-state.md)
- [Keymap reference](../reference/shell/keymap.md)
- [Supported audio files](../reference/media/audio-file.md)
