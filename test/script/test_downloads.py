"""Bounded download and streamed digest contracts for pinned portal artifacts."""

from __future__ import annotations

import hashlib
import io
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from ao.portal import downloads


class DownloadTest(unittest.TestCase):
    def setUp(self) -> None:
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)

    def test_a_download_is_bounded_by_a_socket_timeout_and_streams_to_the_destination(self) -> None:
        url = "https://example.invalid/artifact.tar.zst"
        payload = b"pinned artifact" * 4096
        response = io.BytesIO(payload)

        def served(requested: str, *, timeout: int) -> io.BytesIO:
            self.assertEqual(requested, url)
            self.assertEqual(timeout, 60)
            self.assertEqual(timeout, downloads.DOWNLOAD_TIMEOUT_SECONDS)
            return response

        destination = self.root / "staged"
        with mock.patch.object(downloads.urllib.request, "urlopen", side_effect=served):
            downloads.download(url, destination)
        self.assertTrue(response.closed)
        self.assertEqual(destination.read_bytes(), payload)

    def test_file_sha256_matches_the_whole_file_digest(self) -> None:
        path = self.root / "artifact"
        payload = bytes(range(256)) * 1024
        path.write_bytes(payload)
        self.assertEqual(downloads.file_sha256(path), hashlib.sha256(payload).hexdigest())


if __name__ == "__main__":
    unittest.main()
