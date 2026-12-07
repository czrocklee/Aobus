"""Tests for Windows App SDK host contracts and launch safeguards."""

import hashlib
import io
import json
import subprocess
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

from ao.portal import downloads, winui


class WinUiTest(unittest.TestCase):
    def test_enterprise_workload_can_satisfy_build_tools_requirement(self):
        build_tools = "Microsoft.VisualStudio.Workload.VCTools"
        enterprise = "Microsoft.VisualStudio.Workload.NativeDesktop"

        with mock.patch.object(
            winui,
            "visual_studio_installation",
            side_effect=lambda *, component, environ=None: Path("C:/VS") if component == enterprise else None,
        ):
            self.assertEqual(winui.installed_component(build_tools), enterprise)

    def test_canonical_build_tools_component_is_preferred(self):
        component = "Microsoft.VisualStudio.Workload.VCTools"

        with mock.patch.object(winui, "visual_studio_installation", return_value=Path("C:/VS")) as locate:
            self.assertEqual(winui.installed_component(component), component)

        locate.assert_called_once_with(component=component, environ=None)

    def test_visual_studio_query_uses_the_selected_environment(self):
        queried = subprocess.CompletedProcess(args=[], returncode=0, stdout="C:/VS\n", stderr="")
        environment = {"AOBUS_TEST_ENV": "present"}

        with tempfile.TemporaryDirectory() as temp_dir:
            locator = Path(temp_dir) / "vswhere.exe"
            locator.touch()
            with mock.patch.object(winui, "vswhere_path", return_value=locator):
                with mock.patch.object(winui, "_run_text", return_value=queried) as run:
                    installation = winui.visual_studio_installation(environ=environment)

        self.assertEqual(installation, Path("C:/VS"))
        self.assertEqual(run.call_args.kwargs["environ"], environment)

    def test_runtime_json_filters_other_architectures(self):
        payload = json.dumps(
            [
                {
                    "Version": "2.4.0.0",
                    "PackageFullName": "Microsoft.WindowsAppRuntime.2_2.4.0.0_x64__8wekyb3d8bbwe",
                    "Status": "Ok",
                },
                {
                    "Version": "2.4.0.0",
                    "PackageFullName": "Microsoft.WindowsAppRuntime.2_2.4.0.0_x86__8wekyb3d8bbwe",
                    "Status": "Ok",
                },
            ]
        )

        packages = winui._runtime_packages_from_json(payload, winui._runtime_contract())

        self.assertEqual(len(packages), 1)
        self.assertEqual(packages[0].architecture, "x64")
        self.assertIn("_x64__", packages[0].package_full_name)

    def test_runtime_match_accepts_servicing_updates_and_selects_the_highest_numeric_version(self):
        runtime = winui._runtime_contract()
        for versions, expected in (
            (("2.4.0.0",), "2.4.0.0"),
            (("2.5.1.0",), "2.5.1.0"),
            (("2.10.0.0", "2.9.0.0", "2.4.0.0"), "2.10.0.0"),
            (("2.3.65535.65535",), None),
            ((), None),
        ):
            with self.subTest(versions=versions):
                payload = json.dumps(
                    [
                        {
                            "Name": runtime.package_name,
                            "Version": version,
                            "PackageFullName": f"{runtime.package_name}_{version}_x64__8wekyb3d8bbwe",
                            "Status": "Ok",
                        }
                        for version in versions
                    ]
                )
                query = subprocess.CompletedProcess([], 0, payload, "")
                with mock.patch.object(winui, "_run_text", return_value=query):
                    installed = winui.matching_runtime(runtime)
                self.assertEqual(installed.version if installed else None, expected)

    def test_modified_runtime_is_not_reported_as_ready(self):
        runtime = winui._runtime_contract()
        payload = json.dumps(
            {
                "Name": runtime.package_name,
                "Version": runtime.version,
                "PackageFullName": f"{runtime.package_name}_{runtime.version}_x64__8wekyb3d8bbwe",
                "Status": "Modified",
            }
        )
        with mock.patch.object(winui, "_run_text", return_value=subprocess.CompletedProcess([], 0, payload, "")):
            self.assertIsNone(winui.matching_runtime(runtime))

    def test_runtime_query_failure_is_not_reported_as_an_absent_package(self):
        query = subprocess.CompletedProcess([], 1, "", "AppX service unavailable")
        with mock.patch.object(winui, "_run_text", return_value=query) as run:
            with self.assertRaisesRegex(RuntimeError, "AppX service unavailable"):
                winui.matching_runtime()
        command = run.call_args.args[0][-1]
        self.assertIn("$ErrorActionPreference = 'Stop'", command)
        self.assertNotIn("-AllUsers", command)
        self.assertIn("-PackageTypeFilter Framework", command)

    def test_runtime_query_uses_selected_environment_without_powershell_7_module_path(self):
        runtime = winui.RuntimeContract(
            package_name="Microsoft.WindowsAppRuntime.2",
            version="2.4.0.0",
            architecture="x64",
            installer_url="https://example.invalid/runtime.exe",
            sha256="0" * 64,
        )
        queried = subprocess.CompletedProcess(args=[], returncode=0, stdout="", stderr="")
        inherited = {
            "AOBUS_TEST_ENV": "present",
            "PSModulePath": "C:/Program Files/PowerShell/7/Modules",
        }

        with mock.patch.object(winui, "_run_text", return_value=queried) as run:
            self.assertEqual(winui.installed_runtime_packages(runtime, environ=inherited), ())

        environment = run.call_args.kwargs["environ"]
        self.assertEqual(environment["AOBUS_TEST_ENV"], "present")
        self.assertNotIn("PSModulePath", environment)

    def test_host_inspection_propagates_the_selected_environment(self):
        environment = {
            "AOBUS_TEST_ENV": "present",
            "ProgramFiles(x86)": "C:/Program Files (x86)",
        }
        runtime = winui.RuntimeContract(
            package_name="Microsoft.WindowsAppRuntime.2",
            version="2.4.0.0",
            architecture="x64",
            installer_url="https://example.invalid/runtime.exe",
            sha256="0" * 64,
        )
        installed_runtime = winui.RuntimePackage(
            version=runtime.version,
            architecture=runtime.architecture,
            package_full_name="Microsoft.WindowsAppRuntime.2_2.4.0.0_x64__8wekyb3d8bbwe",
        )
        with (
            mock.patch.object(winui, "os", SimpleNamespace(name="nt", environ={})),
            mock.patch.object(Path, "is_file", return_value=True),
            mock.patch.object(Path, "is_dir", return_value=True),
            mock.patch.object(winui, "required_components", return_value=("canonical",)),
            mock.patch.object(winui, "visual_studio_installation", return_value=Path("C:/VS")) as locate,
            mock.patch.object(winui, "installed_component", return_value="alternative") as component,
            mock.patch.object(winui, "_runtime_contract", return_value=runtime),
            mock.patch.object(winui, "matching_runtime", return_value=installed_runtime) as match_runtime,
            mock.patch.object(winui, "_registry_dword", side_effect=(1, 0)),
            mock.patch.object(winui, "_run_text", side_effect=AssertionError("retired generator probe")) as run,
        ):
            checks = winui.inspect_host(environ=environment)

        self.assertTrue(all(check.ok for check in checks if check.required))
        locate.assert_called_once_with(environ=environment)
        component.assert_called_once_with("canonical", environ=environment)
        run.assert_not_called()
        match_runtime.assert_called_once_with(runtime, environ=environment)

    def test_build_host_requirement_reports_required_failures_only(self):
        checks = (
            winui.HostCheck("Visual Studio Build Tools", False, "missing"),
            winui.HostCheck("Developer Mode", False, "optional", required=False),
        )

        with mock.patch.object(winui, "inspect_host", return_value=checks) as inspect:
            with self.assertRaisesRegex(RuntimeError, "Visual Studio Build Tools: missing"):
                winui.require_build_host()

        inspect.assert_called_once_with(include_runtime=False)

    def test_authenticode_path_is_passed_through_the_environment(self):
        installer = Path("C:/aobus state/WindowsAppRuntimeInstall-x64.exe")
        verified = subprocess.CompletedProcess(
            args=[],
            returncode=0,
            stdout=json.dumps({"Status": "Valid", "Subject": "CN=Microsoft Corporation"}),
            stderr="",
        )

        inherited = {
            "AOBUS_TEST_ENV": "present",
            "PSModulePath": "C:/Program Files/PowerShell/7/Modules",
        }
        with mock.patch.object(winui, "_run_text", return_value=verified) as run:
            winui._verify_authenticode(installer, environ=inherited)

        command = run.call_args.args[0]
        environment = run.call_args.kwargs["environ"]
        self.assertEqual(environment["AOBUS_TEST_ENV"], "present")
        self.assertEqual(environment["AOBUS_AUTHENTICODE_PATH"], str(installer))
        self.assertNotIn("PSModulePath", environment)
        self.assertNotIn(str(installer), command)
        self.assertIn("$env:AOBUS_AUTHENTICODE_PATH", command[-1])

    def test_windows_powershell_environment_removes_case_insensitive_module_path(self):
        environment = winui._windows_powershell_environment(
            {
                "Path": "C:/Windows/System32",
                "psmodulepath": "C:/Program Files/PowerShell/7/Modules",
            }
        )

        self.assertEqual(environment, {"Path": "C:/Windows/System32"})

    def test_authenticode_query_failure_reports_powershell_diagnostic(self):
        failed = subprocess.CompletedProcess(
            args=[],
            returncode=1,
            stdout="",
            stderr="Get-AuthenticodeSignature could not inspect the file",
        )

        with mock.patch.object(winui, "_run_text", return_value=failed):
            with self.assertRaisesRegex(RuntimeError, "could not inspect"):
                winui._verify_authenticode(Path("C:/runtime.exe"), environ={})

    def test_authenticode_requires_exact_microsoft_cn_and_valid_status(self):
        # Same case-sensitive CN prefix as the deployment helper. A substring,
        # a longer CN, or Microsoft Corporation only in a later RDN is not enough.
        installer = Path("C:/runtime.exe")
        exact = "CN=Microsoft Corporation"
        full_subject = "CN=Microsoft Corporation, O=Microsoft Corporation, L=Redmond, S=Washington, C=US"

        def queried(stdout):
            return subprocess.CompletedProcess([], 0, stdout, "")

        def accept(subject):
            verified = queried(json.dumps({"Status": "Valid", "Subject": subject}))
            with mock.patch.object(winui, "_run_text", return_value=verified):
                winui._verify_authenticode(installer, environ={})

        def reject_signer(payload):
            verified = queried(json.dumps(payload))
            with mock.patch.object(winui, "_run_text", return_value=verified):
                with self.assertRaisesRegex(RuntimeError, "invalid signer"):
                    winui._verify_authenticode(installer, environ={})

        def reject_shape(stdout):
            with mock.patch.object(winui, "_run_text", return_value=queried(stdout)):
                with self.assertRaisesRegex(RuntimeError, "returned invalid data"):
                    winui._verify_authenticode(installer, environ={})

        for name, subject in (
            ("exact-cn", exact),
            ("full-subject", full_subject),
            ("cn-then-other-organization", "CN=Microsoft Corporation, O=Contoso"),
            ("cn-trailing-comma", "CN=Microsoft Corporation,"),
        ):
            with self.subTest(signer=name):
                accept(subject)

        for name, subject in (
            ("cn-overlap", "CN=Microsoft Corporationation"),
            ("evil", "CN=Microsoft Corporation Evil"),
            ("other-cn", "CN=Contoso"),
            ("other-cn-with-microsoft-o", "CN=Contoso, O=Microsoft Corporation"),
            ("o-contains-cn", "O=Microsoft Corporation, CN=Microsoft Corporation"),
            ("bare-organization", "Microsoft Corporation"),
            ("case-wrong", "CN=microsoft corporation"),
            ("cn-prefix-case", "cn=Microsoft Corporation"),
            ("cn-trailing-space", "CN=Microsoft Corporation "),
            ("cn-trailing-newline", "CN=Microsoft Corporation\n"),
        ):
            with self.subTest(signer=name):
                reject_signer({"Status": "Valid", "Subject": subject})

        for name, payload in (
            ("not-signed", {"Status": "NotSigned", "Subject": exact}),
            ("subject-missing", {"Status": "Valid"}),
            ("subject-null", {"Status": "Valid", "Subject": None}),
            ("subject-not-string", {"Status": "Valid", "Subject": [exact]}),
        ):
            with self.subTest(signer=name):
                reject_signer(payload)

        for name, stdout in (
            ("json-string", json.dumps(exact)),
            ("json-array", "[]"),
            ("not-json", "not-json"),
        ):
            with self.subTest(shape=name):
                reject_shape(stdout)

    def test_verified_installer_download_is_bounded_and_published_only_after_hashing(self):
        payload = b"Windows App Runtime installer"
        runtime = winui.RuntimeContract(
            package_name="Microsoft.WindowsAppRuntime.2",
            version="2.4.0.0",
            architecture="x64",
            installer_url="https://example.invalid/runtime.exe",
            sha256=hashlib.sha256(payload).hexdigest(),
        )

        def served(url, *, timeout):
            self.assertEqual(url, runtime.installer_url)
            self.assertEqual(timeout, downloads.DOWNLOAD_TIMEOUT_SECONDS)
            return io.BytesIO(payload)

        with tempfile.TemporaryDirectory() as temporary:
            state_root = Path(temporary)
            with mock.patch.object(downloads.urllib.request, "urlopen", side_effect=served) as urlopen:
                installer = winui._download_verified_installer(runtime, state_root)
                self.assertEqual(installer.read_bytes(), payload)
                self.assertEqual(winui._download_verified_installer(runtime, state_root), installer)
            urlopen.assert_called_once_with(runtime.installer_url, timeout=downloads.DOWNLOAD_TIMEOUT_SECONDS)

    def test_verified_installer_download_discards_staging_file_on_transport_or_hash_failure(self):
        runtime = winui.RuntimeContract(
            package_name="Microsoft.WindowsAppRuntime.2",
            version="2.4.0.0",
            architecture="x64",
            installer_url="https://example.invalid/runtime.exe",
            sha256="0" * 64,
        )

        def fail_mid_download(_url, destination):
            destination.write_bytes(b"partial")
            raise OSError("download interrupted")

        with tempfile.TemporaryDirectory() as temporary:
            state_root = Path(temporary)
            cache = state_root / "cache" / "windows-app-sdk" / runtime.version
            with mock.patch.object(winui, "download", side_effect=fail_mid_download):
                with self.assertRaisesRegex(OSError, "download interrupted"):
                    winui._download_verified_installer(runtime, state_root)
            self.assertEqual(list(cache.iterdir()), [])

            with mock.patch.object(winui, "download", side_effect=lambda _url, dest: dest.write_bytes(b"wrong")):
                with self.assertRaisesRegex(RuntimeError, "hash mismatch"):
                    winui._download_verified_installer(runtime, state_root)
            self.assertEqual(list(cache.iterdir()), [])

    def test_runtime_setup_does_not_install_or_downgrade_an_acceptable_runtime(self):
        for version in ("2.4.0.0", "2.5.1.0"):
            with self.subTest(version=version):
                full_name = f"Microsoft.WindowsAppRuntime.2_{version}_x64__8wekyb3d8bbwe"
                payload = json.dumps({"Version": version, "PackageFullName": full_name, "Status": "Ok"})
                with (
                    mock.patch.object(winui, "os", SimpleNamespace(name="nt", environ={})),
                    mock.patch.object(winui, "_run_text", return_value=subprocess.CompletedProcess([], 0, payload, "")),
                    mock.patch.object(winui, "_download_verified_installer") as download,
                    mock.patch.object(winui, "_verify_authenticode") as verify,
                    mock.patch.object(winui.subprocess, "run") as install,
                ):
                    self.assertEqual(winui.setup_runtime(), winui.RuntimePackage(version, "x64", full_name))
                download.assert_not_called()
                verify.assert_not_called()
                install.assert_not_called()

    def test_runtime_setup_accepts_a_compatible_post_install_registration(self):
        full_name = "Microsoft.WindowsAppRuntime.2_2.5.1.0_x64__8wekyb3d8bbwe"
        payload = json.dumps({"Version": "2.5.1.0", "PackageFullName": full_name, "Status": "Ok"})
        with (
            mock.patch.object(winui, "os", SimpleNamespace(name="nt", environ={})),
            mock.patch.object(
                winui,
                "_run_text",
                side_effect=(
                    subprocess.CompletedProcess([], 0, "", ""),
                    subprocess.CompletedProcess([], 0, payload, ""),
                ),
            ),
            mock.patch.object(winui, "_download_verified_installer", return_value=Path("runtime.exe")) as download,
            mock.patch.object(winui, "_verify_authenticode") as verify,
            mock.patch.object(winui.subprocess, "run", return_value=SimpleNamespace(returncode=0)) as install,
        ):
            self.assertEqual(
                winui.setup_runtime(state_root=Path("state")), winui.RuntimePackage("2.5.1.0", "x64", full_name)
            )
        download.assert_called_once_with(winui._runtime_contract(), Path("state"))
        verify.assert_called_once_with(Path("runtime.exe"))
        install.assert_called_once_with(["runtime.exe", "--quiet"], check=False)

    def test_runtime_setup_failure_reports_current_user_packages_without_hiding_query_errors(self):
        installed_name = "Microsoft.WindowsAppRuntime.2_2.5.0.0_x64__8wekyb3d8bbwe"
        inventory = json.dumps([{"PackageFullName": installed_name, "Version": "2.5.0.0"}])
        for query_code, stdout, stderr, expected in (
            (0, inventory, "", installed_name),
            (0, "", "", "(none)"),
            (1, "", "Package inventory is inaccessible", "Package inventory is inaccessible"),
        ):
            with self.subTest(query_code=query_code, stdout=stdout):
                with (
                    mock.patch.object(winui, "os", SimpleNamespace(name="nt", environ={})),
                    mock.patch.object(winui, "matching_runtime", return_value=None),
                    mock.patch.object(winui, "_download_verified_installer", return_value=Path("runtime.exe")),
                    mock.patch.object(winui, "_verify_authenticode") as verify,
                    mock.patch.object(winui.subprocess, "run", return_value=SimpleNamespace(returncode=0)) as install,
                    mock.patch.object(
                        winui,
                        "_run_text",
                        return_value=subprocess.CompletedProcess([], query_code, stdout, stderr),
                    ) as query,
                ):
                    with self.assertRaises(RuntimeError) as raised:
                        winui.setup_runtime(state_root=Path("state"))

                self.assertIn(
                    "Microsoft.WindowsAppRuntime.2 >= 2.4.0.0 x64 is still unavailable", str(raised.exception)
                )
                self.assertIn(expected, str(raised.exception))
                verify.assert_called_once_with(Path("runtime.exe"))
                install.assert_called_once_with(["runtime.exe", "--quiet"], check=False)
                self.assertIn("Microsoft.WindowsAppRuntime*", query.call_args.args[0][-1])
                self.assertIn("$ErrorActionPreference = 'Stop'", query.call_args.args[0][-1])

    def test_service_session_is_rejected_before_launch(self):
        with mock.patch.object(winui, "current_session_id", return_value=0):
            with self.assertRaisesRegex(RuntimeError, "session 0"):
                winui.require_interactive_session()

    def test_interactive_session_is_returned(self):
        with mock.patch.object(winui, "current_session_id", return_value=3):
            self.assertEqual(winui.require_interactive_session(), 3)


if __name__ == "__main__":
    unittest.main()
