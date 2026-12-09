"""Behavioral tests for provisioning a Bazel tree without a CMake configure.

vcpkg and NuGet are faked at the process boundary and must discriminate the
executable and subcommand; the fakes create only the installed layout the
production validators inspect. The LLVM SDK download is faked at its URL, while
a tiny real archive exercises verification and extraction. The native triplet
selection (bazel_providers), the NuGet restore and the Windows LLVM SDK
provisioner own the contracts these cases compare against.
"""

import hashlib
import json
import os
import subprocess
import tarfile
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from ao.core import bazel_native as native
from ao.policy import dependency_policy, macos_llvm_toolchain, windows_llvm_sdk
from ao.portal import bazel_providers as providers
from ao.portal import bazel_provision as provision
from ao.portal import bazel_workspace as workspace

LOCKED = dependency_policy._packages_config(provision.NUGET_LOCK)
DIGEST = hashlib.sha256(provision.NUGET_LOCK.read_bytes()).hexdigest()


def _restore_packages(packages, names):
    for name in names:
        package = packages / f"{name}.{LOCKED[name]}"
        package.mkdir(parents=True)
        (package / f"{name}.{LOCKED[name]}.nupkg").write_bytes(b"archive")


class VcpkgProvisionTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="aobus-provision-")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.tree = self.root / "bazel-debug"
        self.vcpkg_root = self.root / "vcpkg"
        self.vcpkg_root.mkdir()
        self.calls = []

    def install(self, host, triplets, status=0):
        executable = self.vcpkg_root / ("vcpkg.exe" if host == "windows" else "vcpkg")
        executable.write_bytes(b"")

        def run(argv, *, log):
            self.assertEqual((Path(argv[0]), argv[1]), (executable, "install"))
            self.calls.append((argv, log))
            if status == 0:
                installed = Path(next(arg for arg in argv if arg.startswith("--x-install-root=")).partition("=")[2])
                for triplet in triplets:
                    (installed / triplet / "include").mkdir(parents=True)
                (installed / "vcpkg").mkdir()
                (installed / "vcpkg/status").write_text("", encoding="utf-8")
            return status

        environment = {"VCPKG_ROOT": str(self.vcpkg_root), "AOBUS_VCPKG_TRIPLET": "x64-aobus-osx"}
        with (
            patch.dict(os.environ, environment),
            patch.object(native, "native_platform", return_value=host),
            patch.object(provision.proc, "run", side_effect=run),
            patch.object(provision, "restore_nuget", return_value=self.root / "nuget") as restore,
            patch.object(provision, "install_llvm_sdk", return_value=self.root / "llvm") as llvm,
        ):
            provision.provision(self.tree)
        self.assertEqual(llvm.called, host == "windows")
        return restore

    @staticmethod
    def overlays(host):
        # The provisioner owns the overlay locations: project overlay ports on
        # every vcpkg host, plus the project overlay triplets on macOS only.
        overlays = [f"--overlay-ports={native.PROJECT_ROOT / 'config/vcpkg/ports'}"]
        if host == "macos":
            overlays.append(f"--overlay-triplets={native.PROJECT_ROOT / 'config/vcpkg/triplets'}")
        return overlays

    def test_windows_tree_installs_the_standard_dynamic_target_and_host_then_shared_sdks(self):
        restore = self.install("windows", ("x64-windows",))
        [(argv, log)] = self.calls
        self.assertEqual(argv[argv.index("--triplet") + 1], "x64-windows")
        self.assertIn("--host-triplet=x64-windows", argv)
        self.assertIn(f"--x-install-root={self.tree / 'vcpkg_installed'}", argv)
        self.assertIn(f"--x-manifest-root={native.PROJECT_ROOT / 'config/vcpkg'}", argv)
        self.assertIn("--x-wait-for-lock", argv)
        self.assertEqual([arg for arg in argv if arg.startswith("--overlay-")], self.overlays("windows"))
        self.assertEqual(log, self.tree / "vcpkg-install.log")
        restore.assert_called_once_with(self.tree)

    def test_macos_tree_installs_the_launcher_triplet_with_project_overlay_triplets(self):
        restore = self.install("macos", ("x64-aobus-osx",))
        [(argv, _)] = self.calls
        self.assertEqual(argv[argv.index("--triplet") + 1], "x64-aobus-osx")
        self.assertIn("--host-triplet=x64-aobus-osx", argv)
        self.assertEqual([arg for arg in argv if arg.startswith("--overlay-")], self.overlays("macos"))
        with (
            patch.object(native, "native_platform", return_value="macos"),
            patch.dict(os.environ, {"AOBUS_VCPKG_TRIPLET": "x64-aobus-osx"}),
        ):
            selected = providers.vcpkg_prefix(None, self.tree)
        self.assertEqual(selected, (self.tree / "vcpkg_installed/x64-aobus-osx").resolve())
        restore.assert_not_called()

    def test_failed_install_names_its_log_and_leaves_no_provider(self):
        with self.assertRaisesRegex(native.BazelWorkspaceError, "vcpkg-install.log"):
            self.install("macos", ("x64-aobus-osx",), status=1)
        with (
            patch.object(native, "native_platform", return_value="macos"),
            patch.dict(os.environ, {"AOBUS_VCPKG_TRIPLET": "x64-aobus-osx"}),
            self.assertRaisesRegex(native.BazelWorkspaceError, "run `ao setup deps`"),
        ):
            providers.vcpkg_prefix(None, self.tree)

    def test_linux_needs_no_vcpkg_or_tree(self):
        with (
            patch.object(native, "native_platform", return_value="linux"),
            patch.object(provision.proc, "run", side_effect=AssertionError("no provisioning process")),
        ):
            provision.provision(self.tree)
        self.assertFalse(self.tree.exists())


class NugetRestoreTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="aobus-nuget-")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.tree = self.root / "bazel-debug"
        self.tree.mkdir()
        self.vcpkg = self.root / "vcpkg/vcpkg.exe"
        self.vcpkg.parent.mkdir()
        self.vcpkg.write_bytes(b"")
        self.nuget = self.root / "downloads/nuget.exe"
        self.nuget.parent.mkdir()
        self.nuget.write_bytes(b"")
        self.environment = {"VCPKG_ROOT": str(self.vcpkg.parent), "AOBUS_STATE_ROOT": str(self.root / "state")}
        self.managed = self.root / "state/n" / DIGEST[:12] / "p"
        self.installs = []

    def fetch(self, argv, **_):
        self.assertEqual(argv, [str(self.vcpkg), "fetch", "nuget"])
        return subprocess.CompletedProcess(argv, 0, f"Fetching nuget...\n{self.nuget}\n", "")

    def restore(self, restored=tuple(LOCKED)):
        def install(argv, *, log):
            self.assertEqual((Path(argv[0]), argv[1]), (self.nuget, "install"))
            self.installs.append((argv, log))
            _restore_packages(Path(argv[argv.index("-OutputDirectory") + 1]), restored)
            return 0

        with (
            patch.dict(os.environ, self.environment, clear=True),
            patch.object(native, "native_platform", return_value="windows"),
            patch.object(provision.subprocess, "run", side_effect=self.fetch),
            patch.object(provision.proc, "run", side_effect=install),
        ):
            return provision.restore_nuget(self.tree)

    def test_missing_closure_is_restored_into_the_managed_cache_and_marked_complete(self):
        self.assertEqual(self.restore(), self.managed)
        [(argv, log)] = self.installs
        self.assertEqual(
            argv[2:],
            [
                str(provision.NUGET_LOCK),
                "-OutputDirectory",
                str(self.managed),
                "-ConfigFile",
                str(provision.NUGET_LOCK.parent / "NuGet.Config"),
                "-DirectDownload",
                "-NonInteractive",
                "-Verbosity",
                "normal",
            ],
        )
        self.assertEqual(log, self.tree / "nuget-restore.log")
        self.assertEqual((self.managed.parent / ".aobus-nuget-complete").read_text(encoding="utf-8"), f"{DIGEST}\n")
        self.assertTrue((self.managed.parent / "restore.lock").is_file())
        self.assertEqual(provision.restored_nuget_packages(self.environment), self.managed)

    def test_marked_complete_closure_is_reused_without_fetching_nuget(self):
        _restore_packages(self.managed, LOCKED)
        # CRLF-terminated completion markers stay readable.
        (self.managed.parent / ".aobus-nuget-complete").write_bytes(f"{DIGEST}\r\n".encode())
        with (
            patch.dict(os.environ, self.environment, clear=True),
            patch.object(provision.subprocess, "run", side_effect=AssertionError("no NuGet fetch")),
            patch.object(provision.proc, "run", side_effect=AssertionError("no NuGet restore")),
        ):
            self.assertEqual(provision.restore_nuget(self.tree), self.managed)

    def test_corrupt_marker_is_not_selected_and_is_replaced_after_restore(self):
        marker = self.managed.parent / ".aobus-nuget-complete"
        marker.parent.mkdir(parents=True)
        marker.write_bytes(b"\xff\xfeinvalid marker")
        self.assertIsNone(provision.restored_nuget_packages(self.environment))
        self.assertEqual(self.restore(), self.managed)
        self.assertEqual(len(self.installs), 1)
        self.assertEqual(marker.read_text(encoding="utf-8"), f"{DIGEST}\n")
        self.assertEqual(provision.restored_nuget_packages(self.environment), self.managed)

    def test_partial_restore_fails_unmarked_and_is_never_selected(self):
        with self.assertRaisesRegex(native.BazelWorkspaceError, "exact Windows App SDK package closure"):
            self.restore(restored=tuple(LOCKED)[1:])
        self.assertFalse((self.managed.parent / ".aobus-nuget-complete").exists())
        self.assertIsNone(provision.restored_nuget_packages(self.environment))

    def test_stale_marker_or_missing_archive_is_not_selected(self):
        _restore_packages(self.managed, LOCKED)
        marker = self.managed.parent / ".aobus-nuget-complete"
        marker.write_text("0" * 64 + "\n", encoding="utf-8")
        self.assertIsNone(provision.restored_nuget_packages(self.environment))
        marker.write_text(f"{DIGEST}\n", encoding="utf-8")
        name = next(iter(LOCKED))
        (self.managed / f"{name}.{LOCKED[name]}" / f"{name}.{LOCKED[name]}.nupkg").unlink()
        self.assertIsNone(provision.restored_nuget_packages(self.environment))

    def test_explicit_package_directory_is_restored_and_marked_beside_itself(self):
        selected = self.root / "explicit/packages"
        self.environment["AOBUS_NUGET_PACKAGES_DIR"] = str(selected)
        self.assertEqual(self.restore(), selected)
        self.assertEqual((selected.parent / ".aobus-nuget-complete").read_text(encoding="utf-8"), f"{DIGEST}\n")
        self.assertFalse(self.managed.exists())


class LlvmSdkProvisionTest(unittest.TestCase):
    VERSION = "31.2.3"
    REQUIRED = ("bin/clang-format.exe", "lib/clangTidyMain.lib", "lib/clang/31/include/stddef.h")

    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="aobus-llvm-provision-")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.cache = self.root / "cache"
        self.archive = self.archive_of({f"clang+llvm-{self.VERSION}-x86_64-pc-windows-msvc": self.REQUIRED})
        self.manifest = self.root / "windows-llvm-sdk.json"
        digest = hashlib.sha256(self.archive.read_bytes()).hexdigest()
        self.write_manifest(digest)
        self.enterContext(patch.object(windows_llvm_sdk, "MANIFEST", self.manifest))
        self.environment = {"AOBUS_LLVM_SDK_CACHE_ROOT": str(self.cache)}
        self.downloads = []
        # The Windows LLVM SDK provisioner owns these cache, download and lock locations.
        self.sdk = self.cache / f"toolchains/llvm-{self.VERSION}-x86_64-windows-msvc"
        name = f"clang%2Bllvm-{self.VERSION}-x86_64-pc-windows-msvc.tar.xz"
        self.url = f"https://github.com/llvm/llvm-project/releases/download/llvmorg-{self.VERSION}/{name}"
        self.download = self.cache / f"downloads/llvm-{self.VERSION}-{digest[:12]}" / name

    def archive_of(self, trees, name="archive.tar.xz"):
        source = self.root / "source" / name
        for top, files in trees.items():
            for relative in files:
                (source / top / relative).parent.mkdir(parents=True, exist_ok=True)
                (source / top / relative).write_text(relative, encoding="utf-8")
        archive = self.root / name
        with tarfile.open(archive, "w:xz") as output:
            for top in trees:
                output.add(source / top, arcname=top)
        return archive

    def write_manifest(self, checksum):
        required = [entry for entry in self.REQUIRED if not entry.startswith("lib/clang/")]
        value = {"version": self.VERSION, "archiveSha256": checksum, "requiredFiles": required}
        self.manifest.write_text(json.dumps(value), encoding="utf-8")

    def install(self, environment=None, served=None):
        def retrieve(url, destination):
            self.downloads.append((url, Path(destination)))
            Path(destination).write_bytes((served or self.archive).read_bytes())

        with (
            patch.dict(os.environ, environment or self.environment, clear=True),
            patch.object(provision, "download", side_effect=retrieve),
        ):
            return provision.install_llvm_sdk()

    def test_verified_archive_is_extracted_without_its_top_level_directory_and_marked(self):
        self.assertEqual(self.install(), self.sdk)
        self.assertEqual(self.downloads, [(self.url, self.download.with_name(self.download.name + ".partial"))])
        self.assertTrue(self.download.is_file())
        self.assertTrue((self.cache / f"llvm-{self.VERSION}.lock").is_file())
        self.assertEqual(sorted(path.name for path in self.sdk.parent.iterdir()), [self.sdk.name])
        for relative in self.REQUIRED:
            self.assertEqual((self.sdk / relative).read_text(encoding="utf-8"), relative)
        manifest = windows_llvm_sdk.read_manifest(self.manifest)
        self.assertEqual(windows_llvm_sdk.ready_root(self.environment, manifest), (self.sdk, True))
        self.assertEqual(self.install(), self.sdk)
        self.assertEqual(len(self.downloads), 1)

    def test_a_failed_transport_leaves_no_partial_archive_or_sdk(self):
        def fail_mid_download(_url, destination):
            destination.write_bytes(b"partial")
            raise OSError("download interrupted")

        with (
            patch.dict(os.environ, self.environment, clear=True),
            patch.object(provision, "download", side_effect=fail_mid_download),
        ):
            with self.assertRaisesRegex(OSError, "download interrupted"):
                provision.install_llvm_sdk()
        self.assertEqual(list(self.download.parent.iterdir()), [])
        self.assertFalse(self.sdk.exists())

    def test_checksum_mismatch_discards_the_download_and_leaves_no_sdk(self):
        self.write_manifest("0" * 64)
        with self.assertRaisesRegex(native.BazelWorkspaceError, "SHA-256"):
            self.install()
        self.assertEqual(list((self.cache / f"downloads/llvm-{self.VERSION}-{'0' * 12}").iterdir()), [])
        self.assertFalse(self.sdk.exists())

    def test_an_incomplete_archive_leaves_the_current_root_in_place(self):
        incomplete = self.archive_of(
            {f"clang+llvm-{self.VERSION}-x86_64-pc-windows-msvc": self.REQUIRED[:1]}, name="incomplete.tar.xz"
        )
        self.write_manifest(hashlib.sha256(incomplete.read_bytes()).hexdigest())
        (self.sdk / "bin").mkdir(parents=True)
        (self.sdk / "bin/previous.exe").write_bytes(b"")
        with self.assertRaisesRegex(native.BazelWorkspaceError, "incomplete"):
            self.install(served=incomplete)
        self.assertTrue((self.sdk / "bin/previous.exe").is_file())
        self.assertEqual(sorted(path.name for path in self.sdk.parent.iterdir()), [self.sdk.name])

    def test_invalid_cached_sdk_is_replaced_from_the_verified_cached_archive(self):
        self.download.parent.mkdir(parents=True)
        self.download.write_bytes(self.archive.read_bytes())
        (self.sdk / "bin").mkdir(parents=True)
        (self.sdk / "bin/stale.exe").write_bytes(b"")
        (self.sdk / windows_llvm_sdk.MARKER).write_text("version=31.2.2\n", encoding="utf-8")
        self.assertEqual(self.install(), self.sdk)
        self.assertEqual(self.downloads, [])
        self.assertFalse((self.sdk / "bin/stale.exe").exists())
        self.assertTrue((self.sdk / "bin/clang-format.exe").is_file())

    def test_corrupt_cached_sdk_marker_is_replaced_from_the_verified_cached_archive(self):
        self.download.parent.mkdir(parents=True)
        self.download.write_bytes(self.archive.read_bytes())
        for relative in self.REQUIRED:
            file = self.sdk / relative
            file.parent.mkdir(parents=True, exist_ok=True)
            file.write_text("old cache", encoding="utf-8")
        marker = self.sdk / windows_llvm_sdk.MARKER
        marker.write_bytes(b"\xff\xfeinvalid marker")
        self.assertEqual(self.install(), self.sdk)
        self.assertEqual(self.downloads, [])
        manifest = windows_llvm_sdk.read_manifest(self.manifest)
        self.assertEqual(marker.read_text(encoding="utf-8"), windows_llvm_sdk.marker_text(manifest))
        for relative in self.REQUIRED:
            self.assertEqual((self.sdk / relative).read_text(encoding="utf-8"), relative)

    def test_preprovisioned_sdk_is_validated_without_downloading_or_writing_a_cache(self):
        explicit = self.root / "explicit"
        environment = {"AOBUS_LLVM_SDK_ROOT": str(explicit), **self.environment}
        with self.assertRaisesRegex(windows_llvm_sdk.WindowsLlvmSdkError, "clang-format.exe"):
            self.install(environment)
        for relative in self.REQUIRED:
            (explicit / relative).parent.mkdir(parents=True, exist_ok=True)
            (explicit / relative).write_bytes(b"")
        marker = explicit / windows_llvm_sdk.MARKER
        marker.write_bytes(b"\xff\xfeignored explicit marker")
        self.assertEqual(self.install(environment), explicit)
        self.assertEqual(marker.read_bytes(), b"\xff\xfeignored explicit marker")
        self.assertEqual(self.downloads, [])
        self.assertFalse(self.cache.exists())


class MacosLlvmToolchainProvisionTest(unittest.TestCase):
    VERSION = "31.2.3"
    TOP = "llvm-31.2.3-arm64-apple-darwin"
    REQUIRED = ("bin/clang", "lib/libLTO.dylib", "lib/clang/31/include/stddef.h")

    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="aobus-macos-llvm-provision-")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        source = self.root / "source" / self.TOP
        for relative in self.REQUIRED:
            (source / relative).parent.mkdir(parents=True, exist_ok=True)
            (source / relative).write_text(relative, encoding="utf-8")
        self.archive = self.root / f"{self.TOP}.tar.xz"
        with tarfile.open(self.archive, "w:xz") as output:
            output.add(source, arcname=self.TOP)
            link = tarfile.TarInfo(f"{self.TOP}/bin/clang++")
            link.type, link.linkname = tarfile.SYMTYPE, "clang"
            output.addfile(link)
        self.lock = self.root / "macos-toolchain.json"
        self.release = "https://example.invalid/download/macos-llvm-31.2.3-1"
        digest = hashlib.sha256(self.archive.read_bytes()).hexdigest()
        self.write_lock(digest)
        self.state = self.root / "state"
        self.toolchain = self.state / f"cache/llvm/toolchains/{self.TOP}-{digest[:12]}"
        self.downloads = []
        self.enterContext(patch.object(macos_llvm_toolchain, "LOCK", self.lock))
        self.enterContext(patch.object(provision.native, "native_platform", return_value="macos"))
        self.enterContext(patch.object(provision.platform, "machine", return_value="arm64"))

    def write_lock(self, checksum):
        llvm = {
            "version": self.VERSION,
            "releaseUrl": self.release,
            "archiveSha256": {"arm64": checksum, "x86_64": "0" * 64},
            "requiredFiles": [entry for entry in self.REQUIRED if not entry.startswith("lib/clang/")],
        }
        self.lock.write_text(json.dumps({"llvm": llvm}), encoding="utf-8")

    def install(self, served=None):
        def retrieve(url, destination):
            self.downloads.append(url)
            Path(destination).write_bytes((served or self.archive).read_bytes())

        with (
            patch.dict(os.environ, {"AOBUS_STATE_ROOT": str(self.state)}, clear=True),
            patch.object(provision, "download", side_effect=retrieve),
        ):
            return provision.install_llvm_sdk()

    def test_the_host_architecture_archive_is_verified_extracted_with_its_links_and_marked(self):
        self.assertEqual(self.install(), self.toolchain)
        self.assertEqual(self.downloads, [f"{self.release}/{self.TOP}.tar.xz"])
        # Hosts without symlink privilege (Windows) extract the link as a copy.
        self.assertEqual((self.toolchain / "bin/clang++").read_text(encoding="utf-8"), "bin/clang")
        if os.name != "nt":
            self.assertEqual(os.readlink(self.toolchain / "bin/clang++"), "clang")
        manifest = macos_llvm_toolchain.read_manifest(self.lock, "arm64")
        self.assertEqual(
            macos_llvm_toolchain.ready_root({"AOBUS_STATE_ROOT": str(self.state)}, manifest), (self.toolchain, True)
        )
        self.assertEqual(self.install(), self.toolchain)
        self.assertEqual(len(self.downloads), 1)

    def test_a_rebuilt_archive_of_the_same_version_leaves_the_installed_root_alone(self):
        installed = self.install()
        manifest = macos_llvm_toolchain.read_manifest(self.lock, "arm64")
        environment = {"AOBUS_STATE_ROOT": str(self.state)}
        self.write_lock("c" * 64)
        with self.assertRaisesRegex(native.BazelWorkspaceError, "does not match"):
            self.install()
        self.assertEqual(macos_llvm_toolchain.ready_root(environment, manifest), (installed, True))
        (self.root / "source" / self.TOP / "REBUILD").write_text("2\n", encoding="utf-8")
        rebuilt = self.root / "rebuilt.tar.xz"
        with tarfile.open(rebuilt, "w:xz") as output:
            output.add(self.root / "source" / self.TOP, arcname=self.TOP)
        self.write_lock(hashlib.sha256(rebuilt.read_bytes()).hexdigest())
        self.assertNotEqual(self.install(served=rebuilt), installed)
        self.assertEqual(macos_llvm_toolchain.ready_root(environment, manifest), (installed, True))

    def test_an_archive_other_than_the_pinned_one_is_never_extracted(self):
        self.write_lock("c" * 64)
        with self.assertRaisesRegex(native.BazelWorkspaceError, "does not match"):
            self.install()
        self.assertFalse(self.toolchain.exists())


class PreparedNugetSelectionTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="aobus-nuget-prepare-")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.managed = self.root / "state/n" / DIGEST[:12] / "p"

    def prepared_rc(self, environment):
        with (
            patch.dict(
                os.environ,
                {
                    "AOBUS_STATE_ROOT": str(self.root / "state"),
                    "VSINSTALLDIR": "C:/selected-vs/",
                    "VCToolsVersion": "14.44.35207",
                    "WindowsSDKVersion": "10.0.26100.0/",
                    **environment,
                },
                clear=True,
            ),
            patch.object(native, "native_platform", return_value="windows"),
            patch.object(providers, "vcpkg_prefix", return_value=self.root / "provider"),
        ):
            prepared = workspace.prepare_workspace(self.root / "build", "debug")
        return (prepared / "aobus.bazelrc").read_text(encoding="utf-8")

    def test_restored_managed_cache_is_selected_unless_the_caller_names_one(self):
        option = "--repo_env=AOBUS_NUGET_PACKAGES_DIR="
        self.assertNotIn(option, self.prepared_rc({}))
        _restore_packages(self.managed, LOCKED)
        (self.managed.parent / ".aobus-nuget-complete").write_text(f"{DIGEST}\n", encoding="utf-8")
        self.assertIn(json.dumps(option + str(self.managed)), self.prepared_rc({}))
        explicit = str(self.root / "explicit")
        rc = self.prepared_rc({"AOBUS_NUGET_PACKAGES_DIR": explicit})
        self.assertIn(json.dumps(option + explicit), rc)
        self.assertNotIn(str(self.managed), rc)


if __name__ == "__main__":
    unittest.main()
