# Get started with the Linux GTK application

Open a music folder in the Linux GTK desktop, index its [supported audio files](../reference/media/audio-file.md), and start playing music. Aobus stores its database beneath your selected music root at `.aobus/library/` ([managed file locations](../reference/persistence/location.md)) and never modifies your audio files on disk.

For the native Windows application, see [Use the Windows desktop](use-windows-desktop.md). For terminal use, see [Use the terminal frontend](use-tui.md) or [Use the Aobus CLI](use-cli.md).

## Open and index a music folder

1. Start the Linux GTK application:

   ```bash
   aobus-gtk
   ```

2. Choose **File → Open Library…** and select the folder that contains your music.
   - Reselecting the active music folder keeps and focuses the current window.
   - Selecting a different folder saves session state, closes the current window and process (stopping any active playback), and launches a new Aobus process and window for the selected library.
3. If the folder has no existing Aobus database, wait for the automatic initial scan to complete. Follow scan progress in the activity status; files with unsupported extensions are skipped.
4. When opening an existing library whose files on disk have changed, choose **File → Scan Library** to reconcile them.
5. Select a track row and press `Enter` or double-click it to start playback from the current view.

## Check the result

- Supported audio files beneath the selected folder appear in the track table.
- The activity status reports **Library scan complete** or **Library is up to date**.
- Starting a track updates Now Playing and enables the transport controls.

## Related documents

- [Manage a library](manage-library.md)
- [Play music](play-music.md)
- [Customize the GTK application](customize-application.md)
- [Supported audio files](../reference/media/audio-file.md)
- [Managed file locations](../reference/persistence/location.md)
