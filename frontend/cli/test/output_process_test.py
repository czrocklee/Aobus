"""Exercise CLI delivery failures that require real process descriptors and signals."""

import json
import os
import subprocess
import sys
import tempfile
import unittest
from collections.abc import Callable
from functools import partial
from pathlib import Path

from python.runfiles import runfiles

if os.name == "posix":
    import resource


class OutputProcessTest(unittest.TestCase):
    def setUp(self) -> None:
        resolver = runfiles.Create()
        assert resolver is not None
        binary = resolver.Rlocation(sys.argv[1])
        assert binary is not None
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory(dir=os.environ["TEST_TMPDIR"]))).resolve()
        cache = str(self.root / "cache")
        self.env = dict(os.environ, XDG_CACHE_HOME=cache, LOCALAPPDATA=cache)
        self.command = [binary, "-C", str(self.root), "-Ojson"]
        self.cli("init").check_returncode()

    def cli(
        self,
        *args: str,
        stdout: int = subprocess.PIPE,
        stderr: int = subprocess.PIPE,
        before_exec: Callable[[], None] | None = None,
    ) -> subprocess.CompletedProcess[bytes]:
        return subprocess.run(
            [*self.command, *args],
            stdout=stdout,
            stderr=stderr,
            env=self.env,
            preexec_fn=before_exec,
            timeout=10,
        )

    def assert_committed(self, result: subprocess.CompletedProcess[bytes]) -> None:
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertIn(b"committed through revision 1", result.stderr)
        stored = self.cli("list", "show")
        stored.check_returncode()
        self.assertEqual([row["name"] for row in json.loads(stored.stdout)["lists"]], ["Recorded"])

    def test_broken_pipe_after_commit(self) -> None:
        reader, writer = os.pipe()
        os.close(reader)
        with os.fdopen(writer, "wb") as pipe:
            self.assert_committed(self.cli("list", "create", "--name", "Recorded", stdout=pipe.fileno()))

    @unittest.skipUnless(os.name == "posix", "POSIX file size limit")
    def test_stdout_file_limit_after_commit(self) -> None:
        # Only stdout starts at the limit. The database must still be able to grow.
        limit = 16 * 1024 * 1024
        with (self.root / "receipt").open("wb") as receipt:
            receipt.seek(limit)
            result = self.cli(
                "list",
                "create",
                "--name",
                "Recorded",
                stdout=receipt.fileno(),
                before_exec=lambda: resource.setrlimit(resource.RLIMIT_FSIZE, (limit, limit)),
            )
        self.assert_committed(result)

    def legacy_backup(self) -> Path:
        backup = self.root / "legacy.yaml"
        # Span a stdio buffer so a misplaced diagnostic can split a record, not just precede it.
        backup.write_bytes(
            b"version: 1\nexport-mode: full\nlibrary:\n  resources: []\n  lists: []\n  tracks:\n"
            b"    - uri: first.flac\n      title: " + b"x" * 5500 + b'\n    - uri: "bad-\xff.flac"\n'
        )
        return backup

    @unittest.skipUnless(sys.platform == "linux", "legacy backup with a non-UTF-8 URI")
    def test_legacy_restore_warns_that_tracks_cannot_be_reexported(self) -> None:
        backup = self.legacy_backup()
        for phase in ("--dry-run", "--confirm-destructive-restore"):
            result = self.cli("lib", "import", str(backup), "--mode", "restore", phase)
            result.check_returncode()
            self.assertEqual(json.loads(result.stdout)["tracksCreated"], 2)
            self.assertIn(b"non-UTF-8", result.stderr)
            self.assertIn(b"export", result.stderr)
            self.assertNotIn(b"\xff", result.stderr)

        original = backup.read_bytes()
        export = self.cli("lib", "export", str(backup))
        self.assertEqual(export.returncode, 1)
        self.assertIn(b"Track 2", export.stderr)
        self.assertIn(rb"bad-\x{ff}.flac", export.stderr)
        self.assertEqual(backup.read_bytes(), original)

    @unittest.skipUnless(sys.platform == "linux", "legacy backup with a non-UTF-8 URI")
    def test_list_only_import_warns_only_for_resolved_non_utf8_order_entries(self) -> None:
        order = self.root / "order.yaml"
        order.write_bytes(
            b"version: 1\nexport-mode: list-only\nlibrary:\n  lists:\n    - id: 1\n      name: Ranked\n"
            b'      order:\n        - uri: "bad-\xff.flac"\n        - uri: first.flac\n'
        )
        command = ("lib", "import", str(order), "--mode", "restore")
        dangling = self.cli(*command, "--dry-run")
        dangling.check_returncode()
        self.assertEqual(json.loads(dangling.stdout)["danglingReferencesIgnored"], 2)
        self.assertNotIn(b"non-UTF-8", dangling.stderr)

        self.cli("lib", "import", str(self.legacy_backup())).check_returncode()
        for phase in ("--dry-run", "--confirm-destructive-restore"):
            result = self.cli(*command, phase)
            result.check_returncode()
            self.assertEqual(json.loads(result.stdout)["danglingReferencesIgnored"], 0)
            self.assertIn(b"non-UTF-8", result.stderr)
            self.assertIn(b"export", result.stderr)

        export = self.cli("lib", "export", str(self.root / "new.yaml"), "--mode", "list-only")
        self.assertEqual(export.returncode, 1)
        self.assertIn(rb"bad-\x{ff}.flac", export.stderr)

    @unittest.skipUnless(sys.platform == "linux", "non-UTF-8 file name")
    def test_encoding_failure_flushes_json_lines_before_diagnostics(self) -> None:
        self.cli(
            "lib", "import", str(self.legacy_backup()), "--mode", "restore", "--confirm-destructive-restore"
        ).check_returncode()
        separate = self.cli("track", "show")
        self.assertEqual(separate.returncode, 1)
        self.assertIn(b"cannot encode", separate.stderr)
        self.assertNotIn(b"failed to write stdout", separate.stderr)
        record = json.loads(separate.stdout)
        self.assertEqual(record["uri"], "first.flac")
        self.assertEqual(record["title"], "x" * 5500)
        self.assertTrue(separate.stdout.endswith(b"\n"))
        self.assertIn(rb"bad-\x{ff}.flac", separate.stderr)
        combined = self.cli("track", "show", stderr=subprocess.STDOUT)
        self.assertEqual(combined.returncode, 1)
        self.assertEqual(combined.stdout, separate.stdout + separate.stderr)

    @unittest.skipUnless(sys.platform == "linux", "non-UTF-8 file name")
    def test_unencodable_receipts_do_not_undo_export_or_restore(self) -> None:
        backup = str(self.root / os.fsdecode(b"bad-\xff.yaml"))
        export = self.cli("lib", "export", backup)
        self.assertEqual(export.returncode, 1, export.stderr)
        self.assertIn(b"UTF-8", export.stderr)
        self.assertIn(rb"bad-\x{ff}.yaml", export.stderr)
        self.assertEqual(export.stdout, b"")
        self.cli("list", "create", "--name", "Temporary").check_returncode()
        restore = self.cli("lib", "import", backup, "--mode", "restore", "--confirm-destructive-restore")
        self.assertEqual(restore.returncode, 2, restore.stderr)
        self.assertIn(b"UTF-8", restore.stderr)
        self.assertIn(b"committed through revision 2", restore.stderr)
        self.assertNotIn(b"warning:", restore.stderr)
        self.assertEqual(restore.stdout, b"")
        stored = self.cli("list", "show")
        stored.check_returncode()
        self.assertEqual(json.loads(stored.stdout)["lists"], [])

    @unittest.skipUnless(os.name == "posix", "POSIX descriptor inheritance")
    def test_closed_stdout_distinguishes_output_from_empty_results(self) -> None:
        result = self.cli("lib", "show", before_exec=lambda: os.close(1))
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn(b"stdout", result.stderr)
        self.assert_committed(self.cli("list", "create", "--name", "Recorded", before_exec=lambda: os.close(1)))
        self.cli("track", "show", before_exec=lambda: os.close(1)).check_returncode()

    @unittest.skipUnless(os.name == "posix", "POSIX descriptor inheritance")
    def test_empty_query_succeeds_with_closed_stdin_and_stdout(self) -> None:
        result = self.cli("track", "show", before_exec=lambda: os.closerange(0, 2))
        self.assertEqual(result.returncode, 0, result.stderr)

    @unittest.skipUnless(os.name == "posix", "POSIX descriptor inheritance")
    def test_closed_descriptors_cannot_write_into_the_library_lock(self) -> None:
        lock = self.root / ".aobus" / "library" / ".aobus-open.lock"
        (self.root / "bad.flac").write_bytes(b"not FLAC")
        # The apply diagnostic on stderr flushes the stdout plan while the library is still open.
        for fd in (1, 2):
            with self.subTest(fd=fd):
                before = lock.read_bytes()
                result = self.cli("scan", before_exec=partial(os.close, fd))
                self.assertEqual(lock.read_bytes(), before)
                self.assertEqual(result.returncode, 1)
                if fd == 1:
                    self.assertIn(b"scan apply failed", result.stderr)
                    self.assertIn(b"stdout", result.stderr)
                else:
                    self.assertEqual(json.loads(result.stdout)["new"], 1)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
