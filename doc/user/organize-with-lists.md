# Organize music with Lists and Playlists

Define dynamic track collections with filter expressions, curate tag-backed Playlists with direct Add and Remove actions, nest derived Lists under parent Lists, and arrange **Manual Order** sequences without losing sorted or grouped views.

## How Lists, Playlists, and nesting work

Every saved entry in the List sidebar uses the same [List model](../reference/library/model/list.md):

- **Filter membership:** A List's local filter selects tracks from its source. An empty local filter inherits every track from its parent (**All Tracks** for a root List).
- **Playlists:** **New Playlist…** in GTK and `:playlist new` in the TUI use a template that creates a List whose local filter is one positive tag (such as `#"road-trip"`) with **Manual Order** as its presentation. That tag remains ordinary global track metadata usable in tag editors and other queries, and renaming the Playlist does not rename the tag.
- **Nesting (`Based on`):** Nesting is a live data dependency, not a cosmetic folder. A child List sees only its parent's current members, applies its own local filter, and inherits the parent's effective order for any tracks without saved positions of their own.

## Create a List or Playlist

### Create an expression-backed List

1. In GTK or the Windows desktop, right-click **All Tracks** or the saved List that should act as parent and choose **New List…**. In the TUI, run `:list new` for a blank List or `:list from-filter` to reuse the current Quick Filter.
2. Enter a **Name**, an optional **Description**, and a **Local Filter** (**Expression** in the TUI). Use the [predicate language](../reference/query/predicate-language.md) or leave the field empty to include every track from the parent. To change the parent in the TUI, dismiss any suggestions with `Escape`, move down to **Based on**, and press `Left` or `Right`.
3. Check the preview and any inherited filter. GTK and the TUI show up to ten sample tracks alongside the total count; Windows shows the match count. Zero matches is valid, whereas **Preview unavailable** indicates the source could not be evaluated.
4. In GTK or Windows, choose an initial presentation and select **Create**. In the TUI, press `Ctrl+S` to save and open the List with **Auto**.

For example, run `:filter Bach` while browsing a saved List, then `:list from-filter`. The [TUI editor](../reference/tui/command.md#saved-list-editor-keys) shows the search expression Aobus generated for `Bach`. Keep **Based on** set to the current List to search only its members, or choose **All Tracks** to search the whole library.

### Create a tag-backed Playlist

Check the preview before saving. The Playlist includes every track from the selected parent (**Based on**) that already has the tag. Choose an unused tag to start empty.

- **TUI:** Run `:playlist new` and enter a **Name**. **Membership Tag** follows the name until you edit the tag yourself. To override it, enter a literal tag name such as `road-trip`, not the expression `#"road-trip"`. Match an existing tag’s capitalization exactly: the filter distinguishes `Live` from `live`, but quick tags won’t create a second spelling that differs only in case. Press `Ctrl+S` to save and open the Playlist in **Manual Order**.
- **GTK desktop:** Right-click **All Tracks** or a parent List, choose **New Playlist…**, enter a **Name**, confirm or customize the **Membership Tag**, and select **Create**.
- **Windows desktop:** Right-click **All Tracks** or a parent List, choose **New List…**, enter a single positive tag such as `#"road-trip"` in **Local Filter**, choose **Manual Order** as the presentation, and select **Create**.

## Add and remove Playlist tracks

You can add or remove tracks directly in any saved List whose entire local filter is one positive tag. Lists with computed filters (such as `#"road-trip" and $year >= 2020`) are managed by editing track tags or the filter expression instead.

For a nested Playlist, every selected track must belong to its parent List **before** you add the tag. Otherwise nothing changes. Adding the tag can also take a track out of the parent. For example, if the parent matches `not #live`, a track you tag `live` will no longer appear in the parent or its Playlists. The TUI reports how many tracks it tagged and how many of your selected tracks now belong to the Playlist.

Changing a shared tag can affect other Lists too. The TUI’s `:playlist add` and `:playlist remove` commands ask for confirmation before changing a shared tag.

- **Add in the TUI:** [Mark tracks or focus one](use-tui.md#select-and-edit-tracks) and run `:playlist add`. Highlight a Playlist and press `Enter`, or press `N` for **New Playlist and add**. The [Playlist editor](#create-a-tag-backed-playlist) starts with the current List as parent, without its Quick Filter. After adding, press `Enter` or `Escape` to keep browsing, or `o` when offered to open the Playlist with the remaining members of your selection marked. If adding fails after creation, the Playlist is saved. Use **Retry** if offered, or [restart the command](../reference/tui/command.md#playlist-membership-keys) and choose the existing Playlist.
- **Add in GTK or Windows:** Right-click selected tracks and choose a target under **Add to Playlist**. When no writable Playlists are available, the submenu displays **No Playlists to add to** (GTK also offers **Create a Playlist…**, or **Manage Lists…** when computed Lists were omitted).
- **Remove tracks deliberately:** In the active Playlist, run `:playlist remove` and confirm with `Enter` (TUI), or right-click selected tracks and choose **Remove from _Playlist_ (_tag_)** (GTK or Windows). Aobus removes the tag from those tracks and forgets their saved positions in this Playlist, so re-added tracks follow the ranked tracks in parent order.
- **Hide temporarily via tag editing:** Removing the same tag in the ordinary tag editor or with TUI quick tags removes the track from current membership while retaining its hidden saved position if you restore the tag later.

## Arrange Manual Order

**All Tracks** has no saved order; use a saved List (create a root List with an empty filter to arrange your entire library manually).

1. Select **Manual Order** or another flat, ungrouped custom presentation with no sort fields ([track presets](../reference/presentation/track-preset.md)). If a column-header sort is temporarily blocking moves, reselect **Manual Order** to clear the column sort without changing saved positions.
2. Move selected tracks using any of these controls:
   - **GTK drag handle:** Clear the quick filter and drag the handle beside a row to a target gap (multi-row selections keep their relative order). Windows and TUI do not use row drag handles.
   - **Context menu or TUI command:** Open the selected row's **Manual Order** submenu in GTK or Windows, or run `:order up`, `:order down`, `:order top`, or `:order bottom` in the TUI.
   - **Keyboard shortcuts (GTK, Windows, and TUI):**

     | Action             | Default shortcut | With Quick Filter active         |
     | ------------------ | ---------------- | -------------------------------- |
     | **Move Up**        | `Alt+Up`         | Unavailable (clear filter first) |
     | **Move Down**      | `Alt+Down`       | Unavailable (clear filter first) |
     | **Move to Top**    | `Alt+Home`       | Available                        |
     | **Move to Bottom** | `Alt+End`        | Available                        |

     GTK commits at most one move per physical key press rather than repeating through OS key auto-repeat.

The first move saves positions for the List. Switching to **Albums**, **Artists**, **Years**, or another sorted presentation never erases saved positions: switching back to **Manual Order** restores your sequence. In grouped presentations, sequential playback follows the flat sort order rather than group headings.

To clear or prune saved positions:

- **Reset Order:** Choose **Manual Order → Reset Order** (GTK or Windows), run `:order reset` (TUI), or run `aobus -C /music list order reset <listId>` ([CLI](../reference/cli/command.md)) to forget every saved position and return to filtered parent order.
- **Forget Hidden Positions:** Choose **Manual Order → Forget Hidden Positions** (GTK) or run `aobus -C /music list order forget-hidden <listId>` (CLI) to drop saved positions only for tracks currently outside List membership while keeping the visible order intact.

## Delete Lists safely

Deleting a List never deletes audio files on disk. Deleting the currently open List returns the active view to **All Tracks**.

- Right-click a leaf List in GTK or Windows and choose **Delete List** (or run `:list delete` in the TUI).
- When a List has child Lists, **Delete List** is disabled; choose **Delete List and Descendants…** (or `:list delete` in the TUI) to inspect and delete the complete derived subtree atomically.
- Deleting a writable single-tag Playlist offers an unchecked-by-default option to remove its tag from affected tracks and warns when other Lists reference that tag. Tags belonging to nested Playlists are preserved.

## Troubleshooting

- **Library is busy:** Scans, YAML transfers, or background identity indexing temporarily block membership and order writes. Wait for the task to finish and retry.
- **The List changed:** Membership, presentation, filter state, or library revision changed mid-gesture. Retry from the updated rows.
- **No drag handle in GTK:** Confirm you are viewing a saved List in **Manual Order** (or a flat unsorted custom view), clear any quick filter or filter error, and reselect **Manual Order** if a header sort arrow is active.
- **Playlist missing from Add to Playlist:** Confirm its local filter is a single positive tag and, in GTK or Windows, that it is not already the active List; if adding to a nested Playlist fails, confirm its parent List contains every selected track.

## Related documents

- [Manage a library](manage-library.md)
- [Predicate language reference](../reference/query/predicate-language.md)
- [Track presentation presets](../reference/presentation/track-preset.md)
- [List model](../reference/library/model/list.md)
- [CLI command reference](../reference/cli/command.md)
