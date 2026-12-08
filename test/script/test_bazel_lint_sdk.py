"""Ready-only lint SDK selection and its projected Bazel consumer interfaces.

Tool queries are the external I/O seam. Tiny native metadata and archive files
exercise real selection, validation and the checked-in Starlark projection;
these are not linker or ABI acceptance tests and do not reconstruct the complete
native SDK graph.
"""

import json
import os
import re
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stderr
from io import StringIO
from pathlib import Path
from unittest.mock import patch

from ao.policy import windows_llvm_sdk
from ao.portal import bazel_lint_sdk as sdk


def _write(path, text="fixture\n"):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8", newline="\n")
    return path


class WindowsReadySdkTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="aobus-lint-sdk-windows-")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name).resolve()

    def module_sdk(self):
        root = self.root / "module-sdk"
        _write(root / "lib/clangTidyMain.lib", "!<arch>\n")
        _write(root / "bin/llvm-nm.exe")
        _write(root / "lib/clangTidyReadabilityModule.lib", "!<arch>\n")
        _write(root / "lib/clangTidyModernizeModule.lib", "!<arch>\n")
        _write(
            root / "include/clang-tidy/ClangTidyForceLinker.h",
            """
namespace clang::tidy {
extern volatile int ReadabilityModuleAnchorSource;
extern volatile int ModernizeModuleAnchorSource;
#if CLANG_TIDY_ENABLE_QUERY_BASED_CUSTOM_CHECKS
extern volatile int CustomModuleAnchorSource;
#endif
}
""",
        )
        self.module_symbols = """
ClangTidyMain.cpp.obj:
                 U int volatile clang::tidy::ReadabilityModuleAnchorSource
                 U clang::tidy::ModernizeModuleAnchorSource
                 U clang::tidy::ModernizeModuleAnchorSource
                 U clang::tidy::exportReplacements
"""
        return root

    def main_requirements(self, root):
        def query(command, **_kwargs):
            self.assertEqual(
                command,
                [
                    str(root / "bin/llvm-nm.exe"),
                    "--undefined-only",
                    "--demangle",
                    str(root / "lib/clangTidyMain.lib"),
                ],
            )
            return subprocess.CompletedProcess(command, 0, self.module_symbols, "")

        with patch.object(sdk.subprocess, "run", side_effect=query):
            return sdk._tidy_main_requirements([root], root / "lib/clangTidyMain.lib", root / "bin/llvm-nm.exe")

    def test_c_initializer_roles_select_only_referenced_targets_and_forward_their_components(self):
        root = self.module_sdk()
        self.module_symbols += """
                 U LLVMInitializeX86TargetInfo
                 U __imp_LLVMInitializeX86TargetMC
                 U _LLVMInitializeX86AsmParser
                 U LLVMInitializeNVPTXTargetInfo
                 U __imp__LLVMInitializeNVPTXTargetMC
                 U __imp_LLVMInitializeX86TargetInfo
"""
        _, components = self.main_requirements(root)
        self.assertCountEqual(components, ["x86info", "x86desc", "x86asmparser", "nvptxinfo", "nvptxdesc"])
        config = _write(root / "bin/llvm-config.exe")
        target_library = _write(root / "lib/LLVMX86Info.lib", "!<arch>\n")
        support = _write(root / "lib/LLVMSupport.lib", "!<arch>\n")

        def query(command, **_kwargs):
            self.assertEqual(command[0], str(config))
            if command[1:] == ["--components"]:
                output = "x86info x86desc x86asmparser nvptxinfo nvptxdesc"
            elif command[1:3] in (["--link-static", "--libfiles"], ["--link-static", "--system-libs"]):
                self.assertTrue({"x86info", "x86desc", "x86asmparser", "nvptxinfo", "nvptxdesc"} <= set(command[3:]))
                self.assertIn("support", command[3:])
                self.assertFalse({"--all", "all", "all-targets", "x86codegen", "nvptxasmparser"} & set(command[3:]))
                output = f'"{target_library}" "{support}"' if command[2] == "--libfiles" else "advapi32.lib"
            else:
                self.fail(f"Unexpected LLVM link query: {command}")
            return subprocess.CompletedProcess(command, 0, output, "")

        with patch.object(sdk.subprocess, "run", side_effect=query):
            libraries, systems = sdk._llvm_link_interface(config, "windows", components)
        self.assertEqual(libraries, [target_library, support])
        self.assertEqual(systems, ["advapi32.lib"])

    def test_windows_archive_scan_collects_compression_and_xml_evidence_in_one_pass(self):
        root = self.module_sdk()
        support = _write(root / "lib/LLVMSupport.lib", "!<arch>\n")
        manifest = _write(root / "lib/LLVMWindowsManifest.lib", "!<arch>\n")
        selected = [root / "lib/clangTidyMain.lib", support, manifest]

        def query(command, **_kwargs):
            self.assertEqual(command[:3], [str(root / "bin/llvm-nm.exe"), "--undefined-only", "--format=posix"])
            text = (
                "compress2 U 0 0\n__imp_ZSTD_compress2 U 0 0\nxmlParseDocument U 0 0\n"
                if Path(command[3]) == support
                else "malloc U 0 0\n"
            )
            return subprocess.CompletedProcess(command, 0, text, "")

        with patch.object(sdk.subprocess, "run", side_effect=query):
            needs_xml, needed, opened = sdk._windows_archive_requirements(selected, root / "bin/llvm-nm.exe")
        self.assertTrue(needs_xml)
        self.assertEqual(needed, {"zlib", "zstd"})
        self.assertEqual(opened, [root / "lib/clangTidyMain.lib", support])

        prefix = self.root / "vcpkg" / "x64-windows"
        z_lib = _write(prefix / "lib" / "z.lib")
        z_dll = _write(prefix / "bin" / "z.dll")
        zstd_lib = _write(prefix / "lib" / "zstd.lib")
        zstd_dll = _write(prefix / "bin" / "zstd.dll")
        imports, runtime = sdk._windows_compression_libraries({"AOBUS_BAZEL_VCPKG_PREFIX": str(prefix)}, needed)
        self.assertEqual(imports, [z_lib, zstd_lib])
        self.assertEqual(runtime, [z_dll, zstd_dll])

    def test_windows_compression_scan_without_undefined_symbols_admits_nothing(self):
        root = self.module_sdk()
        support = _write(root / "lib/LLVMSupport.lib", "!<arch>\n")

        def query(command, **_kwargs):
            return subprocess.CompletedProcess(command, 0, "malloc U 0 0\n", "")

        with patch.object(sdk.subprocess, "run", side_effect=query):
            _needs_xml, needed, _opened = sdk._windows_archive_requirements([support], root / "bin/llvm-nm.exe")
        imports, runtime = sdk._windows_compression_libraries({}, needed)
        self.assertEqual(imports, [])
        self.assertEqual(runtime, [])

    def test_windows_llvm23_compression_tokens_are_dropped_and_real_system_libraries_kept(self):
        systems = [
            "psapi.lib",
            "zs.lib",
            "S:/llvm/utils/release/llvm_package_23.1.3/build_amd64_stage0/zstdbuild/install/lib/zstd_static.lib",
            "S:\\llvm\\build_amd64_stage0\\zstdbuild\\install\\lib\\zstd_static.lib",
            "S:/zstdbuild/lib/provider.lib",
            "C:/sdk/lib/zstd_static.lib",
            "version.lib",
        ]
        kept = [value for value in systems if not sdk._windows_unresolvable_compression_token(value)]
        self.assertEqual(
            kept, ["psapi.lib", "S:/zstdbuild/lib/provider.lib", "C:/sdk/lib/zstd_static.lib", "version.lib"]
        )

    def test_unused_global_xml_token_is_dropped_with_archive_evidence_and_kept_with_real_bytes(self):
        root = self.module_sdk()
        xml = _write(root / "lib/xml2s.lib", "!<arch>\n")
        systems, extra = sdk._windows_system_libraries(["advapi32.lib", "xml2s.lib"], [root], needs_xml=False)
        self.assertEqual(systems, ["advapi32.lib"])
        self.assertEqual(extra, [])
        systems, extra = sdk._windows_system_libraries(["advapi32.lib", "xml2s.lib"], [root], needs_xml=True)
        self.assertEqual(systems, ["advapi32.lib"])
        self.assertEqual(extra, [xml])

    def test_missing_windows_selected_files_project_the_exact_typed_lint_cause(self):
        manifest = _write(
            self.root / "windows.json",
            json.dumps({"version": "31.2.3", "archiveSha256": "b" * 64, "requiredFiles": ["bin/llvm-config.exe"]}),
        )
        sdk_root = self.root / "windows-sdk"
        _write(sdk_root / "lib/clang/31/include/stddef.h")
        with self.assertRaises(sdk.LintSdkSelectedFileMissing) as caught:
            sdk.discover_sdk(
                "windows", {"AOBUS_LLVM_SDK_ROOT": str(sdk_root)}, manifest, self.root / "unused-macos.json"
            )
        self.assertEqual(caught.exception.path, sdk_root / "bin/llvm-config.exe")
        base = self.root / "cache"
        cached = base / "toolchains/llvm-31.2.3-x86_64-windows-msvc"
        _write(cached / "bin/llvm-config.exe")
        _write(cached / "lib/clang/31/include/stddef.h")
        with self.assertRaises(sdk.LintSdkSelectedFileMissing) as caught:
            sdk.discover_sdk(
                "windows", {"AOBUS_LLVM_SDK_CACHE_ROOT": str(base)}, manifest, self.root / "unused-macos.json"
            )
        self.assertEqual(caught.exception.path, cached / windows_llvm_sdk.MARKER)
        _write(cached / windows_llvm_sdk.MARKER, "stale marker\n")
        with self.assertRaises(windows_llvm_sdk.WindowsLlvmSdkError) as caught:
            sdk.discover_sdk(
                "windows", {"AOBUS_LLVM_SDK_CACHE_ROOT": str(base)}, manifest, self.root / "unused-macos.json"
            )
        self.assertNotIsInstance(caught.exception, windows_llvm_sdk.WindowsLlvmSdkSelectedFileMissing)

    def test_scanned_archive_and_bin_membership_changes_are_watched(self):
        # Synthetic tool text only. Not a Windows link or installed-SDK acceptance.
        root = self.module_sdk()
        version = "31.2.3"
        manifest = _write(
            self.root / "windows.json",
            json.dumps({"version": version, "archiveSha256": "b" * 64, "requiredFiles": ["bin/llvm-config.exe"]}),
        )
        for name in ("llvm-config", "clang-tidy", "clang-cl"):
            _write(root / f"bin/{name}.exe")
        _write(root / "include/clang-tidy/ClangTidy.h")
        _write(root / "include/llvm/Config/llvm-config.h", f'#define LLVM_VERSION_STRING "{version}"\n')
        _write(root / "include/llvm/Config/abi-breaking.h")
        _write(root / "include/clang/Basic/Version.inc", f'#define CLANG_VERSION_STRING "{version}"\n')
        _write(root / "lib/clang/31/include/stddef.h")
        for name in sdk._WINDOWS_CLANG_LIBRARIES:
            library = root / "lib" / f"{name}.lib"
            if not library.is_file():
                _write(library)
        support = _write(root / "lib/LLVMSupport.lib", "malloc U 0 0\n")
        xml = _write(root / "lib/xml2s.lib")
        unread = _write(root / "lib/not-selected.lib")
        tidy_main = root / "lib/clangTidyMain.lib"

        def run(executable, *arguments, input_text=None):
            name = Path(executable).name
            if name == "llvm-nm.exe":
                text = Path(arguments[-1]).read_text(encoding="utf-8")
            elif name == "llvm-config.exe" and arguments[:2] == ("--link-static", "--libfiles"):
                text = str(support)
            elif name == "llvm-config.exe" and arguments[:2] == ("--link-static", "--system-libs"):
                text = "xml2s.lib"
            elif arguments == ("--version",):
                text = version if name == "llvm-config.exe" else f"clang version {version}"
            else:
                text = {
                    ("--prefix",): str(root),
                    ("--includedir",): str(root / "include"),
                    ("--libdir",): str(root / "lib"),
                    ("/clang:-print-resource-dir",): str(root / "lib/clang/31"),
                    ("--cxxflags",): "",
                    ("--has-rtti",): "NO",
                    ("--assertion-mode",): "OFF",
                }[arguments]
            return subprocess.CompletedProcess(arguments, 0, text if text.endswith("\n") else text + "\n", "")

        def discover():
            with patch.object(sdk, "_run", side_effect=run):
                return sdk.discover_sdk(
                    "windows", {"AOBUS_LLVM_SDK_ROOT": str(root)}, manifest, self.root / "unused-macos.json"
                )

        before = discover()
        self.assertIn(tidy_main, before.watch_files)
        self.assertIn(support, before.watch_files)
        self.assertIn(root / "bin", before.watch_directories)
        self.assertNotIn(unread, before.watch_files)
        self.assertNotIn(xml, before.libraries)
        support.write_text("xmlReadFile U 0 0\n", encoding="utf-8", newline="\n")
        self.assertIn(xml, discover().libraries)
        dll = _write(root / "bin/added.dll")
        support.write_text("malloc U 0 0\n", encoding="utf-8", newline="\n")
        projected = discover()
        self.assertIn(dll, projected.runtime)
        self.assertNotIn(dll, projected.watch_files)
        self.assertNotIn(xml, projected.libraries)

        prefix = self.root / "vcpkg" / "x64-windows"
        z_lib = _write(prefix / "lib" / "z.lib")
        z_dll = _write(prefix / "bin" / "z.dll")
        zstd_lib = _write(prefix / "lib" / "zstd.lib")
        zstd_dll = _write(prefix / "bin" / "zstd.dll")
        support.write_text("compress2 U 0 0\n__imp_ZSTD_decompress U 0 0\n", encoding="utf-8", newline="\n")
        with patch.object(sdk, "_run", side_effect=run):
            compressed = sdk.discover_sdk(
                "windows",
                {"AOBUS_LLVM_SDK_ROOT": str(root), "AOBUS_BAZEL_VCPKG_PREFIX": str(prefix)},
                manifest,
                self.root / "unused-macos.json",
            )
        self.assertIn(z_lib, compressed.libraries)
        self.assertIn(zstd_lib, compressed.libraries)
        self.assertIn(z_dll, compressed.runtime)
        self.assertIn(zstd_dll, compressed.runtime)
        self.assertIn(z_lib, compressed.watch_files)
        self.assertIn(zstd_dll, compressed.watch_files)


class PosixSdkProjectionTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="aobus-lint-sdk-posix-")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name).resolve()
        self.llvm_dev = self.root / "llvm-31.2.3-dev"
        self.llvm_lib = self.root / "llvm-31.2.3-lib/lib"
        self.clang_dev = self.root / "clang-31.2.3-dev"
        self.clang_lib = self.root / "clang-31.2.3-lib"
        self.clang_out = self.root / "clang-31.2.3"
        self.llvm_config = _write(self.llvm_dev / "bin/llvm-config")
        self.clang = _write(self.clang_out / "bin/clang")
        self.clangxx = _write(self.clang_out / "bin/clang++")
        self.xcrun = _write(self.root / "native-tools/xcrun")
        self.macos_sdk = self.root / "MacOSX.sdk"
        _write(self.macos_sdk / "SDKSettings.json", "{}")
        self.shim = self.root / "expected-shim"
        _write(self.shim / "__expected/expected.h")
        self.tidy = _write(self.clang_out / "bin/clang-tidy")
        self.llvm_header = _write(
            self.llvm_dev / "include/llvm/Config/llvm-config.h", '#define LLVM_VERSION_STRING "31.2.3"\n'
        )
        _write(self.llvm_dev / "include/llvm/Config/abi-breaking.h", "#define LLVM_ENABLE_ABI_BREAKING_CHECKS 0\n")
        self.clang_header = _write(
            self.clang_dev / "include/clang/Basic/Version.inc", '#define CLANG_VERSION_STRING "31.2.3"\n'
        )
        _write(self.clang_dev / "include/clang-tidy/ClangTidy.h")
        self.resource_dir = self.clang_out / "lib/clang/31"
        _write(self.resource_dir / "include/stddef.h")
        self.llvm_library = _write(self.llvm_lib / "libLLVM.so.31.2")
        self.clang_cpp = _write(self.clang_lib / "lib/libclang-cpp.so.31.2")
        for name in ("clangTidy", "clangTidyUtils", "clangTidyReadabilityModule"):
            _write(self.clang_lib / "lib" / f"lib{name}.a", "!<arch>\n")
        self.environment = {
            "AOBUS_LINT_LLVM_CONFIG": str(self.llvm_config),
            "AOBUS_LINT_CLANG": str(self.clang),
            "AOBUS_LINT_CLANGXX": str(self.clangxx),
            "AOBUS_LINT_XCRUN": str(self.xcrun),
            "AOBUS_LINT_CLANG_TIDY": str(self.tidy),
            "NIXPKGS_CMAKE_PREFIX_PATH": os.pathsep.join(
                map(str, [self.clang_out, self.clang_dev, self.clang_lib, self.root / "unrelated"])
            ),
        }
        self.cxxflags = f'-I"{self.llvm_dev}/include" -std=c++17 -D_GLIBCXX_USE_CXX11_ABI=1 -fno-exceptions'
        self.queries = []

    def query(self, command, **kwargs):
        executable, *arguments = command
        self.queries.append(tuple(command))
        if executable == str(self.llvm_config):
            answers = {
                ("--version",): "31.2.3",
                ("--prefix",): str(self.llvm_dev),
                ("--includedir",): str(self.llvm_dev / "include"),
                ("--libdir",): str(self.llvm_lib),
                ("--cxxflags",): self.cxxflags,
                ("--has-rtti",): "YES",
                ("--assertion-mode",): "OFF",
                ("--link-shared", "--libfiles", "support"): json.dumps(
                    self.llvm_library.as_posix(), ensure_ascii=False
                ),
                ("--link-shared", "--system-libs", "support"): "-lpthread",
            }
            self.assertIn(tuple(arguments), answers, "only the selected LLVM query is supported")
            stdout, stderr = answers[tuple(arguments)], ""
        elif executable in (str(self.clang), str(self.clangxx), str(self.tidy)) and arguments == ["--version"]:
            stdout, stderr = "LLVM version 31.2.3\n", ""
        elif executable == str(self.xcrun) and arguments == ["--show-sdk-path"]:
            stdout, stderr = str(self.macos_sdk), ""
        elif executable == str(self.clang) and arguments == ["-print-resource-dir"]:
            stdout, stderr = str(self.resource_dir), ""
        elif executable == str(self.clang) and arguments == ["-E", "-x", "c++", "-", "-v"]:
            self.assertEqual(kwargs["input"], "")
            stdout, stderr = "", "#include <...> search starts here:\nEnd of search list.\n"
        else:
            self.fail(f"Unexpected external SDK query: {command}")
        return subprocess.CompletedProcess(command, 0, stdout + "\n", stderr)

    def discover(self, host="linux"):
        with patch.object(sdk.subprocess, "run", side_effect=self.query):
            return sdk.discover_sdk(
                host, self.environment, self.root / "unused-windows.json", self.root / "unused-macos.json"
            )

    def test_macos_lint_arguments_do_not_publish_the_shim_staging_path(self):
        self.environment.update(AOBUS_LLVM_ROOT=str(self.llvm_dev), AOBUS_LIBCXX_EXPECTED_SHIM=str(self.shim))
        _write(
            self.root / "unused-macos.json",
            json.dumps({"llvm": {"version": "31.2.3"}, "deploymentTarget": "15.0"}),
        )
        projection = self.discover("macos")
        self.assertFalse(
            any(str(self.shim) in arg for arg in projection.system_arguments + projection.fixture_arguments)
        )
        self.assertIn(str(self.macos_sdk), projection.fixture_arguments)
        self.assertIn("-mmacosx-version-min=15.0", projection.fixture_arguments)

    def test_macos_links_only_the_shared_clang_cpp_and_binds_plugin_symbols_late(self):
        self.environment.update(AOBUS_LLVM_ROOT=str(self.llvm_dev), AOBUS_LIBCXX_EXPECTED_SHIM=str(self.shim))
        _write(
            self.root / "unused-macos.json",
            json.dumps({"llvm": {"version": "31.2.3"}, "deploymentTarget": "15.0"}),
        )
        projection = self.discover("macos")
        self.assertEqual(projection.libraries, [self.clang_cpp, self.llvm_library])
        self.assertIn("-Wl,-undefined,dynamic_lookup", projection.linkopts)

    def test_macos_rejects_an_sdk_other_than_the_pinned_toolchain_version(self):
        self.environment.update(AOBUS_LLVM_ROOT=str(self.llvm_dev), AOBUS_LIBCXX_EXPECTED_SHIM=str(self.shim))
        _write(
            self.root / "unused-macos.json",
            json.dumps({"llvm": {"version": "31.2.4"}, "deploymentTarget": "15.0"}),
        )
        with self.assertRaisesRegex(sdk.LintSdkError, "31.2.3 does not match the governed toolchain"):
            self.discover("macos")

    def test_the_cli_payload_carries_flat_admitted_facts_only(self):
        projection = self.discover()
        facts = sdk._projection_facts(projection)
        self.assertNotIn("links", facts)
        self.assertNotIn("files", facts)
        self.assertEqual(facts["host"], "linux")
        self.assertEqual(facts["clang_tidy"], self.tidy.as_posix())
        self.assertEqual(facts["libraries"], [path.as_posix() for path in projection.libraries])

    def test_explicit_clang_roots_override_ambient_split_output_candidates(self):
        self.environment["AOBUS_LINT_CLANG_ROOTS"] = json.dumps([str(self.clang_dev), str(self.clang_lib)])
        self.environment["NIXPKGS_CMAKE_PREFIX_PATH"] = str(self.root / "clang-99.0.0")
        self.assertIn(self.clang_cpp, self.discover().libraries)

    def cli(self, *extra):
        output = self.root / "cli-projection.json"
        arguments = [
            "bazel_lint_sdk.py",
            "--host",
            "linux",
            "--windows-manifest",
            str(self.root / "unused-windows.json"),
            "--macos-contract",
            str(self.root / "unused-macos.json"),
            "--environment-json",
            json.dumps(self.environment),
            "--output",
            str(output),
            *extra,
        ]
        with patch.object(sys, "argv", arguments), patch.object(sdk.subprocess, "run", side_effect=self.query):
            with redirect_stderr(StringIO()) as stderr:
                status = sdk.main()
        return status, output, stderr.getvalue()

    def test_only_a_genuinely_missing_initial_selection_is_a_typed_cause(self):
        slot = self.root / "absent-slot/llvm-config"
        self.environment["AOBUS_LINT_LLVM_CONFIG"] = str(slot)
        with self.assertRaises(sdk.LintSdkSelectedFileMissing) as caught:
            self.discover()
        self.assertEqual(caught.exception.path, slot)
        self.assertIn(str(slot), str(caught.exception))
        self.environment["AOBUS_LINT_LLVM_CONFIG"] = "relative/llvm-config"
        with self.assertRaisesRegex(sdk.LintSdkError, "must select an absolute"):
            self.discover()

    def test_the_internal_optin_writes_the_exact_unavailable_observation(self):
        slot = self.root / "absent-slot/llvm-config"
        self.environment["AOBUS_LINT_LLVM_CONFIG"] = str(slot)
        status, output, _ = self.cli("--allow-unavailable")
        self.assertEqual(status, 0)
        observation = json.loads(output.read_text(encoding="utf-8"))
        self.assertEqual(observation["schema"], 1)
        self.assertEqual(observation["host"], "linux")
        self.assertEqual(observation["state"], "unavailable")
        self.assertEqual(observation["cause"], "selected-file-missing")
        self.assertEqual(observation["watch_files"], [slot.as_posix()])
        self.assertEqual(observation["watch_directories"], [])


class CompileFlagsAliasTest(unittest.TestCase):
    def test_sdk_msvc_standard_does_not_override_the_compiling_toolchain(self):
        # The real Windows SDK emits -std:c++17, which must not override the compiling toolchain's standard.
        flags = sdk._compile_flags("-std:c++17 -EHsc -GR /MD -DNOMINMAX", "NO", "OFF", "windows")
        self.assertFalse([flag for flag in flags if flag.startswith(("-std", "/std"))])
        self.assertNotIn("-EHsc", flags)
        self.assertNotIn("-GR", flags)
        self.assertNotIn("/MD", flags)
        self.assertIn("/DNOMINMAX", flags)
        self.assertEqual(flags.count("/GR-"), 1)
        self.assertEqual(flags.count("/EHs-c-"), 1)


class RepositoryHelperTest(unittest.TestCase):
    def test_repository_rule_watches_the_helper_import_closure(self):
        # An unwatched helper module would leave the SDK repository stale after an edit.
        root = Path(__file__).resolve().parents[2]
        rule = (root / "bazel/lint/sdk.bzl").read_text(encoding="utf-8")
        block = re.search(r'"modules": attr\.label_list\(\s*default = \[(.*?)\]', rule, re.DOTALL)
        self.assertIsNotNone(block)
        declared = set(re.findall(r'Label\("//:(script/ao/[^"]+\.py)"\)', block[1]))
        # The repository rule passes an absolute helper path. Keep that shape
        # even at a UNC share root, where relative Path.absolute() is unreliable.
        probe = (
            "import pathlib, runpy, sys\n"
            f"root = pathlib.Path({str(root / 'script')!r})\n"
            "runpy.run_path(str(root / 'ao/portal/bazel_lint_sdk.py'), run_name='sdk_probe')\n"
            "for module in list(sys.modules.values()):\n"
            "    path = pathlib.Path(getattr(module, '__file__', None) or '/')\n"
            "    if path.is_relative_to(root):\n"
            "        print(path.relative_to(root.parent).as_posix())\n"
        )
        result = subprocess.run(
            [sys.executable, "-I", "-S", "-B", "-X", "utf8", "-c", probe], cwd=root, capture_output=True, text=True
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(set(result.stdout.split()) - {"script/ao/portal/bazel_lint_sdk.py"}, declared)


if __name__ == "__main__":
    unittest.main()
