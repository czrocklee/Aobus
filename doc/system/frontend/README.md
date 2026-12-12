# Frontend composition

Each frontend selects platform paths and an executor, constructs the appropriate runtime, and adapts shared state and commands to its host environment. The [system overview](../overview.md) defines layer dependency directions, and [interactive session lifecycle](../session-lifecycle.md) defines runtime placement, restore, checkpoint, and teardown ordering.

| Frontend | Adapter contracts                                                                                                                                 | Development and user guides                                                                                                              |
| -------- | ------------------------------------------------------------------------------------------------------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------- |
| GTK      | [GTK desktop](gtk.md), [Linux MPRIS](mpris.md), [application shell](../shell.md)                                                                  | [GTK lifetime](../../development/gtk-lifetime.md), [GTK style](../../development/gtk-style.md), [Get started](../../user/get-started.md) |
| WinUI    | [Windows desktop](windows.md), [layout schema](../../reference/shell/layout-schema.md), [desktop state](../../reference/windows/desktop-state.md) | [Windows development](../../development/windows.md), [Use the Windows desktop](../../user/use-windows-desktop.md)                        |
| AppKit   | [AppKit desktop](appkit.md), [desktop library lifecycle](../desktop-library-lifecycle.md)                                                         | [macOS development](../../development/macos.md)                                                                                          |
| TUI      | [TUI shell and authoring](tui.md), [Linux MPRIS](mpris.md), [TUI commands](../../reference/tui/command.md)                                        | [Use the TUI](../../user/use-tui.md)                                                                                                     |
| CLI      | [CLI execution](cli.md), [CLI commands](../../reference/cli/command.md)                                                                           | [Use the CLI](../../user/use-cli.md)                                                                                                     |

## Native target and test boundaries

- **System media (`app/systemmedia/`):** [Linux MPRIS](mpris.md) serves GTK and TUI and is gated by `//bazel:system_media_enabled`. The Windows SDK SMTC adapter serves WinUI, and the macOS MediaPlayer adapter serves [AppKit](appkit.md); neither depends on its frontend or on `//bazel:system_media_enabled`.
- **Shared desktop launch (`app/desktop/`):** supplies pure root-selection, startup-planning, successor-protocol, and detached-launch primitives shared by GTK, WinUI, and AppKit, without toolkit event loops, runtime state, or checkpoint policy. TUI and CLI do not link it.
- **WinUI (`app/windows-winui/`):** owns Windows App SDK window lifetime, XAML resources, dispatcher marshalling, native pickers, and the Modern and Classic shells. Compiled frontend logic lives in the WinUI library target while `aobus-winui` is the thin final link and resource deployment target; WinRT-free shell policy also compiles into the cross-platform unit-test suite without entering shared UIModel.
- **AppKit (`app/macos-appkit/`):** native macOS desktop slice using native AppKit composition rather than layout documents. Its `ao_appkit` object target backs both the application bundle and the native GUI scenario runner.

See [validation and review](../../development/test/validation-and-review.md) and [test suites](../../development/test/test-suite.md) for host-specific verification boundaries.
