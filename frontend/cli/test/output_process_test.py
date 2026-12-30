"""Exercise CLI JSON receipts and failures involving process descriptors, locks and signals."""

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
    import fcntl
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
        self.binary = binary
        self.cli("init").check_returncode()

    def cli(
        self,
        *args: str,
        root: Path | None = None,
        output: str = "json",
        stdout: int = subprocess.PIPE,
        stderr: int = subprocess.PIPE,
        before_exec: Callable[[], None] | None = None,
    ) -> subprocess.CompletedProcess[bytes]:
        return subprocess.run(
            [self.binary, "-C", str(root or self.root), f"-O{output}", *args],
            stdout=stdout,
            stderr=stderr,
            env=self.env,
            preexec_fn=before_exec,
            timeout=10,
        )

    def assert_committed(self, result: subprocess.CompletedProcess[bytes], *, root: Path | None = None) -> None:
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertIn(b"committed through revision 1", result.stderr)
        stored = self.cli("list", "show", root=root)
        stored.check_returncode()
        self.assertEqual([row["name"] for row in json.loads(stored.stdout)["lists"]], ["Recorded"])

    def test_broken_pipe_distinguishes_initialization_from_a_committed_edit(self) -> None:
        root = self.root / "new"
        reader, writer = os.pipe()
        os.close(reader)
        with os.fdopen(writer, "wb") as pipe:
            result = self.cli("init", root=root, stdout=pipe.fileno())
            self.assertEqual(result.returncode, 1, result.stderr)
            self.assertIn(b"stdout", result.stderr)
            self.assertNotIn(b"committed", result.stderr)
            edit = self.cli("list", "create", "--name", "Recorded", root=root, stdout=pipe.fileno())
            self.assert_committed(edit, root=root)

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

    def test_init_json_receipts_for_a_missing_root(self) -> None:
        root = self.root / "new music"

        def check(status: str, *, dry_run: bool) -> None:
            result = self.cli("init", "--dry-run", root=root) if dry_run else self.cli("init", root=root)
            result.check_returncode()
            self.assertEqual(result.stderr, b"")
            receipt = json.loads(result.stdout)
            self.assertEqual(receipt, {"action": "init", "dryRun": dry_run, "status": status})
            self.assertIs(receipt["dryRun"], dry_run)

        check("would-initialize", dry_run=True)
        self.assertFalse(root.exists())
        check("initialized", dry_run=False)
        check("already-initialized", dry_run=True)
        check("already-initialized", dry_run=False)
        self.cli("lib", "show", root=root).check_returncode()

    def test_lib_show_reports_the_selected_database_in_json(self) -> None:
        database = self.root / "音楽 庫"
        self.cli("--database", str(database), "init").check_returncode()
        result = self.cli(f"--database={database}", "lib", "show")
        result.check_returncode()
        info = json.loads(result.stdout)
        self.assertEqual(Path(info["databasePath"]), database)
        self.assertEqual(Path(info["musicRoot"]), self.root)
        self.assertEqual(info["libraryRevision"], 0)

    @unittest.skipUnless(sys.platform == "linux", "non-UTF-8 database path")
    def test_non_utf8_database_path_is_escaped_in_plain_output_and_rejected_in_json(self) -> None:
        database = str(self.root / os.fsdecode(b"db-\xff"))
        self.cli("--database", database, "init").check_returncode()
        result = self.cli("--database", database, "lib", "show")
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(result.stdout, b"")
        self.assertIn(b"UTF-8", result.stderr)
        plain = self.cli("--database", database, "lib", "show", output="plain")
        plain.check_returncode()
        self.assertIn(rb"db-\x{ff}", plain.stdout)
        self.assertNotIn(b"\xff", plain.stdout)
        self.cli("--database", database, "lib", "dump", "--meta").check_returncode()

    @unittest.skipUnless(os.name == "posix", "POSIX file locks")
    def test_init_respects_a_writer_even_before_schema_creation(self) -> None:
        root = self.root / "new"
        database = root / ".aobus" / "library"
        database.mkdir(parents=True)
        with (database / ".aobus-writer.lock").open("wb") as writer:
            fcntl.flock(writer, fcntl.LOCK_EX | fcntl.LOCK_NB)
            for args in (("init", "--dry-run"), ("init",)):
                with self.subTest(args=args):
                    result = self.cli(*args, root=root)
                    self.assertEqual(result.returncode, 1, result.stderr)
                    self.assertIn(b"already has a writable process", result.stderr)
                    self.assertEqual(result.stdout, b"")
                    self.assertFalse((database / "data.mdb").exists())
        retry = self.cli("init", root=root)
        retry.check_returncode()
        self.assertEqual(json.loads(retry.stdout), {"action": "init", "dryRun": False, "status": "initialized"})

    @unittest.skipUnless(os.name == "posix", "POSIX file locks")
    def test_replacement_does_not_trigger_missing_library_advice(self) -> None:
        database = self.root / ".aobus" / "library"
        data = database / "data.mdb"
        with (database / ".aobus-open.lock").open("rb") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            saved = data.rename(self.root / "saved.mdb")
            for args in (("init", "--dry-run"), ("init",), ("scan", "--dry-run")):
                with self.subTest(args=args):
                    result = self.cli(*args)
                    self.assertEqual(result.returncode, 1, result.stderr)
                    self.assertIn(b"being upgraded or rolled back", result.stderr)
                    self.assertNotIn(b"aobus -C . init", result.stderr)
                    self.assertEqual(result.stdout, b"")
                    self.assertFalse(data.exists())
            saved.rename(data)
        preview = self.cli("init", "--dry-run")
        preview.check_returncode()
        self.assertEqual(
            json.loads(preview.stdout), {"action": "init", "dryRun": True, "status": "already-initialized"}
        )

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
