"""Offline contracts for single-object R2 snapshot transfers."""

import json
import os
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from ao.portal import r2_snapshot

_HOST = "private-account.r2.cloudflarestorage.com"
_CREDENTIALS = r2_snapshot.Credentials(_HOST, "private-id", "private-key")
_KEY = "snapshots/runner.tar.zst"
_URI = "s3://aobus-bazel-cache/snapshots/runner.tar.zst"
_ABC_SHA256 = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
_MISSING = b'{"Code": "404", "Message": "Not Found"}'


def _head(size: int = 3, digest: str = _ABC_SHA256) -> subprocess.CompletedProcess[bytes]:
    output = json.dumps({"ContentLength": size, "Metadata": {"sha256": digest}}).encode()
    return subprocess.CompletedProcess("aws", 0, output, b"")


class R2SnapshotTest(unittest.TestCase):
    def setUp(self) -> None:
        self.path = Path(self.enterContext(tempfile.TemporaryDirectory())) / "temporary snapshot.tar.zst"
        self.run = self.enterContext(mock.patch.object(subprocess, "run"))

    def test_upload_publishes_one_object_with_digest_and_isolated_step_credentials(self) -> None:
        self.path.write_bytes(b"abc")
        self.run.return_value = subprocess.CompletedProcess("aws", 0, b"", b"")
        inherited = {
            "PATH": "runner-tools",
            "SYSTEMROOT": "runner-system",
            "AWS_PROFILE": "unrelated",
            "AWS_SESSION_TOKEN": "unrelated",
            "AWS_ENDPOINT_URL": "https://wrong.invalid",
            "AWS_IGNORE_CONFIGURED_ENDPOINT_URLS": "true",
            "AWS_CONFIG_FILE": "unrelated",
            "AWS_SHARED_CREDENTIALS_FILE": "unrelated",
        }
        with mock.patch.dict(os.environ, inherited, clear=True):
            self.assertEqual(r2_snapshot.upload(_CREDENTIALS, _KEY, self.path), _ABC_SHA256)

        self.run.assert_called_once()
        command = self.run.call_args.args[0]
        self.assertEqual(command[:5], ["aws", "s3", "cp", str(self.path), _URI])
        self.assertEqual(command[command.index("--metadata") + 1], f"sha256={_ABC_SHA256}")
        self.assertNotIn("private-", " ".join(command))
        options = self.run.call_args.kwargs
        self.assertGreater(options["timeout"], 0)
        self.assertTrue(options["capture_output"])
        env = options["env"]
        self.assertEqual(env["PATH"], "runner-tools")
        self.assertEqual(env["SYSTEMROOT"], "runner-system")
        self.assertEqual(env["AWS_ENDPOINT_URL_S3"], f"https://{_HOST}")
        self.assertEqual(env["AWS_DEFAULT_REGION"], "auto")
        self.assertEqual(env["AWS_ACCESS_KEY_ID"], "private-id")
        self.assertEqual(env["AWS_SECRET_ACCESS_KEY"], "private-key")
        self.assertEqual(env["AWS_CONFIG_FILE"], os.devnull)
        self.assertEqual(env["AWS_SHARED_CREDENTIALS_FILE"], os.devnull)
        self.assertEqual(env["AWS_REQUEST_CHECKSUM_CALCULATION"], "WHEN_REQUIRED")
        self.assertEqual(env["AWS_RESPONSE_CHECKSUM_VALIDATION"], "WHEN_REQUIRED")
        for key in ("AWS_PROFILE", "AWS_SESSION_TOKEN", "AWS_ENDPOINT_URL", "AWS_IGNORE_CONFIGURED_ENDPOINT_URLS"):
            self.assertNotIn(key, env)

    def test_download_heads_and_copies_the_same_object_to_the_temporary_file(self) -> None:
        credentials = r2_snapshot.Credentials(f"https://{_HOST}/", "private-id", "private-key")

        def aws(command, **options):
            self.assertNotIn("private-", " ".join(command))
            self.assertEqual(options["env"]["AWS_ENDPOINT_URL_S3"], f"https://{_HOST}")
            self.assertGreater(options["timeout"], 0)
            if command[:3] == ["aws", "s3api", "head-object"]:
                self.assertEqual(command[command.index("--bucket") + 1], "aobus-bazel-cache")
                self.assertEqual(command[command.index("--key") + 1], _KEY)
                self.assertEqual(command[command.index("--cli-error-format") + 1], "json")
                return _head()
            self.assertEqual(command[:5], ["aws", "s3", "cp", _URI, str(self.path)])
            Path(command[4]).write_bytes(b"abc")
            return subprocess.CompletedProcess(command, 0, b"", b"")

        self.run.side_effect = aws
        self.assertEqual(r2_snapshot.download(credentials, _KEY, self.path), _ABC_SHA256)
        self.assertEqual(self.path.read_bytes(), b"abc")
        self.assertEqual(self.run.call_count, 2)

    def test_missing_object_skips_copy(self) -> None:
        self.run.return_value = subprocess.CompletedProcess("aws", 254, b"", _MISSING)
        self.assertIsNone(r2_snapshot.download(_CREDENTIALS, _KEY, self.path))
        self.run.assert_called_once()
        self.assertFalse(self.path.exists())

    def test_invalid_metadata_and_oversized_objects_are_rejected_before_copy(self) -> None:
        for head in (
            subprocess.CompletedProcess("aws", 0, b"not json", b""),
            subprocess.CompletedProcess("aws", 0, b'{"ContentLength":3,"Metadata":{}}', b""),
            _head(digest="z" * 64),
            _head(size=-1),
            _head(size=4 * 1024**3 + 1),
        ):
            with self.subTest(head=head):
                self.run.reset_mock()
                self.run.return_value = head
                with self.assertRaises(ValueError):
                    r2_snapshot.download(_CREDENTIALS, _KEY, self.path)
                self.run.assert_called_once()

    def test_successful_copy_must_match_both_size_and_sha256(self) -> None:
        for size, data in ((4, b"abc"), (3, b"abd")):
            with self.subTest(size=size, data=data):
                self.path.write_bytes(data)
                self.run.side_effect = [_head(size), subprocess.CompletedProcess("aws", 0, b"", b"")]
                with self.assertRaises(ValueError):
                    r2_snapshot.download(_CREDENTIALS, _KEY, self.path)

    def test_failed_head_and_copy_are_not_misses_and_never_echo_cli_output(self) -> None:
        denied = subprocess.CompletedProcess("aws", 254, b"private-id", b'{"Code":"403","Message":"private-key: 404"}')
        failed_copy = subprocess.CompletedProcess("aws", 254, b"", _MISSING)
        timeout = subprocess.TimeoutExpired("aws", 60, stderr=b"private-key")
        self.path.write_bytes(b"abc")
        for results in ([denied], [_head(), failed_copy], [timeout], [OSError("private-key")]):
            with self.subTest(results=results):
                self.run.side_effect = results
                with self.assertRaises(OSError) as raised:
                    r2_snapshot.download(_CREDENTIALS, _KEY, self.path)
                self.assertNotIn("private-", str(raised.exception))

    def test_failed_upload_is_not_a_publication(self) -> None:
        self.path.write_bytes(b"abc")
        self.run.return_value = subprocess.CompletedProcess("aws", 1, b"", b"private-key")
        with self.assertRaises(OSError) as raised:
            r2_snapshot.upload(_CREDENTIALS, _KEY, self.path)
        self.assertNotIn("private-", str(raised.exception))

    def test_non_origins_are_rejected_without_disclosing_endpoint(self) -> None:
        for endpoint in (f"http://{_HOST}", f"https://user@{_HOST}", f"{_HOST}/bucket", f"{_HOST}:private-port"):
            with self.subTest(endpoint=endpoint), self.assertRaises(ValueError) as raised:
                r2_snapshot.download(r2_snapshot.Credentials(endpoint, "id", "key"), _KEY, self.path)
            self.assertNotIn("private-", str(raised.exception))
        self.run.assert_not_called()


if __name__ == "__main__":
    unittest.main()
