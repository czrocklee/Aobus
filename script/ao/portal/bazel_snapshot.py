"""Transfer a native CI lane's Bazel disk cache as a single R2 snapshot."""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import stat
import sys
import tarfile
import tempfile
import time
from collections.abc import Sequence
from compression.zstd import ZstdError
from pathlib import Path

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from ao.portal import r2_snapshot

_ENTRY = re.compile(r"(ac|cas)/([0-9a-f]{2})/\2[0-9a-f]{62}")
_MAX_EXPANDED = 16 * 1024**3
_MAX_ENTRIES = 100_000
_BUILD_RESERVE = 12 * 1024**3


def _key(operation: str) -> str:
    platform = f"{os.environ['RUNNER_OS']}-{os.environ['RUNNER_ARCH']}"
    if platform not in {"Linux-X64", "macOS-X64", "macOS-ARM64", "Windows-X64"}:
        raise ValueError("unsupported snapshot platform")
    event = os.environ["GITHUB_EVENT_NAME"]
    if event == "workflow_dispatch":
        prefix = f"bazel-ci-validation/{int(os.environ['GITHUB_RUN_ID'])}/{int(os.environ['GITHUB_RUN_ATTEMPT'])}"
    elif (event == "push" and os.environ["GITHUB_REF"] == "refs/heads/main") or (
        event == "pull_request" and operation == "restore"
    ):
        prefix = "bazel-snapshots/v1"
    else:
        raise ValueError("this event cannot access the snapshot")
    return f"{prefix}/{platform}.tar.zst"


def _check_limits(count: int, size: int) -> None:
    if count > _MAX_ENTRIES or size > _MAX_EXPANDED:
        raise ValueError("snapshot exceeds the disk cache budget")


def _pack(cache: Path, archive: Path, since_ns: int) -> None:
    total = count = 0
    with tarfile.open(archive, "w:zst", format=tarfile.USTAR_FORMAT) as output:
        for store in ("ac", "cas"):
            root = cache / store
            if root.is_symlink() or root.is_junction():
                raise ValueError("unexpected disk cache link")
            before = count
            for shard in root.iterdir():
                if not re.fullmatch(r"[0-9a-f]{2}", shard.name) or shard.is_symlink() or shard.is_junction():
                    continue
                for path in shard.iterdir():
                    name = path.relative_to(cache).as_posix()
                    info = path.lstat()
                    # Bazel refreshes the mtime on hits. Exclude untouched entries without deleting live server files.
                    if info.st_mtime_ns <= since_ns or not stat.S_ISREG(info.st_mode) or not _ENTRY.fullmatch(name):
                        continue
                    total += info.st_size
                    count += 1
                    _check_limits(count, total)
                    item = tarfile.TarInfo(name)
                    item.size = info.st_size
                    with path.open("rb") as source:
                        output.addfile(item, source)
            if count == before:
                raise ValueError(f"no fresh {store} entries to publish")
    print(f"Packed {count} Bazel cache entries ({total} bytes).")


def _unpack(archive: Path, staging: Path) -> None:
    total = 0
    available = shutil.disk_usage(staging.parent).free - _BUILD_RESERVE
    with tarfile.open(archive, "r:zst") as source:
        for count, member in enumerate(source, 1):
            if not _ENTRY.fullmatch(member.name) or not member.isfile() or member.issparse() or member.size < 0:
                raise ValueError("invalid disk cache entry")
            total += member.size
            _check_limits(count, total)
            if total > available:
                raise OSError("not enough space for the snapshot and a cold build")
            path = staging / member.name
            path.parent.mkdir(parents=True, exist_ok=True)
            stream = source.extractfile(member)
            if stream is None:
                raise ValueError("missing disk cache payload")
            with stream, path.open("xb") as output:
                shutil.copyfileobj(stream, output, 1024**2)
    if not all((staging / store).is_dir() for store in ("ac", "cas")):
        raise ValueError("incomplete disk cache snapshot")


def _transfer(operation: str, credentials: r2_snapshot.Credentials, cache: Path, cutoff: Path) -> tuple[str, int]:
    key = _key(operation)
    if not cache.is_absolute() or cache.is_symlink() or cache.is_junction():
        raise ValueError("expected a dedicated runner-local cache directory")
    cache.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="bazel-snapshot-", dir=cache.parent) as directory:
        archive = Path(directory) / "cache.tar.zst"
        if operation == "restore":
            if r2_snapshot.download(credentials, key, archive) is None:
                return "miss", 0
            staging = Path(directory) / "staging"
            _unpack(archive, staging)
            # Only expose a fully unpacked cache, on the same volume and before the first Bazel invocation.
            if cache.exists():
                cache.rmdir()
            staging.rename(cache)
            return "hit", archive.stat().st_size

        _pack(cache, archive, cutoff.stat().st_mtime_ns)
        digest = r2_snapshot.upload(credentials, key, archive)
        if os.environ["GITHUB_EVENT_NAME"] == "workflow_dispatch":
            archive.unlink()
            if r2_snapshot.download(credentials, key, archive) != digest:
                raise ValueError("snapshot round trip failed")
            _unpack(archive, Path(directory) / "validation")
        return "saved", archive.stat().st_size


def main(argv: Sequence[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("operation", choices=("restore", "save"))
    operation = parser.parse_args(argv).operation
    temp = Path(os.environ["RUNNER_TEMP"])
    state = temp / "bazel-snapshot"
    state.mkdir(parents=True, exist_ok=True)
    started = time.monotonic()
    status = "skipped"
    size: int | None = 0
    try:
        credentials = r2_snapshot.credentials_from_env()
        if credentials is not None:
            cache = Path(os.environ["AOBUS_BAZEL_DISK_CACHE"])
            status, size = _transfer(operation, credentials, cache, temp / "bazel-snapshot-cutoff")
        elif os.environ["GITHUB_EVENT_NAME"] == "workflow_dispatch":
            raise ValueError("manual validation requires R2 credentials")
        elif operation == "save":
            print("::warning::Skipping Bazel snapshot publication: missing R2 writer credentials.", file=sys.stderr)
    except (OSError, ValueError, tarfile.TarError, EOFError, ZstdError) as error:
        print(f"::warning::Bazel snapshot {operation} failed: {error}", file=sys.stderr)
        status, size = "failed", None
    seconds = round(time.monotonic() - started, 2)
    print(f"Bazel snapshot {operation}: {status} ({size if size is not None else 'unknown'} bytes, {seconds}s)")
    report = {"schemaVersion": 1, "status": status, "bytes": size, "seconds": seconds}
    (state / f"{operation}.json").write_text(json.dumps(report) + "\n", encoding="utf-8")
    return int(status == "failed")


if __name__ == "__main__":
    sys.exit(main())
