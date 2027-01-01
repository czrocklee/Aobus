"""Exercise TUI library admission before and after the switch to full-screen input."""

from __future__ import annotations

import base64
import errno
import os
import re
import select
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

from python.runfiles import runfiles

if os.name == "posix":
    import fcntl
    import resource
    import termios


def runfile(label: str) -> Path:
    resolver = runfiles.Create()
    assert resolver is not None
    path = resolver.Rlocation(label)
    assert path is not None, label
    return Path(path).absolute()


class LibraryStartupTest(unittest.TestCase):
    def setUp(self) -> None:
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory(dir=os.environ["TEST_TMPDIR"]))).resolve()
        self.tui = [str(runfile(sys.argv[1])), "--system-media", "off"]
        self.env = dict(os.environ, TERM="xterm-256color", LC_ALL="C", AOBUS_ROOT=str(self.root / "ignored"))
        for key in ("HOME", "LOCALAPPDATA", "APPDATA", "XDG_CONFIG_HOME", "XDG_CACHE_HOME"):
            self.env[key] = str(self.root / key)
        if sys.argv[-1].endswith("tsan.supp"):
            shutil.copyfile(runfile(sys.argv[-1]), self.root / "tsan.supp")
            self.env["TSAN_OPTIONS"] = (self.env.get("TSAN_OPTIONS", "") + ":suppressions=tsan.supp").lstrip(":")

    def save_language(self, language: str) -> Path:
        config = self.root / ("LOCALAPPDATA/Aobus" if os.name == "nt" else "XDG_CONFIG_HOME/aobus") / "tui.yaml"
        config.parent.mkdir(parents=True)
        config.write_text(f"preferences: {{version: 1, language: {language}}}\n", encoding="utf-8")
        return config

    def prepare_english_diagnostics(self) -> set[Path]:
        if sys.platform != "linux":
            self.save_language("en")
        return set(self.root.rglob("*"))

    def assert_terminal_required(self, output: bytes) -> None:
        self.assertIn(b"requires an interactive terminal for both input and output", output)
        self.assertNotIn(b"[y/N]", output)
        self.assertNotIn(b"\x1b[?1049h", output)

    def path_failure(self, *args: str, status: int = 1) -> bytes:
        before = set(self.root.rglob("*"))
        result = subprocess.run(
            [*self.tui, *args], input=b"", capture_output=True, cwd=self.root, env=self.env, timeout=10
        )
        self.assertEqual(result.returncode, status, result.stderr)
        self.assertEqual(result.stdout, b"")
        self.assertNotIn(b"[y/N]", result.stderr)
        self.assertEqual(set(self.root.rglob("*")), before)
        return result.stderr

    def test_missing_or_empty_values_neither_consume_options_nor_use_defaults(self) -> None:
        self.prepare_english_diagnostics()

        def check(option: str, status: int, *args: str) -> None:
            with self.subTest(args=args):
                self.assertIn(option.encode(), self.path_failure(*args, status=status))

        for option in ("--library", "--database", "--config"):
            following = "--database=db" if option == "--library" else "--library=music"
            check(option, 114, option + "=", following)
            check(option, 114, option + "=", "music")
            check(option, 1, option, "", following)

        for following in ("--library", "--library=music", "-l", "-lmusic", "-l=music", "--version"):
            check("--database", 114, "--database", following)
        for following in ("--config", "--config=x", "-h", "--help"):
            check("--library", 114, "-l", following)
        check("--cover-art-mode", 114, "--cover-art-mode", "--version")
        for following in (
            "--database",
            "--database=store",
            "--log-level=off",
            "--cover-art-mode",
            "--system-media=off",
        ):
            check("--config", 114, "--library=music", "--config", following)
        if os.name == "nt":
            for following in ("/library", "/l:music", "/config:state", "/database:store", "/help", "/version"):
                check("--config", 114, "--config", following)

        for literal in ("-music", "--database-notes", "/notes", "/history", "/library-notes"):
            with self.subTest(literal=literal):
                self.assert_terminal_required(self.path_failure("--config", literal))
        if os.name != "nt":
            self.assert_terminal_required(self.path_failure("--config", "/config"))
        self.assertIn(b"--config=VALUE", self.path_failure("--config", "--help", status=114))

    def test_piped_consent_cannot_create_a_library(self) -> None:
        before = self.prepare_english_diagnostics()
        result = subprocess.run(self.tui, input=b"yes\n", capture_output=True, cwd=self.root, env=self.env, timeout=10)
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(result.stdout, b"")
        self.assert_terminal_required(result.stderr)
        self.assertEqual(set(self.root.rglob("*")), before)

    if os.name == "posix":

        def launch(
            self,
            *args: str,
            piped: bytes | None = None,
            controlling: bool = True,
            limit_data: bool = False,
            cover_mode: str = "off",
        ) -> None:
            self.master, slave = os.openpty()
            self.addCleanup(os.close, self.master)
            termios.tcsetwinsize(slave, (30, 110))

            def setup() -> None:
                if controlling:
                    fcntl.ioctl(1, termios.TIOCSCTTY, 0)
                if limit_data:
                    # Allow the two LMDB metadata pages, but not the first schema commit.
                    signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
                    limit = 2 * resource.getpagesize()
                    resource.setrlimit(resource.RLIMIT_FSIZE, (limit, limit))

            with os.fdopen(slave, "rb+", buffering=0) as terminal:
                self.child = self.enterContext(
                    subprocess.Popen(
                        [*self.tui, "--cover-art-mode", cover_mode, *args],
                        cwd=self.root,
                        env=self.env,
                        start_new_session=True,
                        preexec_fn=setup,
                        stdin=subprocess.PIPE if piped is not None else terminal,
                        stdout=terminal,
                        stderr=terminal,
                    )
                )
            self.addCleanup(self.child.kill)
            if piped is not None:
                assert self.child.stdin is not None
                self.child.stdin.write(piped)
                self.child.stdin.close()

        def receive(self, *markers: bytes) -> bytes:
            deadline = time.monotonic() + 15
            output = bytearray()
            while True:
                remaining = deadline - time.monotonic()
                if remaining <= 0 or not select.select([self.master], [], [], remaining)[0]:
                    self.fail(f"Timed out waiting for {markers!r}: {output[-1024:]!r}")
                try:
                    block = os.read(self.master, 65536)
                except OSError as error:
                    if error.errno != errno.EIO:
                        raise
                    break
                if not block:
                    break
                output.extend(block)
                if any(marker in output for marker in markers):
                    return bytes(output)
            if markers:
                self.fail(f"Terminal closed before {markers!r}: {output[-1024:]!r}")
            return bytes(output)

        def finish(self, status: int) -> bytes:
            output = self.receive()
            self.assertEqual(self.child.wait(timeout=10), status, output[-1024:])
            return output

        @unittest.skipUnless(sys.platform == "linux", "Non-UTF-8 path")
        def test_unresolvable_paths_report_one_safe_utf8_line(self) -> None:
            loop = os.fsdecode(b"loop-\xff\n\x1b")
            (self.root / loop).symlink_to(loop)
            for option, path in (("--library", loop), ("--config", f"{loop}/state.yaml")):
                with self.subTest(option=option):
                    error = self.path_failure(option, path)
                    self.assertIn(b"loop-", error)
                    self.assertNotIn(b"\x1b", error)
                    self.assertEqual(len(error.decode("utf-8").splitlines()), 1)

        def test_invalid_music_roots_fail_before_creation_confirmation(self) -> None:
            (self.root / "file").touch()
            (self.root / "dangling").symlink_to("missing")
            for music in ("file/music", "dangling", "dangling/music"):
                with self.subTest(music=music):
                    error = self.path_failure(
                        "--library", music, "--database", "custom", "--config", "workspace/state.yaml"
                    )
                    self.assertIn(b"--library", error)

        def test_redirected_output_cannot_accept_terminal_consent(self) -> None:
            before = self.prepare_english_diagnostics()
            master, slave = os.openpty()
            self.addCleanup(os.close, master)
            with os.fdopen(slave, "rb", buffering=0) as terminal:
                os.write(master, b"yes\n")
                result = subprocess.run(
                    self.tui, stdin=terminal, capture_output=True, cwd=self.root, env=self.env, timeout=10
                )
            self.assertEqual(result.returncode, 1, result.stderr)
            self.assertEqual(result.stdout, b"")
            self.assert_terminal_required(result.stderr)
            self.assertEqual(set(self.root.rglob("*")), before)

        def test_redirected_input_without_a_controlling_terminal_is_not_consent(self) -> None:
            before = self.prepare_english_diagnostics()
            self.launch(piped=b"yes\n", controlling=False)
            self.assert_terminal_required(self.finish(1))
            self.assertEqual(set(self.root.rglob("*")), before)

        def test_declining_on_the_controlling_terminal_preserves_all_destinations(self) -> None:
            database = self.root / "custom"
            database.mkdir()
            (database / "data.mdb").touch()
            (database / "lock.mdb").write_bytes(b"occupied")
            before = set(self.root.rglob("*"))
            self.launch("-l", "music", "--database", "custom", "--config", "workspace/state.yaml", piped=b"yes\n")
            prompt = self.receive(b"[y/N]")
            self.assertIn(os.fsencode(self.root / "music"), prompt)
            self.assertIn(os.fsencode(database), prompt)
            os.write(self.master, b"\n")
            self.assertNotIn(b"\x1b[?1049h", prompt + self.finish(0))
            self.assertEqual(set(self.root.rglob("*")), before)
            self.assertEqual((database / "data.mdb").read_bytes(), b"")
            self.assertEqual((database / "lock.mdb").read_bytes(), b"occupied")

        def test_creation_prompt_uses_saved_language_without_rewriting_preferences(self) -> None:
            config = self.save_language("de")
            original = config.read_bytes()
            before = set(self.root.rglob("*"))
            self.launch()
            prompt = self.receive(b"[y/N]")
            self.assertIn(b"Musikordner:", prompt)
            os.write(self.master, b"yes please\n")
            self.assertNotIn(b"\x1b[?1049h", prompt + self.finish(0))
            self.assertEqual(set(self.root.rglob("*")), before)
            self.assertEqual(config.read_bytes(), original)

        def assert_incomplete_creation_answer(self, terminal_input: bytes) -> None:
            before = self.prepare_english_diagnostics()
            self.launch()
            prompt = self.receive(b"[y/N]")
            self.assertIn(os.fsencode(self.root / ".aobus/library"), prompt)
            self.assertNotIn(os.fsencode(self.root / "ignored"), prompt)
            os.write(self.master, terminal_input)
            failure = self.finish(1)
            self.assertIn(b"No complete answer was received", failure)
            self.assertNotIn(b"\x1b[?1049h", prompt + failure)
            self.assertEqual(set(self.root.rglob("*")), before)

        def test_eof_during_creation_fails_without_writing(self) -> None:
            self.assert_incomplete_creation_answer(b"\x04")

        def test_yes_without_enter_does_not_confirm_creation_at_eof(self) -> None:
            # In canonical mode the first Ctrl+D delivers the pending bytes; the second signals EOF.
            self.assert_incomplete_creation_answer(b"yes\x04\x04")

        def add_song(self, name: str = "basic_metadata.flac") -> None:
            fixture = runfile(next(label for label in sys.argv if label.endswith(name)))
            shutil.copyfile(fixture, self.root / "song.flac")

        def cli_init(self, music: Path) -> None:
            if music != self.root and (self.root / "tsan.supp").exists():
                shutil.copyfile(self.root / "tsan.supp", music / "tsan.supp")
            subprocess.run([runfile(sys.argv[2]), "-C", ".", "init"], cwd=music, env=self.env, timeout=15, check=True)

        def test_missing_config_value_cannot_open_the_default_library(self) -> None:
            self.cli_init(self.root)
            lock = self.root / ".aobus/library/lock.mdb"
            lock.write_bytes(b"untouched")
            for following in ("--database=store", "--help", "-h", "--version"):
                with self.subTest(following=following):
                    error = self.path_failure("--config", following, status=114)
                    self.assertIn(b"--config", error)
                    self.assertEqual(lock.read_bytes(), b"untouched")

        def cli_scan(self, music: Path) -> None:
            self.cli_init(music)
            subprocess.run([runfile(sys.argv[2]), "-C", ".", "scan"], cwd=music, env=self.env, timeout=15, check=True)

        def open_cover(self, mode: str, **terminal: str) -> bytes:
            self.save_language("en")
            self.add_song("with_cover.flac")
            self.cli_scan(self.root)
            for key in (
                "NO_COLOR",
                "TERM_PROGRAM",
                "KITTY_WINDOW_ID",
                "WEZTERM_EXECUTABLE",
                "VIM_TERMINAL",
                "TMUX",
                "STY",
                "ZELLIJ",
                "SSH_TTY",
                "SSH_CONNECTION",
            ):
                self.env.pop(key, None)
            self.env.update(terminal)
            self.launch(cover_mode=mode)
            output = self.receive(b"Test Title")
            os.write(self.master, b"d")
            return output + self.receive(b"\x1b_G", "▀".encode())

        def quit_tui(self) -> bytes:
            os.write(self.master, b"Q")
            return self.finish(0)

        def assert_one_inline_kitty_image(self, output: bytes) -> None:
            headers = [header.split(b",") for header in re.findall(rb"\x1b_G([^;\x1b]+);", output)]
            images = [header for header in headers if b"a=T" in header]
            self.assertEqual(len(images), 1, headers)
            self.assertIn(b"t=d", images[0])

        def test_auto_sends_inline_kitty_artwork_to_ghostty_over_ssh(self) -> None:
            output = self.open_cover(
                "auto",
                TERM="xterm-ghostty",
                TMUX="",
                SSH_TTY="/dev/pts/1",
                SSH_CONNECTION="192.0.2.1 1234 192.0.2.2 22",
            )
            output += self.quit_tui()
            self.assert_one_inline_kitty_image(output)

        def test_auto_uses_blocks_in_tmux_despite_inherited_kitty_environment(self) -> None:
            output = self.open_cover("auto", TMUX="0", TERM="xterm-kitty", KITTY_WINDOW_ID="1")
            output += self.quit_tui()
            self.assertIn("▀".encode(), output)
            self.assertNotIn(b"\x1b_G", output)

        def test_auto_uses_blocks_in_vim_terminal_despite_inherited_ghostty_term(self) -> None:
            output = self.open_cover("auto", TERM="xterm-ghostty", VIM_TERMINAL="901")
            output += self.quit_tui()
            self.assertIn("▀".encode(), output)
            self.assertNotIn(b"\x1b_G", output)

        def test_forced_kitty_sends_raw_inline_artwork_in_tmux(self) -> None:
            output = self.open_cover("kitty", TMUX="/tmp/tmux,1,0", TERM="tmux-256color")
            output += self.quit_tui()
            self.assert_one_inline_kitty_image(output)
            self.assertNotIn(b"\x1bPtmux;", output)
            self.assertNotIn("▀".encode(), output)

        def test_kitty_repaints_the_same_cover_when_ctrl_z_reopens_the_alternate_screen(self) -> None:
            output = self.open_cover("kitty")
            os.write(self.master, b"D")
            output += self.receive(b"[Ctrl-K]")
            # The new session's orphaned process group ignores SIGTSTP, so FTXUI resumes without a shell.
            os.write(self.master, b"\x1a")
            output += self.receive(b"\x1b[?1049h") + self.quit_tui()
            before, _, resumed = output.rpartition(b"\x1b[?1049h")
            self.assert_one_inline_kitty_image(before)
            self.assert_one_inline_kitty_image(resumed)

        def test_nonempty_no_color_keeps_kitty_artwork_without_terminal_colors(self) -> None:
            self.save_language("en")
            self.add_song("with_cover.flac")
            self.cli_scan(self.root)
            color = rb"\x1b\[(?:\d+;)*(?:3[0-8]|4[0-8]|9[0-7]|10[0-7])(?:[;:][0-9:]*)*m"
            for value in ("", "0"):
                with self.subTest(no_color=value):
                    self.env["NO_COLOR"] = value
                    self.launch(cover_mode="kitty")
                    output = self.receive(b"Test Title")
                    os.write(self.master, b",\t")
                    output += self.receive(b"kitty (--cover-art-mode)")
                    os.write(self.master, b"\x1b")
                    output += self.receive(b"Test Title")
                    os.write(self.master, b"d")
                    output += self.receive(b"\x1b_Ga=T")
                    os.write(self.master, b"Q")
                    output += self.finish(0)
                    # The first Kitty packet contains the PNG header even for multi-packet images.
                    packet = re.search(rb"\x1b_Ga=T,[^;]+;([^\x1b]+)\x1b\\", output)
                    if packet is None:
                        self.fail("Missing first Kitty image packet")
                    png = base64.b64decode(packet[1], validate=True)
                    self.assertEqual(png[12:16], b"IHDR")
                    self.assertEqual(png[25], 4 if value else 6)  # Grayscale with alpha or RGBA.
                    if value:
                        self.assertNotRegex(output, color)
                        self.assertRegex(output, rb"\x1b\[(?:\d+;)*4(?:;\d+)*m")
                    else:
                        self.assertRegex(output, color)

        def test_cli_initializes_library_while_creation_prompt_is_open(self) -> None:
            self.add_song()
            self.launch()
            self.receive(b"[y/N]")
            self.cli_scan(self.root)
            os.write(self.master, b"y\n")
            screen = self.receive(b"Test Title")
            os.write(self.master, b"Q")
            self.assertNotIn(b"[y/N]", screen + self.finish(0))

        def test_eof_during_optional_scan_keeps_keyboard_input_working(self) -> None:
            self.add_song()
            self.launch()
            self.receive(b"[y/N]")
            os.write(self.master, b"y\n")
            self.assertIn(b":scan", self.receive(b"[y/N]"))
            os.write(self.master, b"\x04")
            empty = self.receive(b":scan")
            self.assertIn(b"\x1b[?1049h", empty)
            self.assertNotIn(b"Test Title", empty)
            os.write(self.master, b":scan\r")
            self.receive(b"Test Title")
            os.write(self.master, b"Q")
            self.finish(0)

        def test_controlling_terminal_can_confirm_creation_and_scan(self) -> None:
            self.add_song()
            self.launch(piped=b"no\nno\n")
            self.receive(b"[y/N]")
            os.write(self.master, b"YES\n")
            self.receive(b":scan")
            os.write(self.master, b"Y\n")
            self.receive(b"Test Title")
            os.write(self.master, b"Q")
            self.finish(0)

        def quit_empty_library_without_prompts(self) -> None:
            screen = self.receive(b":scan")
            self.assertIn(b"\x1b[?1049h", screen)
            os.write(self.master, b"Q")
            self.assertNotIn(b"[y/N]", screen + self.finish(0))

        def create_empty_library(self, *args: str) -> None:
            self.launch(*args)
            self.receive(b"[y/N]")
            os.write(self.master, b"y\n")
            self.receive(b"[y/N]")
            os.write(self.master, b"n\n")
            self.quit_empty_library_without_prompts()

        def test_option_names_are_literal_in_explicit_paths(self) -> None:
            self.create_empty_library("--library", "./--config=x", "--database", "--database-notes", "--config=--help")
            self.assertTrue((self.root / "--config=x").is_dir())
            self.assertTrue((self.root / "--database-notes/data.mdb").is_file())
            self.assertTrue((self.root / "--help").is_file())

        def test_short_library_option_keeps_an_attached_equals_sign(self) -> None:
            self.create_empty_library("-l=music")
            self.assertTrue((self.root / "=music").is_dir())

        def test_double_brackets_are_literal_in_path_options(self) -> None:
            self.create_empty_library("--library", "[[aabb]]", "--database", "[[ccdd]]", "--config", "[[eeff]]")
            self.assertTrue((self.root / "[[aabb]]").is_dir())
            self.assertTrue((self.root / "[[ccdd]]/data.mdb").is_file())
            self.assertTrue((self.root / "[[eeff]]").is_file())

        @unittest.skipUnless(sys.platform == "linux", "Linux writer lease and non-UTF-8 path")
        def test_writer_conflict_after_creation_does_not_suggest_a_fresh_database(self) -> None:
            database = self.root / "custom" / os.fsdecode(b"\xff")
            database.mkdir(parents=True)
            with (database / ".aobus-writer.lock").open("xb") as lock:
                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                self.launch("--database", str(database))
                self.receive(b"[y/N]").decode("utf-8")
                os.write(self.master, b"y\n")
                failure = self.finish(1).decode("utf-8")
                self.assertIn("already has a writable process", failure)
                self.assertNotIn("--database", failure)

            self.launch("--database", str(database))
            self.quit_empty_library_without_prompts()

        @unittest.skipUnless(sys.platform == "linux", "Linux file-size fault injection")
        def test_interrupted_initialization_recovers_only_at_the_default_path(self) -> None:
            music = self.root / "Music \u201cfolder\u201d"
            database = music / ".aobus/library"
            database.mkdir(parents=True)
            # The write limit must not prevent LMDB from opening its reader table first.
            with (database / "lock.mdb").open("wb") as lock:
                lock.truncate(65536)
            self.launch("--database", str(database), limit_data=True)
            self.receive(b"[y/N]")
            os.write(self.master, b"y\n")
            failure = self.finish(1)
            self.assertIn(os.fsencode(database), failure)
            self.assertIn(b"--database", failure)
            self.assertGreater((database / "data.mdb").stat().st_size, 0)

            self.launch("--database", str(database))
            custom = self.finish(1)
            self.assertIn(b"--database", custom)
            self.assertNotIn(b"aobus -C", custom)
            self.launch("-l", str(music))
            recovery = self.finish(1)
            self.assertIn(os.fsencode(f'"{music}"'), recovery)
            self.assertIn(b"aobus -C . init", recovery.splitlines())
            self.add_song()
            (self.root / "song.flac").rename(music / "song.flac")
            self.cli_init(music)
            self.launch("-l", str(music))
            self.quit_empty_library_without_prompts()

            tracks = subprocess.run(
                [runfile(sys.argv[2]), "-C", ".", "-Ojson", "track", "show"],
                cwd=music,
                env=self.env,
                capture_output=True,
                timeout=15,
            )
            self.assertEqual(tracks.returncode, 0, tracks.stderr)
            self.assertEqual(tracks.stdout, b"")


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
