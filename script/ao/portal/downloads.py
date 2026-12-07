"""Bounded downloads and streamed digests for pinned portal artifacts."""

from __future__ import annotations

import hashlib
import shutil
import urllib.request
from pathlib import Path

# Bounds each socket operation, not the whole transfer.
DOWNLOAD_TIMEOUT_SECONDS = 60


def file_sha256(path: Path) -> str:
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def download(url: str, destination: Path) -> None:
    with (
        urllib.request.urlopen(url, timeout=DOWNLOAD_TIMEOUT_SECONDS) as source,
        destination.open("wb") as target,
    ):
        shutil.copyfileobj(source, target)
