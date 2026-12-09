"""Read the pinned macOS LLVM toolchain contract.

The provisioner, the launcher bootstrap and the Bazel environment admission all
evaluate one lock, cache precedence and completion marker here. The bootstrap
runs this module as a script before the portal package is importable, so it
imports only the standard library.
"""

from __future__ import annotations

import json
import os
import sys
from collections.abc import Mapping, Sequence
from pathlib import Path
from typing import NamedTuple

LOCK = Path(__file__).resolve().parents[1] / "macos-toolchain.json"
MARKER = ".aobus-llvm-sdk-complete"


class MacosLlvmToolchainError(ValueError):
    """The lock or a selected toolchain root does not satisfy the pinned contract."""


class Manifest(NamedTuple):
    version: str
    architecture: str
    archive_url: str
    archive_sha256: str
    # The listed files plus the Clang resource include of the pinned major.
    required_files: tuple[str, ...]


def archive_name(version: str, architecture: str) -> str:
    return f"llvm-{version}-{architecture}-apple-darwin"


def read_manifest(path: Path, architecture: str) -> Manifest:
    llvm = json.loads(path.read_text(encoding="utf-8"))["llvm"]
    pins = llvm["archiveSha256"]
    if architecture not in pins:
        raise MacosLlvmToolchainError(f"no pinned macOS LLVM toolchain archive for {architecture!r}")
    version = llvm["version"]
    return Manifest(
        version,
        architecture,
        f"{llvm['releaseUrl']}/{archive_name(version, architecture)}.tar.xz",
        pins[architecture],
        (*llvm["requiredFiles"], f"lib/clang/{version.split('.', 1)[0]}/include/stddef.h"),
    )


def marker_text(manifest: Manifest) -> str:
    return f"version={manifest.version}\nsha256={manifest.archive_sha256}\n"


def _absolute(value: str, label: str) -> Path:
    path = Path(value)
    if not value or not path.is_absolute():
        raise MacosLlvmToolchainError(f"{label} must select an absolute native path")
    return path


def cache_root(environment: Mapping[str, str], manifest: Manifest) -> Path:
    """Return the automatic toolchain root under the launcher's state root precedence."""
    cache = environment.get("AOBUS_LLVM_SDK_CACHE_ROOT", "")
    if not cache:
        if state := environment.get("AOBUS_STATE_ROOT", ""):
            cache = str(_absolute(state, "AOBUS_STATE_ROOT") / "cache/llvm")
        elif home := environment.get("HOME", ""):
            cache = str(_absolute(home, "HOME") / "Library/Caches/Aobus/cache/llvm")
    if not cache:
        raise MacosLlvmToolchainError(
            "No ready macOS LLVM toolchain selected; set AOBUS_LLVM_SDK_ROOT, AOBUS_STATE_ROOT or HOME"
        )
    # The digest keeps a rebuilt archive of the same version out of another checkout's root.
    name = f"{archive_name(manifest.version, manifest.architecture)}-{manifest.archive_sha256[:12]}"
    return _absolute(cache, "LLVM SDK cache root") / "toolchains" / name


def ready_root(environment: Mapping[str, str], manifest: Manifest) -> tuple[Path, bool]:
    """Select a complete toolchain and report whether it is the automatic cache.

    An explicit AOBUS_LLVM_SDK_ROOT is pre-provisioned and needs only its files;
    the automatic cache also needs the marker of a verified extraction.
    """
    explicit = environment.get("AOBUS_LLVM_SDK_ROOT", "")
    if explicit:
        root, cached = _absolute(explicit, "AOBUS_LLVM_SDK_ROOT"), False
    else:
        root, cached = cache_root(environment, manifest), True
    for relative in (*manifest.required_files, *((MARKER,) if cached else ())):
        if not (root / relative).is_file():
            raise MacosLlvmToolchainError(
                f"macOS LLVM toolchain file is missing: {root / relative}; prepare it with `./ao setup llvm-sdk`"
            )
    if cached and (root / MARKER).read_text(encoding="utf-8", errors="replace") != marker_text(manifest):
        raise MacosLlvmToolchainError(f"macOS LLVM toolchain completion marker does not match the lock: {root}")
    return root, cached


def main(arguments: Sequence[str]) -> int:
    """Print the ready root and pinned version for the launcher bootstrap."""
    if len(arguments) != 2:
        print("usage: macos_llvm_toolchain.py <lock> <architecture>", file=sys.stderr)
        return 64
    try:
        manifest = read_manifest(Path(arguments[0]), arguments[1])
    except (OSError, KeyError, ValueError) as error:
        print(f"cannot read the macOS LLVM toolchain lock {arguments[0]}: {error!r}", file=sys.stderr)
        return 1
    try:
        root, _cached = ready_root(os.environ, manifest)
    except (MacosLlvmToolchainError, OSError) as error:
        print(error, file=sys.stderr)
        return 1
    print(f"{root}\t{manifest.version}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
