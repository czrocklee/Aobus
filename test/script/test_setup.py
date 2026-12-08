"""Tests for ao.command.setup — explicit, scoped host setup actions."""

import contextlib
import io
import unittest
from pathlib import Path
from unittest import mock

from ao.__main__ import make_parser, parse_arguments
from ao.command import setup
from ao.core import bazel_native
from ao.policy import macos_llvm_toolchain, windows_llvm_sdk
from ao.portal import bazel_provision, bazel_workspace, build_dir, build_env, setup_actions


class SetupCommandTest(unittest.TestCase):
    def parse(self, arguments):
        return parse_arguments(make_parser(), arguments)

    def test_bazel_component_only_initializes_the_pinned_executable(self):
        args = self.parse(["setup", "bazel"])
        with (
            mock.patch.object(bazel_workspace, "bazel_executable", return_value=Path("bazel")) as executable,
            mock.patch.object(bazel_workspace, "prepare_workspace") as prepare,
            mock.patch.object(bazel_workspace, "execute") as execute,
            contextlib.redirect_stdout(io.StringIO()) as stdout,
        ):
            self.assertEqual(setup.run_command(args), 0)
        executable.assert_called_once_with(setup=True)
        prepare.assert_not_called()
        execute.assert_not_called()
        self.assertIn("Bazel ready: bazel", stdout.getvalue())

    def test_prettier_setup_only_prepares_the_formatter_command(self):
        with (
            mock.patch("ao.portal.prettier.command", return_value=("node", "prettier.cjs")) as command,
            mock.patch.object(bazel_workspace, "prepare_workspace") as prepare,
            contextlib.redirect_stdout(io.StringIO()) as stdout,
        ):
            self.assertEqual(setup.run_command(self.parse(["setup", "prettier"])), 0)
        command.assert_called_once_with()
        prepare.assert_not_called()
        self.assertIn("Pinned Prettier ready: node prettier.cjs", stdout.getvalue())

    def test_llvm_sdk_is_a_registered_public_component(self):
        self.assertEqual(self.parse(["setup", "llvm-sdk"]).component, "llvm-sdk")
        with self.assertRaises(SystemExit):
            with contextlib.redirect_stderr(io.StringIO()):
                self.parse(["setup", "not-a-component"])

    def test_only_deps_accepts_tree_and_configuration_selection(self):
        args = self.parse(["setup", "deps", "--path", "/selected/tree", "--config", "release"])
        with mock.patch.object(setup_actions, "setup", return_value=7) as action:
            self.assertEqual(setup.run_command(args), 7)
        action.assert_called_once_with("deps", path="/selected/tree", config="release")
        for component in ("bazel", "llvm-sdk", "winui-runtime", "buildifier", "prettier", "git-hooks"):
            for selection in (["--path", "/selected/tree"], ["--config", "release"]):
                with self.subTest(component=component, selection=selection):
                    with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as exited:
                        self.parse(["setup", component, *selection])
                    self.assertEqual(exited.exception.code, 2)

    def test_setup_never_requires_the_native_build_environment(self):
        # requires_build_environment is an unconditional False that never
        # consults the profile; one component proves the constant.
        self.assertFalse(build_env.requires_build_env("setup", ["llvm-sdk"]))

    def test_setup_help_needs_no_build_environment(self):
        self.assertFalse(build_env.requires_build_env("setup", ["--help"]))
        self.assertFalse(build_env.requires_build_env("setup", ["llvm-sdk", "--help"]))

    def test_llvm_sdk_fails_clearly_on_linux_without_provisioning(self):
        with (
            mock.patch.object(build_dir, "platform_profile", return_value=build_dir.LINUX_PROFILE),
            mock.patch.object(bazel_provision, "install_llvm_sdk") as install,
        ):
            with contextlib.redirect_stderr(io.StringIO()) as stderr:
                with self.assertRaises(SystemExit):
                    setup.run_command(self.parse(["setup", "llvm-sdk"]))
        install.assert_not_called()
        self.assertIn("Linux uses Nix", stderr.getvalue())

    def test_llvm_sdk_provisions_the_macos_toolchain_for_the_host_architecture(self):
        manifest = mock.Mock()
        manifest.version = "31.2.4"
        with (
            mock.patch.object(build_dir, "platform_profile", return_value=build_dir.MACOS_PROFILE),
            mock.patch.object(bazel_provision, "install_llvm_sdk", return_value="/state/llvm") as install,
            mock.patch.object(setup_actions.platform, "machine", return_value="arm64"),
            mock.patch.object(macos_llvm_toolchain, "read_manifest", return_value=manifest) as read_manifest,
        ):
            with contextlib.redirect_stdout(io.StringIO()) as stdout:
                self.assertEqual(setup.run_command(self.parse(["setup", "llvm-sdk"])), 0)
        install.assert_called_once_with()
        read_manifest.assert_called_once_with(macos_llvm_toolchain.LOCK, "arm64")
        self.assertIn("Pinned LLVM SDK 31.2.4 ready at /state/llvm.", stdout.getvalue())

    def test_llvm_sdk_provisions_through_the_native_installer(self):
        manifest = mock.Mock()
        manifest.version = "31.2.3"
        with (
            mock.patch.object(build_dir, "platform_profile", return_value=build_dir.WINDOWS_PROFILE),
            mock.patch.object(bazel_provision, "install_llvm_sdk", return_value="C:/state/llvm") as install,
            mock.patch.object(windows_llvm_sdk, "read_manifest", return_value=manifest) as read_manifest,
        ):
            with contextlib.redirect_stdout(io.StringIO()) as stdout:
                self.assertEqual(setup.run_command(self.parse(["setup", "llvm-sdk"])), 0)
        install.assert_called_once_with()
        read_manifest.assert_called_once_with(windows_llvm_sdk.MANIFEST)
        self.assertIn("Pinned LLVM SDK 31.2.3 ready at C:/state/llvm.", stdout.getvalue())

    def test_llvm_sdk_reports_expected_manifest_and_operational_failures_through_die(self):
        errors = (
            bazel_native.BazelWorkspaceError("verified LLVM SDK extraction is incomplete"),
            windows_llvm_sdk.WindowsLlvmSdkError("LLVM SDK completion marker does not match"),
            OSError("download interrupted"),
        )
        for error in errors:
            with (
                self.subTest(error=error),
                mock.patch.object(build_dir, "platform_profile", return_value=build_dir.WINDOWS_PROFILE),
                mock.patch.object(bazel_provision, "install_llvm_sdk", side_effect=error),
            ):
                with contextlib.redirect_stderr(io.StringIO()) as stderr:
                    with self.assertRaises(SystemExit):
                        setup.run_command(self.parse(["setup", "llvm-sdk"]))
            self.assertIn(str(error), stderr.getvalue())

    def test_other_components_still_dispatch_their_own_actions(self):
        with (
            mock.patch.object(build_dir, "platform_profile", return_value=build_dir.WINDOWS_PROFILE),
            mock.patch.object(setup_actions.winui, "setup_runtime") as setup_runtime,
            mock.patch.object(bazel_provision, "install_llvm_sdk") as install,
        ):
            installed = mock.Mock(version="1.0", architecture="x64")
            setup_runtime.return_value = installed
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(setup.run_command(self.parse(["setup", "winui-runtime"])), 0)
        setup_runtime.assert_called_once_with()
        install.assert_not_called()


if __name__ == "__main__":
    unittest.main()
