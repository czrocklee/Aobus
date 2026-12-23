"""Install a Bazel tree's native vcpkg manifest and the shared native SDK caches.

Provisioning runs the pinned vcpkg with the project's triplets and overlay ports,
so a provisioned tree restores the governed package ABIs from the binary cache.
On Windows it also restores the WinUI NuGet closure and the pinned LLVM SDK into
managed caches that every Bazel tree shares, under locks and completion markers.
The pinned macOS LLVM toolchain uses the same cache contract, but the launcher
needs it before provisioning, so only `ao setup llvm-sdk` installs it.
Linux uses the pinned Nix shell instead.
"""

from __future__ import annotations

import hashlib
import os
import platform
import shutil
import subprocess
import tarfile
from collections.abc import Callable, Mapping
from pathlib import Path
from typing import NamedTuple

from ao.core import bazel_native as native
from ao.core import build_lock, proc
from ao.core.bazel_native import BazelWorkspaceError
from ao.core.paths import PROJECT_ROOT
from ao.policy import dependency_policy, macos_llvm_toolchain, windows_llvm_sdk
from ao.portal import bazel_providers as providers
from ao.portal import build_dir
from ao.portal.downloads import download, file_sha256

NUGET_LOCK = PROJECT_ROOT / "frontend/windows-winui/packages.config"
# Every tree's restore writes and reads this marker and lock beside the shared packages.
_NUGET_MARKER = ".aobus-nuget-complete"
_NUGET_LOCK_FILE = "restore.lock"


def _run_logged(argv: list[str], log: Path) -> None:
    """Stream a long provisioning command while keeping its complete output in the tree."""
    command = f"{Path(argv[0]).name} {argv[1]}"
    print(f"{command}; output: {log}", flush=True)
    if status := proc.run(argv, log=log):
        raise BazelWorkspaceError(f"{command} failed with exit {status}; see {log}")


def _vcpkg() -> Path:
    root = os.environ.get("VCPKG_ROOT")
    if not root:
        raise BazelWorkspaceError("vcpkg provisioning requires VCPKG_ROOT from the native launcher")
    executable = Path(root) / ("vcpkg.exe" if native.native_platform() == "windows" else "vcpkg")
    if not executable.is_file():
        raise BazelWorkspaceError(f"VCPKG_ROOT has no vcpkg executable: {executable}")
    return executable


def install_vcpkg(tree: Path) -> Path:
    vcpkg = _vcpkg()
    target, host = providers.vcpkg_triplets()
    manifest_root = PROJECT_ROOT / providers.VCPKG_DIRECTORY
    argv = [
        str(vcpkg),
        "install",
        "--triplet",
        target,
        "--vcpkg-root",
        str(vcpkg.parent),
        "--x-wait-for-lock",
        f"--x-manifest-root={manifest_root}",
        f"--x-install-root={tree / 'vcpkg_installed'}",
        f"--host-triplet={host}",
        f"--overlay-ports={manifest_root / 'ports'}",
    ]
    if native.native_platform() == "macos":
        argv.append(f"--overlay-triplets={manifest_root / 'triplets'}")
    _run_logged(argv, tree / "vcpkg-install.log")
    return providers.vcpkg_prefix(None, tree)


def _nuget_packages(environ: Mapping[str, str]) -> tuple[Path, str]:
    digest = hashlib.sha256(NUGET_LOCK.read_bytes()).hexdigest()
    if selected := environ.get("AOBUS_NUGET_PACKAGES_DIR"):
        return Path(selected), digest
    return build_dir.windows_state_root(environ=environ) / "n" / digest[:12] / "p", digest


def _nuget_complete(packages: Path) -> bool:
    return all(
        len(list((packages / f"{name}.{version}").glob("*.nupkg"))) == 1
        for name, version in dependency_policy._packages_config(NUGET_LOCK).items()
    )


def _nuget_restored(packages: Path, digest: str) -> bool:
    marker = packages.parent / _NUGET_MARKER
    if not marker.is_file():
        return False
    try:
        value = marker.read_text(encoding="utf-8")
    except UnicodeDecodeError:
        return False
    return value.strip() == digest and _nuget_complete(packages)


def restored_nuget_packages(environ: Mapping[str, str]) -> Path | None:
    """Return the managed NuGet package directory once the lock's closure is completely restored."""
    packages, digest = _nuget_packages(environ)
    return packages if _nuget_restored(packages, digest) else None


def restore_nuget(tree: Path) -> Path:
    packages, digest = _nuget_packages(os.environ)
    with build_lock.shared_file_lock(packages.parent / _NUGET_LOCK_FILE):
        if _nuget_restored(packages, digest):
            return packages
        vcpkg = _vcpkg()
        fetched = subprocess.run([str(vcpkg), "fetch", "nuget"], capture_output=True, text=True, check=False)
        lines = [line.strip() for line in fetched.stdout.splitlines() if line.strip()]
        nuget = Path(lines[-1]) if fetched.returncode == 0 and lines else None
        if nuget is None or not nuget.is_file():
            raise BazelWorkspaceError(
                f"vcpkg did not report a usable NuGet executable:\n{fetched.stdout}{fetched.stderr}"
            )
        packages.mkdir(parents=True, exist_ok=True)
        _run_logged(
            [
                str(nuget),
                "install",
                str(NUGET_LOCK),
                "-OutputDirectory",
                str(packages),
                "-ConfigFile",
                str(NUGET_LOCK.parent / "NuGet.Config"),
                "-DirectDownload",
                "-NonInteractive",
                "-Verbosity",
                "normal",
            ],
            tree / "nuget-restore.log",
        )
        if not _nuget_complete(packages):
            raise BazelWorkspaceError("NuGet restore completed without the exact Windows App SDK package closure")
        # Text mode writes the host's line ending; the reader strips it.
        (packages.parent / _NUGET_MARKER).write_text(f"{digest}\n", encoding="utf-8")
    return packages


class _LlvmArchive(NamedTuple):
    """One host's pinned LLVM archive and the policy that admits its cache root."""

    version: str
    sha256: str
    url: str
    lock: Path
    required_files: tuple[str, ...]
    marker: str
    marker_text: str
    ready_root: Callable[[Mapping[str, str]], tuple[Path, bool]]
    cache_root: Callable[[Mapping[str, str]], Path]


def _host_llvm_archive() -> _LlvmArchive:
    if native.native_platform() == "macos":
        toolchain = macos_llvm_toolchain.read_manifest(macos_llvm_toolchain.LOCK, platform.machine())
        return _LlvmArchive(
            toolchain.version,
            toolchain.archive_sha256,
            toolchain.archive_url,
            macos_llvm_toolchain.LOCK,
            toolchain.required_files,
            macos_llvm_toolchain.MARKER,
            macos_llvm_toolchain.marker_text(toolchain),
            lambda environment: macos_llvm_toolchain.ready_root(environment, toolchain),
            lambda environment: macos_llvm_toolchain.cache_root(environment, toolchain),
        )
    sdk = windows_llvm_sdk.read_manifest(windows_llvm_sdk.MANIFEST)
    name = f"clang%2Bllvm-{sdk.version}-x86_64-pc-windows-msvc.tar.xz"
    return _LlvmArchive(
        sdk.version,
        sdk.archive_sha256,
        f"https://github.com/llvm/llvm-project/releases/download/llvmorg-{sdk.version}/{name}",
        windows_llvm_sdk.MANIFEST,
        sdk.required_files,
        windows_llvm_sdk.MARKER,
        windows_llvm_sdk.marker_text(sdk),
        lambda environment: windows_llvm_sdk.ready_root(environment, sdk),
        lambda environment: windows_llvm_sdk.cache_root(environment, sdk),
    )


def _llvm_archive(cache: Path, pinned: _LlvmArchive) -> Path:
    name = pinned.url.rsplit("/", 1)[1]
    archive = cache / "downloads" / f"llvm-{pinned.version}-{pinned.sha256[:12]}" / name
    if archive.is_file() and file_sha256(archive) == pinned.sha256:
        return archive
    archive.parent.mkdir(parents=True, exist_ok=True)
    partial = archive.with_name(name + ".partial")
    print(f"Downloading LLVM {pinned.version}: {pinned.url}", flush=True)
    try:
        download(pinned.url, partial)
    except BaseException:
        partial.unlink(missing_ok=True)
        raise
    if file_sha256(partial) != pinned.sha256:
        partial.unlink()
        raise BazelWorkspaceError(f"downloaded LLVM archive SHA-256 does not match {pinned.lock}")
    os.replace(partial, archive)
    return archive


def install_llvm_sdk() -> Path:
    pinned = _host_llvm_archive()
    if os.environ.get("AOBUS_LLVM_SDK_ROOT"):
        # A pre-provisioned root is only validated, never replaced.
        return pinned.ready_root(os.environ)[0]
    root = pinned.cache_root(os.environ)
    cache = root.parent.parent
    with build_lock.shared_file_lock(cache / f"llvm-{pinned.version}.lock"):
        try:
            return pinned.ready_root(os.environ)[0]
        except (windows_llvm_sdk.WindowsLlvmSdkError, macos_llvm_toolchain.MacosLlvmToolchainError) as error:
            invalid = error
        # The current root stays in place until a complete, marked extraction replaces it.
        archive = _llvm_archive(cache, pinned)
        staging = root.with_name(f".{root.name}.extract")
        shutil.rmtree(staging, ignore_errors=True)
        print(f"Extracting {archive.name} for {root}", flush=True)
        try:
            with tarfile.open(archive, "r:xz") as source:
                source.extractall(staging, filter="data")
            # The pinned archive has one top-level directory; it becomes the cache root.
            (entry,) = staging.iterdir()
            if missing := [relative for relative in pinned.required_files if not (entry / relative).is_file()]:
                raise BazelWorkspaceError(f"verified LLVM SDK extraction is incomplete: missing {', '.join(missing)}")
            (entry / pinned.marker).write_text(pinned.marker_text, encoding="utf-8")
            if root.exists():
                print(f"Replacing invalid LLVM SDK cache ({invalid}): {root}", flush=True)
                shutil.rmtree(root)
            entry.rename(root)
        finally:
            shutil.rmtree(staging, ignore_errors=True)
    return root


def provision(tree: Path) -> None:
    host = native.native_platform()
    if host == "linux":
        print("Nothing to provision: Linux dependencies come from the pinned Nix shell")
        return
    with build_lock.build_tree_lock(tree):
        tree.mkdir(parents=True, exist_ok=True)
        print(f"Provisioned vcpkg: {install_vcpkg(tree)}")
        if host == "windows":
            print(f"Restored WinUI NuGet packages: {restore_nuget(tree)}")
            print(f"Verified LLVM SDK: {install_llvm_sdk()}")
