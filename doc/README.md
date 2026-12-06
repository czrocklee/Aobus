# Aobus documentation

## Use Aobus

[Get started](user/get-started.md), [play music](user/play-music.md), [manage a library](user/manage-library.md), [organize with Lists](user/organize-with-lists.md), [edit metadata](user/edit-metadata.md), or [back up and restore](user/backup-and-restore.md).
The [user guides](user/README.md) also cover [GTK customization](user/customize-application.md), the [Windows desktop](user/use-windows-desktop.md), the [TUI](user/use-tui.md), and the [CLI](user/use-cli.md).

## Change Aobus

Start with the [contributor workflow](../CONTRIBUTING.md) and select the task you need in the [development guide](development/README.md).

| Task                                          | Start here                                                                                                              |
| --------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------- |
| Build on Linux, macOS, or Windows             | [Build and run](development/build.md), [macOS](development/macos.md), [Windows](development/windows.md)                 |
| Change a library command, scan, or live view  | [Library](system/library/README.md)                                                                                     |
| Change playback or audio output               | [Playback](system/playback/README.md)                                                                                   |
| Diagnose cancellation, callbacks, or teardown | [Execution](system/execution.md) and [session lifecycle](system/session-lifecycle.md)                                   |
| Change a stored format                        | [Persistence](system/persistence/README.md) and the [format reference](reference/README.md#stored-and-authored-formats) |
| Change UI behavior or translations            | [Presentation](system/presentation/README.md) and [localization workflow](development/localization.md)                  |
| Add a command or platform adapter             | [Frontends](system/frontend/README.md) and [command reference](reference/README.md#commands-and-languages)              |
| Write tests or investigate a lint finding     | [Testing](development/test.md) and [linting](development/linting.md)                                                    |
| Maintain a lint checker                       | [Checker development](development/lint/checker-development.md)                                                          |

## Understand Aobus

- [System guide](system/README.md): layer boundaries, state ownership, concurrency, failure recovery, and lifecycle contracts.
- [Reference](reference/README.md): exact commands, languages, stored schemas, compatibility rules, and external protocols.
- [Decisions](decision/README.md): historical rationale and rejected alternatives behind high-reversal-cost choices.

## Maintain these documents

[Writing and maintaining documentation](development/documentation.md) defines admission boundaries, pillar ownership, prose standards, and `./ao check docs`.
