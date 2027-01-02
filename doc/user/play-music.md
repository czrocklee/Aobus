# Play music in the Linux GTK application

Start sequential or shuffled playback from any library view in the Linux GTK desktop, reveal the playing track, control how PipeWire or ALSA outputs behave when devices disconnect, and inspect live playback quality. For other frontends, see [Use the Windows desktop](use-windows-desktop.md) and [Use the terminal frontend](use-tui.md).

## Start and control playback

1. Open **All Tracks** or a saved List, select the starting track, and press `Enter` or double-click the row.
   - The view where playback starts supplies the eligible tracks and flat sort order for sequential playback. Group headings are not playable items, so sequential playback crosses groups in flat sort order. Browsing other Lists afterward does not change the active playback sequence.
2. Control transport from the window, Linux desktop media controls ([MPRIS reference](../reference/linux/mpris.md)), or default [keyboard shortcuts](../reference/shell/keymap.md):

   | Action             | Default shortcut |
   | ------------------ | ---------------- |
   | **Play/Pause**     | `Ctrl+P`         |
   | **Previous**       | `Ctrl+Left`      |
   | **Next**           | `Ctrl+Right`     |
   | **Toggle Shuffle** | `Ctrl+U`         |
   | **Cycle Repeat**   | `Ctrl+R`         |
   | **Reveal Track**   | `Ctrl+L`         |
   - **Play** resumes a paused or restored track even if a different row is selected; when stopped with nothing to resume, **Play** starts the first selected track visible in the current view. With Shuffle active, **Previous** walks backward through playback history when it does not restart the current track.

3. Drag or click the seek slider, or focus it and press `Left` or `Right` without modifiers to step five seconds per press. If a new track starts (or the current track restarts) mid-drag, release the slider and drag again. When total duration displays `--:--`, elapsed time updates normally while seeking is disabled.
4. Click the volume button for fine slider control, scroll over it in two-percentage-point steps, or middle-click it to **Toggle Mute**.

## Reveal the playing track

- Press `Ctrl+L` (or click **Show the currently playing track**) to select and scroll to the active track in the List where playback started, falling back to **All Tracks** if that List was deleted or no longer contains the track.
- If an active quick filter hides the playing track in that List, Aobus reveals it in an unfiltered view without erasing your filter text; press the mouse Back button once to return to your previous view and filter.
- When a session reopens with a restorable track, Now Playing displays its cover art before playback starts. If the layout assigns **Jump to Album** to the Now Playing cover slot, clicking the slot selects that track in **All Tracks** under the **Albums** presentation without starting playback (even when the track has no cover art).

## Configure PipeWire and ALSA outputs

Choose an output device from the playback bar or **Edit → Settings… → Playback/Output**:

### PipeWire outputs

- **Pin a named device (default):** Select a named output (such as a USB DAC) and leave **Let system use other outputs** off. If that device is absent at startup or disconnects mid-stream, Aobus holds the active track and position rather than playing through built-in speakers. Reconnect the device or select another working output, then press **Play** (pressing **Stop** clears the held track while keeping your output preference).
- **Allow fallback routing:** Turn **Let system use other outputs** on to let PipeWire route audio to another device when your preferred device is unavailable. In **Exclusive Mode**, rerouted playback still requests exclusive access and fails if the substitute device is busy.
- **Follow desktop routing:** Choose **System Default** when you do not want to prefer a specific named device.
- If Aobus reports **Select the PipeWire output again. The saved choice is invalid.** (for example, after a device rename or legacy numeric ID), select the intended device again from the list.

### Direct ALSA outputs

- Saved ALSA selections follow hardware endpoint identity across Linux card-number changes rather than raw `hw:X,Y` indices, and never fall back silently to another device or **System Default**.
- When configured for ALSA, the compact output button displays **ALSA**; open the output chooser to check whether the target device is currently present.
- If Aobus reports **Select the ALSA output again. It was saved under an old device ID.**—or if moving a USB DAC to another port changed its hardware path—open **Edit → Settings… → Playback/Output** and select the device again. If a USB DAC appears in `aplay -l` yet is missing from Aobus, reconnect it to its original USB port so its playback endpoint can be identified unambiguously.

## Inspect playback quality

Open the **Audio Pipeline** / quality panel while a track is active. The same three questions apply across GTK, the Windows desktop, and the TUI:

1. **Source fidelity:** Whether the encoded source is lossless or lossy. A lossy source can still achieve **Clean lossy delivery** when no further signal modifications occur downstream.
2. **Pipeline changes:** Whether the observed software and device path resamples, remaps channels ([channel order reference](../reference/media/channel-order.md)), truncates bit precision, mixes other applications, or applies software gain. Bit-transparent integer padding and lossless float round-trips preserve the signal. Verified hardware volume preserves the digital path; software attenuation alters samples; software amplification warns of clipping risk; unclassified device volume is reported conservatively as an intervention.
3. **Path verification:** Whether the audio backend exposes complete format evidence all the way to the output sink. **Partially verified path** or **Unknown pipeline** indicates missing backend evidence, not proof of audible degradation.

Quality findings describe the live playback route rather than stored track metadata, and update automatically whenever the track or output route changes.

## Related documents

- [Get started](get-started.md)
- [Customize the GTK application](customize-application.md)
- [Keymap reference](../reference/shell/keymap.md)
- [Channel order reference](../reference/media/channel-order.md)
- [Linux MPRIS reference](../reference/linux/mpris.md)
