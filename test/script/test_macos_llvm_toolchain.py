"""Pinned macOS LLVM toolchain lock, cache and marker contracts, without downloading a toolchain."""

import contextlib
import io
import json
import re
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from ao.core.paths import PROJECT_ROOT
from ao.policy import macos_llvm_toolchain as toolchain


class MacosLlvmToolchainLockTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="aobus-macos-llvm-lock-")
        self.addCleanup(temporary.cleanup)
        self.lock = Path(temporary.name) / "macos-toolchain.json"
        self.lock.write_text(
            json.dumps(
                {
                    "llvm": {
                        "version": "31.2.3",
                        "releaseUrl": "https://example.invalid/releases/macos-llvm-31.2.3-4",
                        "archiveSha256": {"arm64": "a" * 64, "x86_64": "b" * 64},
                        "requiredFiles": ["bin/clang++"],
                    }
                }
            ),
            encoding="utf-8",
        )

    def test_each_architecture_selects_its_own_release_asset_and_pin(self):
        for architecture, digest in (("arm64", "a" * 64), ("x86_64", "b" * 64)):
            with self.subTest(architecture=architecture):
                manifest = toolchain.read_manifest(self.lock, architecture)
                self.assertEqual(
                    manifest.archive_url,
                    f"https://example.invalid/releases/macos-llvm-31.2.3-4/llvm-31.2.3-{architecture}-apple-darwin.tar.xz",
                )
                self.assertEqual(manifest.archive_sha256, digest)
                self.assertEqual(manifest.required_files, ("bin/clang++", "lib/clang/31/include/stddef.h"))

    def test_an_unpinned_architecture_is_rejected(self):
        with self.assertRaisesRegex(toolchain.MacosLlvmToolchainError, "i386"):
            toolchain.read_manifest(self.lock, "i386")


class CheckedInMacosLlvmToolchainLockTest(unittest.TestCase):
    def test_the_consumer_pins_name_the_release_the_build_lock_publishes(self):
        consumer = json.loads((PROJECT_ROOT / "script/ao/macos-toolchain.json").read_text(encoding="utf-8"))
        build = json.loads((PROJECT_ROOT / "script/ao/macos-llvm-toolchain.json").read_text(encoding="utf-8"))
        llvm = consumer["llvm"]
        self.assertEqual(llvm["version"], build["version"])
        self.assertEqual(consumer["deploymentTarget"], build["deploymentTarget"])
        self.assertTrue(llvm["releaseUrl"].endswith(f"/download/macos-llvm-{build['version']}-{build['revision']}"))
        self.assertEqual(sorted(llvm["archiveSha256"]), ["arm64", "x86_64"])
        for digest in llvm["archiveSha256"].values():
            self.assertRegex(digest, r"\A[0-9a-f]{64}\Z")


class MacosLlvmToolchainReadyRootTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="aobus-macos-llvm-ready-")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name).resolve()
        self.manifest = toolchain.Manifest(
            "31.2.3",
            "x86_64",
            "https://example.invalid/llvm-31.2.3-x86_64-apple-darwin.tar.xz",
            "b" * 64,
            ("bin/clang++", "lib/clang/31/include/stddef.h"),
        )

    def ready(self, root: Path, *, marker: bool = True) -> Path:
        for relative in self.manifest.required_files:
            (root / relative).parent.mkdir(parents=True, exist_ok=True)
            (root / relative).write_text("fixture\n", encoding="utf-8")
        if marker:
            (root / toolchain.MARKER).write_text(f"version=31.2.3\nsha256={'b' * 64}\n", encoding="utf-8")
        return root

    def test_the_cache_follows_the_launcher_state_root_precedence(self):
        for variable, prefix in (
            ("AOBUS_LLVM_SDK_CACHE_ROOT", ""),
            ("AOBUS_STATE_ROOT", "cache/llvm"),
            ("HOME", "Library/Caches/Aobus/cache/llvm"),
        ):
            with self.subTest(variable=variable):
                base = self.root / variable
                selected = base / prefix / f"toolchains/llvm-31.2.3-x86_64-apple-darwin-{'b' * 12}"
                environment = {variable: str(base)}
                self.assertEqual(toolchain.cache_root(environment, self.manifest), selected)
                self.ready(selected)
                self.assertEqual(toolchain.ready_root(environment, self.manifest), (selected, True))

    def test_archives_of_one_version_with_different_digests_get_separate_roots(self):
        environment = {"AOBUS_LLVM_SDK_CACHE_ROOT": str(self.root)}
        rebuilt = self.manifest._replace(archive_sha256="c" * 64)
        self.assertNotEqual(
            toolchain.cache_root(environment, rebuilt), toolchain.cache_root(environment, self.manifest)
        )

    def test_an_unselectable_cache_is_rejected(self):
        for environment in ({}, {"AOBUS_STATE_ROOT": "relative/state"}):
            with self.subTest(environment=environment):
                with self.assertRaises(toolchain.MacosLlvmToolchainError):
                    toolchain.cache_root(environment, self.manifest)

    def test_the_cache_needs_the_marker_of_the_pinned_archive(self):
        environment = {"AOBUS_LLVM_SDK_CACHE_ROOT": str(self.root)}
        root = self.ready(toolchain.cache_root(environment, self.manifest), marker=False)
        with self.assertRaisesRegex(toolchain.MacosLlvmToolchainError, re.escape(toolchain.MARKER)):
            toolchain.ready_root(environment, self.manifest)
        for marker in (f"version=31.2.3\nsha256={'c' * 64}\n".encode(), b"\xff\xfeinvalid marker"):
            with self.subTest(marker=marker):
                (root / toolchain.MARKER).write_bytes(marker)
                with self.assertRaisesRegex(toolchain.MacosLlvmToolchainError, "completion marker"):
                    toolchain.ready_root(environment, self.manifest)

    def test_the_cache_marker_may_use_windows_newlines(self):
        environment = {"AOBUS_LLVM_SDK_CACHE_ROOT": str(self.root)}
        root = self.ready(toolchain.cache_root(environment, self.manifest), marker=False)
        (root / toolchain.MARKER).write_bytes(f"version=31.2.3\r\nsha256={'b' * 64}\r\n".encode())
        self.assertEqual(toolchain.ready_root(environment, self.manifest), (root, True))

    def test_an_explicit_root_needs_only_its_files(self):
        root = self.ready(self.root / "explicit", marker=False)
        environment = {"AOBUS_LLVM_SDK_ROOT": str(root)}
        self.assertEqual(toolchain.ready_root(environment, self.manifest), (root, False))
        (root / "lib/clang/31/include/stddef.h").unlink()
        with self.assertRaisesRegex(toolchain.MacosLlvmToolchainError, "stddef.h.*ao setup llvm-sdk"):
            toolchain.ready_root(environment, self.manifest)


class MacosLlvmToolchainBootstrapEntryTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="aobus-macos-llvm-entry-")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name).resolve()
        self.lock = self.root / "macos-toolchain.json"
        self.lock.write_text(
            json.dumps(
                {
                    "llvm": {
                        "version": "31.2.3",
                        "releaseUrl": "https://example.invalid",
                        "archiveSha256": {"x86_64": "b" * 64},
                        "requiredFiles": ["bin/clang++"],
                    }
                }
            ),
            encoding="utf-8",
        )

    def run_entry(self, *arguments: str, environment: dict[str, str]) -> tuple[int, str, str]:
        with (
            mock.patch.dict(toolchain.os.environ, environment, clear=True),
            contextlib.redirect_stdout(io.StringIO()) as stdout,
            contextlib.redirect_stderr(io.StringIO()) as stderr,
        ):
            status = toolchain.main(arguments)
        return status, stdout.getvalue(), stderr.getvalue()

    def test_a_ready_root_prints_the_root_and_pinned_version(self):
        root = self.root / "explicit"
        for relative in ("bin/clang++", "lib/clang/31/include/stddef.h"):
            (root / relative).parent.mkdir(parents=True, exist_ok=True)
            (root / relative).write_text("fixture\n", encoding="utf-8")
        status, stdout, _ = self.run_entry(str(self.lock), "x86_64", environment={"AOBUS_LLVM_SDK_ROOT": str(root)})
        self.assertEqual((status, stdout), (0, f"{root}\t31.2.3\n"))

    def test_an_unready_root_or_unreadable_lock_fails_with_the_reason(self):
        status, stdout, stderr = self.run_entry(
            str(self.lock), "x86_64", environment={"AOBUS_STATE_ROOT": str(self.root / "state")}
        )
        self.assertEqual((status, stdout), (1, ""))
        self.assertIn("ao setup llvm-sdk", stderr)
        status, _, stderr = self.run_entry(str(self.root / "absent.json"), "x86_64", environment={})
        self.assertEqual(status, 1)
        self.assertIn("cannot read the macOS LLVM toolchain lock", stderr)
        self.assertEqual(self.run_entry(str(self.lock), environment={})[0], 64)


if __name__ == "__main__":
    unittest.main()
