# Reference

These pages define Aobus's external, user-authored, and persisted surfaces: commands, query and format grammars, stored schemas and compatibility rules, OS/IPC protocols, and supported media conventions.
For cross-object runtime contracts, see the [system guide](../system/README.md); for end-user workflows and contributor policy, see the [user guides](../user/README.md) and [development guide](../development/README.md).

## Commands and languages

- [CLI commands and structured output](cli/command.md)
- [TUI commands, keys, and overlays](tui/command.md)
- [Predicate expression language](query/predicate-language.md)
- [Format expression language](query/format-language.md)
- [Keyboard maps](shell/keymap.md)

## Stored and authored formats

- Library: [database](library/storage/database.md), [portable YAML](library/format/yaml.md), [Track model](library/model/track.md), [List model](library/model/list.md), and [track-field vocabulary](library/model/track-field.md).
- Managed state and sessions: [file locations](persistence/location.md), [application config](persistence/application-config.md), [playback session state](playback/session-state.md), [workspace session state](workspace/session-state.md), [persisted presentation state](presentation/persisted-state.md), [built-in track presets](presentation/track-preset.md), and [Windows desktop state](windows/desktop-state.md).
- Shell layout: [layout document language](shell/layout-document.md) and [layout schema and component vocabulary](shell/layout-schema.md).

## Media and platform protocols

- [Supported audio files and imported metadata](media/audio-file.md)
- [CUE sheet grammar and segment ranges](media/cue-sheet.md)
- [Channel order and codec slot conventions](media/channel-order.md)
- [ALAC bitstream and rejected streams](media/alac-bitstream.md)
- [Linux MPRIS interfaces and mappings](linux/mpris.md)
- [Desktop successor-process protocol](application/desktop-successor-protocol.md)
