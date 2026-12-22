"""Exercise the CI snapshot lifecycle with real archives and no network."""

import io
import json
import os
import tarfile
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from ao.portal import bazel_snapshot, r2_snapshot

_KEY = "bazel-snapshots/v1/Windows-X64.tar.zst"
_AC = "ac/aa/" + "a" * 64
_CAS = "cas/bb/" + "b" * 64
_OLD = "cas/cc/" + "c" * 64


class SnapshotTest(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.cache = self.root / "disk cache"
        self.state = self.root / "bazel-snapshot"
        self.cutoff = self.root / "bazel-snapshot-cutoff"
        self.enterContext(
            mock.patch.dict(
                os.environ,
                {
                    "RUNNER_TEMP": str(self.root),
                    "RUNNER_OS": "Windows",
                    "RUNNER_ARCH": "X64",
                    "AOBUS_BAZEL_DISK_CACHE": str(self.cache),
                    "GITHUB_EVENT_NAME": "push",
                    "GITHUB_REF": "refs/heads/main",
                    "R2_ENDPOINT": "https://example.invalid",
                    "R2_ACCESS_KEY_ID": "id",
                    "R2_SECRET_ACCESS_KEY": "secret",
                },
            )
        )
        self.disk = self.enterContext(mock.patch.object(bazel_snapshot.shutil, "disk_usage"))
        self.disk.return_value.free = 64 * 1024**3
        self.objects = {}
        self.download = self.enterContext(mock.patch.object(r2_snapshot, "download", side_effect=self._download))
        self.upload = self.enterContext(mock.patch.object(r2_snapshot, "upload", side_effect=self._upload))

    def _report(self, operation):
        return json.loads((self.state / f"{operation}.json").read_text(encoding="utf-8"))

    def _upload(self, _, key, path):
        self.objects[key] = path.read_bytes()
        return "digest"

    def _download(self, _, key, path):
        if key not in self.objects:
            return None
        path.write_bytes(self.objects[key])
        return "digest"

    def _populate(self):
        self.cutoff.touch()
        for name in (_AC, _CAS, _OLD, "tmp/incomplete", "gc/lock", "ac/aa/not-an-entry"):
            path = self.cache / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(name.encode())
        # Exercise the exact marker boundary without depending on filesystem clock resolution.
        os.utime(self.cutoff, (100, 100))
        os.utime(self.cache / _OLD, (100, 100))

    def test_main_packs_only_used_ac_and_cas_then_pr_restores_them(self):
        self.assertEqual(bazel_snapshot.main(["restore"]), 0)
        self.assertEqual(self._report("restore")["status"], "miss")
        self._populate()
        self.assertEqual(bazel_snapshot.main(["save"]), 0)
        self.assertEqual(self._report("save")["bytes"], len(self.objects[_KEY]))
        self.assertTrue((self.cache / _OLD).exists())
        self.cache.rename(self.root / "previous")
        os.environ.update(GITHUB_EVENT_NAME="pull_request", GITHUB_REF="refs/pull/42/merge")
        self.assertEqual(bazel_snapshot.main(["restore"]), 0)
        self.assertEqual(self._report("restore")["status"], "hit")
        self.assertEqual(
            {p.relative_to(self.cache).as_posix(): p.read_bytes() for p in self.cache.rglob("*") if p.is_file()},
            {_AC: _AC.encode(), _CAS: _CAS.encode()},
        )
        self.assertNotEqual(bazel_snapshot.main(["save"]), 0)
        self.upload.assert_called_once_with(
            r2_snapshot.Credentials("https://example.invalid", "id", "secret"), _KEY, mock.ANY
        )

    def test_platform_keys_do_not_collide(self):
        for platform, arch in (("Linux", "X64"), ("macOS", "ARM64"), ("macOS", "X64"), ("Windows", "X64")):
            os.environ.update(RUNNER_OS=platform, RUNNER_ARCH=arch)
            self.assertEqual(bazel_snapshot.main(["restore"]), 0)
        self.assertEqual(len({call.args[1] for call in self.download.call_args_list}), 4)

    def test_restore_leaves_space_for_a_cold_build(self):
        self.assertEqual(bazel_snapshot.main(["restore"]), 0)
        self._populate()
        self.assertEqual(bazel_snapshot.main(["save"]), 0)
        self.cache.rename(self.root / "previous")
        self.disk.return_value.free = bazel_snapshot._BUILD_RESERVE + len(_AC)
        self.assertNotEqual(bazel_snapshot.main(["restore"]), 0)
        self.assertIsNone(self._report("restore")["bytes"])
        self.assertFalse(self.cache.exists())

    def test_invalid_members_after_valid_entries_never_install_a_partial_cache(self):
        for name, kind in (
            ("../escape", tarfile.REGTYPE),
            ("cas/ab/" + "f" * 64, tarfile.REGTYPE),
            (_OLD, tarfile.SYMTYPE),
            (_OLD, tarfile.LNKTYPE),
            (_CAS, tarfile.REGTYPE),
        ):
            with self.subTest(name=name, kind=kind):
                data = io.BytesIO()
                with tarfile.open(fileobj=data, mode="w:zst") as archive:
                    for entry in (_AC, _CAS):
                        archive.addfile(tarfile.TarInfo(entry))
                    invalid = tarfile.TarInfo(name)
                    invalid.type = kind
                    invalid.linkname = "../escape"
                    archive.addfile(invalid)
                self.objects[_KEY] = data.getvalue()
                self.assertNotEqual(bazel_snapshot.main(["restore"]), 0)
                self.assertEqual(self._report("restore")["status"], "failed")
                self.assertEqual(list(self.root.iterdir()), [self.state])

    def test_damaged_and_oversized_snapshots_leave_the_cache_cold(self):
        data = io.BytesIO()
        with tarfile.open(fileobj=data, mode="w:zst") as archive:
            for name in (_AC, _CAS):
                info = tarfile.TarInfo(name)
                info.size = 3
                archive.addfile(info, io.BytesIO(b"abc"))
        with mock.patch.object(bazel_snapshot, "_MAX_EXPANDED", 5):
            for content in (b"not zstd", data.getvalue()):
                self.objects[_KEY] = content
                self.assertNotEqual(bazel_snapshot.main(["restore"]), 0)
                self.assertFalse(self.cache.exists())

    def test_cold_build_after_interrupted_restore_can_publish_without_a_receipt(self):
        self._populate()
        self.assertEqual(bazel_snapshot.main(["save"]), 0)
        self.assertIn(_KEY, self.objects)
        self.assertFalse((self.state / "restore.json").exists())

    def test_missing_cutoff_or_empty_store_cannot_replace_the_snapshot(self):
        self.assertEqual(bazel_snapshot.main(["restore"]), 0)
        self._populate()
        self.cutoff.unlink()
        self.assertNotEqual(bazel_snapshot.main(["save"]), 0)
        self._populate()
        (self.cache / _CAS).unlink()
        self.assertNotEqual(bazel_snapshot.main(["save"]), 0)
        self.upload.assert_not_called()

    def test_secretless_runs_skip_transport_but_requested_validation_requires_it(self):
        for name in ("R2_ENDPOINT", "R2_ACCESS_KEY_ID", "R2_SECRET_ACCESS_KEY"):
            with self.subTest(missing=name), mock.patch.dict(os.environ, {name: " "}):
                self.assertEqual(bazel_snapshot.main(["restore"]), 0)
                self.assertEqual(self._report("restore")["status"], "skipped")
        os.environ.pop("R2_ACCESS_KEY_ID")
        self.assertEqual(bazel_snapshot.main(["save"]), 0)
        self.assertEqual(self._report("save")["status"], "skipped")
        self.upload.assert_not_called()
        os.environ["GITHUB_EVENT_NAME"] = "workflow_dispatch"
        self.assertNotEqual(bazel_snapshot.main(["restore"]), 0)
        self.download.assert_not_called()

    def test_manual_dispatch_fails_when_the_read_back_archive_cannot_be_unpacked(self):
        os.environ.update(GITHUB_EVENT_NAME="workflow_dispatch", GITHUB_RUN_ID="42", GITHUB_RUN_ATTEMPT="2")
        self._populate()
        self.disk.return_value.free = 0
        self.assertNotEqual(bazel_snapshot.main(["save"]), 0)
        key = "bazel-ci-validation/42/2/Windows-X64.tar.zst"
        self.assertIn(key, self.objects)
        self.download.assert_called_once_with(mock.ANY, key, mock.ANY)
        self.assertEqual(self._report("save")["status"], "failed")

    def test_manual_dispatch_checks_the_uploaded_bytes_only_in_its_own_namespace(self):
        os.environ.update(GITHUB_EVENT_NAME="workflow_dispatch", GITHUB_RUN_ID="42", GITHUB_RUN_ATTEMPT="2")
        self.assertEqual(bazel_snapshot.main(["restore"]), 0)
        self._populate()
        self.assertEqual(bazel_snapshot.main(["save"]), 0)
        self.assertEqual(list(self.objects), ["bazel-ci-validation/42/2/Windows-X64.tar.zst"])
        self.upload.side_effect = None
        self.upload.return_value = "different-digest"
        self.assertNotEqual(bazel_snapshot.main(["save"]), 0)
        self.assertEqual(self._report("save")["status"], "failed")
        self.assertIsNone(self._report("save")["bytes"])


if __name__ == "__main__":
    unittest.main()
