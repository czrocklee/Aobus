"""Tests for native platform ownership, LLVM SDK selection and component mapping."""

import contextlib
import io
import unittest
from pathlib import Path
from unittest import mock

from ao.portal import tidy_engine


class ClangToolTest(unittest.TestCase):
    def test_non_windows_hosts_keep_the_plain_tool_name_without_reading_the_manifest(self):
        for profile in (tidy_engine.build_dir.LINUX_PROFILE, tidy_engine.build_dir.MACOS_PROFILE):
            with (
                self.subTest(profile=profile.name),
                mock.patch.object(tidy_engine.build_dir, "platform_profile", return_value=profile),
                mock.patch.object(
                    tidy_engine, "windows_llvm_sdk_manifest", side_effect=AssertionError("manifest read")
                ),
            ):
                self.assertEqual(tidy_engine.clang_tool(Path("/build"), "clang-tidy"), "clang-tidy")

    def test_windows_clang_tidy_requires_the_verified_bazel_lint_context(self):
        with (
            mock.patch.object(
                tidy_engine.build_dir, "platform_profile", return_value=tidy_engine.build_dir.WINDOWS_PROFILE
            ),
            mock.patch.object(tidy_engine, "windows_llvm_sdk_manifest", side_effect=AssertionError("no SDK probing")),
        ):
            with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                tidy_engine.clang_tool(Path("/build"), "clang-tidy")

    def test_windows_format_tool_comes_from_the_ready_sdk_root(self):
        manifest = mock.Mock()
        root = Path("C:/state/llvm/toolchains/llvm-31.2.3-x86_64-windows-msvc")
        with (
            mock.patch.object(
                tidy_engine.build_dir, "platform_profile", return_value=tidy_engine.build_dir.WINDOWS_PROFILE
            ),
            mock.patch.object(tidy_engine, "windows_llvm_sdk_manifest", return_value=manifest),
            mock.patch.object(tidy_engine.windows_llvm_sdk, "ready_root", return_value=(root, True)) as ready,
            mock.patch.object(Path, "is_file", return_value=True),
        ):
            tool = tidy_engine.clang_tool(Path("/build"), "clang-format")
        self.assertEqual(tool, str(root / "bin" / "clang-format.exe"))
        ready.assert_called_once_with(tidy_engine.os.environ, manifest)


class PlatformIncompatibilityTest(unittest.TestCase):
    ROOT = Path("/repo")

    def incompatible(self, profile, path):
        with mock.patch.object(tidy_engine.build_dir, "platform_profile", return_value=profile):
            return tidy_engine._is_platform_incompatible(path, self.ROOT)

    def test_winui_sources_are_incompatible_with_the_linux_native_graph(self):
        for relative in (
            "frontend/windows-winui/test/ThemeTest.cpp",
            "frontend/windows-winui/test/layout/LayoutDialectTest.cpp",
            "app/systemmedia/include/ao/systemmedia/windows/SmtcBridge.h",
            "frontend/windows-winui/src/MainWindow.xaml.cpp",
            "app/windows/src/MemoryStreamStorage.cpp",
            "app/systemmedia/src/windows/SmtcBridge.cpp",
            "frontend/tui/test/platform/MainLoopWaitWindowsTest.cpp",
        ):
            with self.subTest(relative=relative):
                self.assertTrue(self.incompatible(tidy_engine.build_dir.LINUX_PROFILE, self.ROOT / relative))

    def test_linux_sources_stay_compatible_with_the_linux_native_graph(self):
        for relative in (
            "frontend/linux-gtk/src/MainWindow.cpp",
            "app/systemmedia/include/ao/systemmedia/linux/MprisBridge.h",
            "app/systemmedia/src/linux/MprisBusSession.cpp",
            "frontend/linux-gtk/test/GtkTest.cpp",
            "app/systemmedia/test/linux/TuiMprisProcessTest.cpp",
            "core/utility/src/Path.cpp",
        ):
            with self.subTest(relative=relative):
                self.assertFalse(self.incompatible(tidy_engine.build_dir.LINUX_PROFILE, self.ROOT / relative))

    def test_posix_and_linux_sources_are_incompatible_with_the_windows_native_graph(self):
        for relative in (
            "frontend/linux-gtk/test/GtkTest.cpp",
            "app/systemmedia/include/ao/systemmedia/linux/MprisBridge.h",
            "app/systemmedia/src/linux/MprisBusSession.cpp",
            "core/audio/src/backend/PipeWireBackend.cpp",
            "frontend/linux-gtk/src/MainWindow.cpp",
            "app/systemmedia/test/linux/MprisBusSessionTest.cpp",
            "core/utility/src/AtomicFilePosix.cpp",
            "frontend/tui/test/platform/MainLoopWaitPosixTest.cpp",
        ):
            with self.subTest(relative=relative):
                self.assertTrue(self.incompatible(tidy_engine.build_dir.WINDOWS_PROFILE, self.ROOT / relative))

    def test_windows_sources_stay_compatible_with_the_windows_native_graph(self):
        for relative in (
            "frontend/windows-winui/src/MainWindow.xaml.cpp",
            "frontend/windows-winui/test/ThemeTest.cpp",
            "core/utility/src/AtomicFileWindows.cpp",
            "core/audio/src/backend/WasapiProvider.cpp",
            "app/systemmedia/include/ao/systemmedia/windows/SmtcBridge.h",
            "app/systemmedia/src/windows/SmtcBridge.cpp",
            "frontend/tui/test/platform/MainLoopWaitWindowsTest.cpp",
        ):
            with self.subTest(relative=relative):
                self.assertFalse(self.incompatible(tidy_engine.build_dir.WINDOWS_PROFILE, self.ROOT / relative))

    def test_macos_ownership_is_exclusive_to_the_macos_native_graph(self):
        for relative in (
            "frontend/macos-appkit/src/AppKitAdapter.mm",
            "app/systemmedia/src/macos/MediaPlayerAdapter.mm",
            "app/systemmedia/include/ao/systemmedia/macos/MediaPlayerAdapter.h",
            "core/audio/test/backend/CoreAudioTestOutputTest.cpp",
            "frontend/macos-appkit/test/AppKitSmokeMain.mm",
            "app/uimodel/test/field/TrackFieldLocalTimeProbeMacos.cpp",
            "frontend/tui/test/platform/MainLoopWaitMacosTest.cpp",
            "core/audio/src/backend/CoreAudioProvider.cpp",
        ):
            with self.subTest(relative=relative):
                self.assertFalse(self.incompatible(tidy_engine.build_dir.MACOS_PROFILE, self.ROOT / relative))
                self.assertTrue(self.incompatible(tidy_engine.build_dir.LINUX_PROFILE, self.ROOT / relative))
                self.assertTrue(self.incompatible(tidy_engine.build_dir.WINDOWS_PROFILE, self.ROOT / relative))

    def test_retired_appkit_roots_do_not_defer_portable_sources(self):
        for relative in (
            "app/macos-appkit/LibraryEditorModel.cpp",
            "test/macos-appkit/AppKitLibraryEditorModelTest.cpp",
        ):
            with self.subTest(relative=relative):
                self.assertFalse(self.incompatible(tidy_engine.build_dir.LINUX_PROFILE, self.ROOT / relative))
                self.assertFalse(self.incompatible(tidy_engine.build_dir.WINDOWS_PROFILE, self.ROOT / relative))

    def test_foreign_frontends_are_incompatible_with_the_macos_native_graph(self):
        for relative in ("frontend/linux-gtk/src/MainWindow.cpp", "frontend/windows-winui/src/MainWindow.xaml.cpp"):
            with self.subTest(relative=relative):
                self.assertTrue(self.incompatible(tidy_engine.build_dir.MACOS_PROFILE, self.ROOT / relative))

    def test_shared_posix_sources_stay_compatible_with_the_macos_native_graph(self):
        for relative in (
            "core/utility/src/AtomicFilePosix.cpp",
            "core/utility/src/FileAllocationPosix.cpp",
            "frontend/tui/test/platform/MainLoopWaitPosixTest.cpp",
        ):
            with self.subTest(relative=relative):
                self.assertFalse(self.incompatible(tidy_engine.build_dir.MACOS_PROFILE, self.ROOT / relative))
                self.assertTrue(self.incompatible(tidy_engine.build_dir.WINDOWS_PROFILE, self.ROOT / relative))

    def test_platform_neutral_tests_stay_compatible_everywhere(self):
        for profile in (
            tidy_engine.build_dir.LINUX_PROFILE,
            tidy_engine.build_dir.MACOS_PROFILE,
            tidy_engine.build_dir.WINDOWS_PROFILE,
        ):
            with self.subTest(profile=profile.name):
                self.assertFalse(
                    self.incompatible(profile, self.ROOT / "frontend/tui/test/platform/MainLoopWaitTest.cpp")
                )

    def test_paths_outside_the_root_are_not_classified(self):
        self.assertFalse(self.incompatible(tidy_engine.build_dir.LINUX_PROFILE, Path("/elsewhere/ThemeTest.cpp")))


class ComponentMappingTest(unittest.TestCase):
    def test_public_include_roots_map_to_their_implementation_components(self):
        cases = (
            (("core", "utility", "include", "ao", "utility", "Path.h"), ("core", "utility", "Path.h")),
            (("core", "library", "include", "ao", "library"), ("core", "library")),
            (("app", "runtime", "include", "ao", "rt", "library"), ("app", "runtime", "library")),
            (("app", "runtime", "src", "library"), ("app", "runtime", "library")),
            (("app", "uimodel", "include", "ao", "uimodel", "field"), ("app", "uimodel", "field")),
            (("app", "uimodel", "src", "field"), ("app", "uimodel", "field")),
            (("app", "systemmedia", "include", "ao", "systemmedia", "macos"), ("app", "systemmedia", "macos")),
            (("app", "systemmedia", "src", "macos"), ("app", "systemmedia", "macos")),
            (("frontend", "linux-gtk", "src", "layout"), ("frontend", "linux-gtk", "layout")),
        )
        for parent, expected in cases:
            with self.subTest(parent=parent):
                self.assertEqual(tidy_engine.component_parts(parent), expected)

    def test_implementation_roots_map_to_themselves_and_others_are_rejected(self):
        for parent in (("core", "utility"), ("app", "runtime"), ("test", "core"), ("tool", "lint")):
            with self.subTest(parent=parent):
                self.assertEqual(tidy_engine.component_parts(parent), parent)
        for parent in ((), ("script", "ao"), ("doc", "development"), ("include", "thirdparty", "x.h")):
            with self.subTest(parent=parent):
                self.assertIsNone(tidy_engine.component_parts(parent))


if __name__ == "__main__":
    unittest.main()
