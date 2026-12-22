# Desktop successor protocol

This page defines the private post-`argv[0]` command-line arguments passed from an Aobus GTK, WinUI, or AppKit process to its library-switch successor process (`app/desktop/include/ao/desktop/LibrarySuccessorProtocol.h`).
The protocol coordinates two processes from the same installed build without an external version; restart orchestration belongs to the [desktop library lifecycle](../../system/desktop-library-lifecycle.md).

## Arguments and remainder handling

`librarySuccessorArguments()` encodes requests (excluding `argv[0]`) in canonical split form:

```text
--aobus-successor --library-root <absolute-utf8-path> [--scan-after-open]
```

| Argument                 |                   Cardinality | Value            | Meaning                                           |
| ------------------------ | ----------------------------: | ---------------- | ------------------------------------------------- |
| `--aobus-successor`      | Exactly one in successor mode | None             | Marks the process as a parent-launched successor. |
| `--library-root`         | Exactly one in successor mode | Next argument    | Target library root path.                         |
| `--library-root=<value>` |          Alternative spelling | Suffix after `=` | Target library root path in attached form.        |
| `--scan-after-open`      |                   Zero or one | None             | Requests an eager scan after opening the library. |

`parseLibrarySuccessorProtocol()` accepts these tokens in any order, consumes them, and preserves all other arguments in their original order for frontend-specific handling:

- **GTK:** Partitions the remainder between Aobus flags (`-v`, `--log-level`, `--version`) and GTK toolkit options (`--gapplication-replace` is not a protocol token and stays in the remainder).
- **WinUI:** Decodes `GetCommandLineW()` via `CommandLineToArgvW` into strict UTF-8 and rejects any non-empty remainder with `InvalidInput`.
- **AppKit:** Accepts native `--state-root <path>` (repeatable, last value wins; appended by the AppKit parent after releasing its state lease so the successor inherits the state root) and `--library <path>` (at most once, rejected when combined with a successor request). Both native options require an immediately adjacent nonempty argument not starting with `-` in the original `argv` (use `./-foo` for a dash-prefixed relative path) and resolve relative paths to absolute paths at startup; any other or incomplete remainder fails with exit code `2`.

## Validation rules

- `--aobus-successor`, `--library-root` (in either spelling), and `--scan-after-open` must not be duplicated.
- `--aobus-successor` and `--library-root` must appear together (`--scan-after-open` without that pair is invalid).
- Split `--library-root` requires a nonempty following argument that does not start with `-`; `--library-root=<value>` requires a nonempty suffix.
- The `--library-root` value must be valid UTF-8 and already absolute (`./-foo` is rejected); parsing lexically normalizes the path without checking filesystem existence (startup planning validates the directory).
- Encoding requires a nonempty absolute `libraryRoot` and emits its lexically normalized native UTF-8 spelling without `argv[0]`.

## Compatibility

This surface is a private handoff within a single Aobus build, not a public CLI, persisted schema, or cross-version IPC contract; updates change the shared protocol and all three desktop consumers together.

## Examples

Canonical GTK/Linux request:

```text
--aobus-successor --library-root /home/listener/Music --scan-after-open
```

AppKit request preserving its native state root (shell-quoted):

```text
--aobus-successor --library-root /Users/listener/Music --state-root '/Users/listener/Library/Application Support/Aobus/macos'
```

Canonical WinUI request before Win32 UTF-16 command-line quoting:

```text
--aobus-successor --library-root C:\Users\Listener\Music
```

Accepted attached spelling with an unrelated GTK argument preserved:

```text
--display=:1 --library-root=/srv/music --aobus-successor
```

## Related documents

- [Desktop library lifecycle](../../system/desktop-library-lifecycle.md)
- [GTK frontend](../../system/frontend/gtk.md)
- [Windows frontend](../../system/frontend/windows.md)
- [AppKit frontend](../../system/frontend/appkit.md)
