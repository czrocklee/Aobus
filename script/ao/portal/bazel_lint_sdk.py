"""Project an existing native LLVM SDK for the Bazel-owned lint checker.

This is a ready-only import, not a resolver or installer. Installed providers have
exactly the same identity/trust boundary as the native product toolchain.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
from collections.abc import Mapping, Sequence
from dataclasses import dataclass, field
from pathlib import Path, PureWindowsPath
from typing import Any

# Supports both the portal package and the repository rule's script execution.
# The lexical path keeps imports inside the rule's watched module closure.
if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).absolute().parents[2]))

from ao.policy import compiler_policy, windows_llvm_sdk


class LintSdkError(RuntimeError):
    """An existing SDK cannot satisfy the checker import contract."""


class LintSdkSelectedFileMissing(LintSdkError):
    """An explicitly or root-selected SDK file is genuinely absent, not yet provisioned.

    Only the initial native selection emits this typed cause. Wrong file types,
    inaccessible files and every later admission failure stay ordinary hard
    errors; absence alone never admits a broken SDK.
    """

    def __init__(self, message: str, path: Path):
        super().__init__(message)
        self.path = path


def _absolute(value: str, label: str) -> Path:
    path = Path(value)
    if not value or not path.is_absolute():
        raise LintSdkError(f"{label} must select an absolute existing native path")
    return path


def _file(path: Path) -> Path:
    if not path.is_file():
        raise LintSdkError(f"Existing LLVM SDK file is missing: {path}; provision it through its native owner")
    return path


def _selected_file(path: Path) -> Path:
    """Report a missing initially selected file as a not-yet-provisioned SDK."""
    if not path.exists():
        raise LintSdkSelectedFileMissing(
            f"Existing LLVM SDK file is missing: {path}; provision it through its native owner", path
        )
    return path


def _run(executable: Path, *arguments: str, input_text: str | None = None) -> subprocess.CompletedProcess[str]:
    result = subprocess.run(
        [str(_file(executable)), *arguments],
        input=input_text,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        check=False,
    )
    if result.returncode:
        raise LintSdkError(f"LLVM SDK query failed: {executable} {' '.join(arguments)}\n{result.stderr}")
    return result


def _version(text: str) -> str:
    match = re.search(r"(?:LLVM|clang) version ([0-9]+\.[0-9]+\.[0-9]+)", text)
    if match is None:
        raise LintSdkError(f"LLVM tool did not report its native version: {text.strip()}")
    return match[1]


def _tool(environment: Mapping[str, str], variable: str, name: str, root: Path | None = None) -> Path:
    if selected := environment.get(variable):
        return _selected_file(_absolute(selected, variable))
    if root is not None:
        return _selected_file(root / "bin" / name)
    selected = shutil.which(name, path=environment.get("PATH", ""))
    if selected is None:
        raise LintSdkError(f"Missing governed {name}; enter the pinned native environment or set {variable}")
    return _file(_absolute(selected, name))


# The Windows checker consumes Clang's frontend/analyzer and the tidy modules
# referenced by its installed clangTidyMain archive. llvm-config resolves only
# the LLVM side; POSIX uses the provider's clang-cpp shared interface instead.
_WINDOWS_CLANG_LIBRARIES = (
    "clangTidyMain",
    "clangTidyUtils",
    "clangTidy",
    "clangStaticAnalyzerFrontend",
    "clangStaticAnalyzerCheckers",
    "clangStaticAnalyzerCore",
    "clangCrossTU",
    "clangIndex",
    # clang::index USR generation lives in clangUnifiedSymbolResolution, and
    # clangDriver and the analyzer core reference the Scalable Static Analysis
    # Foundation registries through anchor objects and print helpers.
    "clangUnifiedSymbolResolution",
    "clangScalableStaticAnalysisCore",
    "clangScalableStaticAnalysisAnalyses",
    "clangScalableStaticAnalysisSourceTransformation",
    "clangTooling",
    "clangToolingCore",
    "clangDependencyScanning",
    "clangToolingRefactoring",
    "clangToolingSyntax",
    "clangToolingInclusions",
    "clangToolingInclusionsStdlib",
    "clangTransformer",
    "clangFormat",
    "clangRewrite",
    "clangFrontend",
    "clangDriver",
    "clangSerialization",
    "clangParse",
    "clangSema",
    "clangAnalysis",
    "clangAnalysisLifetimeSafety",
    "clangAnalysisFlowSensitive",
    "clangAnalysisFlowSensitiveModels",
    "clangASTMatchers",
    "clangDynamicASTMatchers",
    "clangQuery",
    "clangIncludeCleaner",
    "clangAST",
    "clangEdit",
    "clangLex",
    "clangAPINotes",
    "clangBasic",
    "clangOptions",
    "clangSupport",
)
_WINDOWS_LLVM_COMPONENTS = (
    "support",
    "option",
    "frontendopenmp",
    "frontendhlsl",
    "windowsdriver",
    "targetparser",
    "bitreader",
    "bitwriter",
    "profiledata",
    "debuginfopdb",
    "plugins",
)


@dataclass
class LintSdkProjection:
    host: str
    version: str
    resource_dir: Path
    sdk_root: Path
    clang: Path
    clang_tidy: Path
    includes: list[Path]
    libraries: list[Path]
    copts: list[str]
    linkopts: list[str]
    system_arguments: list[str] = field(default_factory=list)
    analysis_arguments: list[str] = field(default_factory=list)
    fixture_arguments: list[str] = field(default_factory=list)
    watch_files: list[Path] = field(default_factory=list)
    watch_directories: list[Path] = field(default_factory=list)
    runtime: list[Path] = field(default_factory=list)


def _clang_roots(environment: Mapping[str, str], candidates: Sequence[Path]) -> list[Path]:
    if explicit := environment.get("AOBUS_LINT_CLANG_ROOTS"):
        values = json.loads(explicit)
        if not isinstance(values, list) or not values or any(not isinstance(value, str) for value in values):
            raise LintSdkError("AOBUS_LINT_CLANG_ROOTS must be a nonempty JSON array of absolute LLVM/Clang roots")
        roots = [_absolute(value, "AOBUS_LINT_CLANG_ROOTS") for value in values]
    else:
        roots = list(candidates)
        # The pinned Nix shell explicitly publishes its split dev/lib/bin roots.
        # Inspect ownership markers only; never search the store or parse CMake exports.
        for value in environment.get("NIXPKGS_CMAKE_PREFIX_PATH", "").split(os.pathsep):
            if value and re.search(r"(?:^|-)(clang|llvm)-[0-9]", Path(value).name):
                roots.append(Path(value))
    return list(dict.fromkeys(roots))


def _one_library(roots: Sequence[Path], patterns: Sequence[str], name: str) -> Path:
    for pattern in patterns:
        matches = sorted({path for root in roots for path in (root / "lib").glob(pattern) if path.is_file()})
        # Aliases resolving to the same installed payload are not two providers.
        selected = {path.resolve(): path for path in reversed(matches)}
        if len(selected) == 1:
            return next(iter(selected.values()))
        if len(selected) > 1:
            raise LintSdkError(f"Multiple governed providers for {name}: {matches}")
    raise LintSdkError(f"Missing {name} in selected LLVM/Clang library roots: {', '.join(map(str, roots))}")


def _llvm_target_components(symbols: str) -> list[str]:
    # ClangTidyMain initializes target infos, MC descriptions and assembly
    # parsers. Select the referenced roles, not complete target/codegen groups.
    roles = {"TargetInfo": "info", "TargetMC": "desc", "AsmParser": "asmparser"}
    components = set()
    for reference in re.findall(r"(?m)^\s*U\s+([^\n]+)$", symbols):
        # Native C symbol prefixes and COFF import pointers are not target names.
        name = reference.split()[-1].removeprefix("__imp_").removeprefix("_")
        if not name.startswith("LLVMInitialize"):
            continue
        match = re.fullmatch(r"LLVMInitialize([A-Za-z][A-Za-z0-9_]*?)(TargetInfo|TargetMC|AsmParser)", name)
        if match is not None:
            components.add(match[1].lower() + roles[match[2]])
    return sorted(components)


def _tidy_main_requirements(roots: Sequence[Path], main: Path, llvm_nm: Path) -> tuple[list[Path], list[str]]:
    # clang-tidy/tool/ClangTidyMain.cpp includes ClangTidyForceLinker.h, and the
    # upstream tool CMake links ALL_CLANG_TIDY_CHECKS. Use the installed archive's
    # actual undefined anchors: optional modules follow its build configuration,
    # even when the SDK omits the generated clang-tidy-config.h header.
    symbols = _run(llvm_nm, "--undefined-only", "--demangle", str(_file(main))).stdout
    # llvm-nm demangles COFF variables with their type, unlike ELF variables.
    required = set(re.findall(r"(?m)^\s*U\s+.*\bclang::tidy::([A-Za-z_]\w*Module)AnchorSource\b", symbols))
    # Ordinary archive references retain each module's registration object;
    # neither the module archives nor LLVM require whole-archive linking.
    modules = [_one_library(roots, [f"clangTidy{module}.lib"], f"clangTidy{module}") for module in sorted(required)]
    return modules, _llvm_target_components(symbols)


def _tokens(text: str, host: str) -> list[str]:
    lexer = shlex.shlex(text, posix=True)
    lexer.whitespace_split = True
    lexer.commenters = ""
    if host == "windows":
        lexer.escape = ""  # Native paths use backslashes, not shell escapes.
    return list(lexer)


def _compile_flags(text: str, rtti: str, assertions: str, host: str) -> list[str]:
    flags = _tokens(text, host)
    # Include ownership is projected separately; the language standard belongs
    # to the compiling toolchain, not the SDK metadata. LLVM's assertion, EH,
    # RTTI, ABI and standard-library flags remain SDK-owned policy.
    result = []
    skip = False
    for flag in flags:
        if skip:
            skip = False
            continue
        if flag in ("-I", "-isystem"):
            skip = True
        elif flag.startswith(("-I", "-std=", "/I", "/std:")):
            continue
        elif re.fullmatch(r"/M[DT]d?", flag):
            continue  # The narrow opt/static_link_msvcrt transition owns the CRT.
        elif host == "windows" and flag.startswith(("-f", "-W", "-std:", "-EH", "/EH", "-GR", "/GR")):
            continue  # Dash/slash aliases of flags the toolchain and policy own.
        elif host == "windows" and flag.startswith("-D"):
            result.append("/D" + flag[2:])
        else:
            result.append(flag)
    if rtti not in ("YES", "NO"):
        raise LintSdkError(f"Unsupported LLVM RTTI metadata: {rtti}")
    if assertions not in ("ON", "OFF"):
        raise LintSdkError(f"Unsupported LLVM assertion metadata: {assertions}")
    if host == "windows":
        if assertions != "OFF":
            raise LintSdkError("The Windows lint host requires the governed release LLVM SDK without assertions")
        if "-fexceptions" in flags:
            raise LintSdkError("The Windows lint host requires the governed no-exceptions LLVM SDK")
    result.extend(compiler_policy.llvm_copts(host, rtti, assertions))
    return list(dict.fromkeys(result))


def _llvm_link_interface(
    llvm_config: Path, host: str, target_components: Sequence[str]
) -> tuple[list[Path], list[str]]:
    mode = "--link-static" if host == "windows" else "--link-shared"
    components = _WINDOWS_LLVM_COMPONENTS if host == "windows" else ("support",)
    if host == "windows":
        components = (*components, *target_components)
    libraries = [
        _file(_absolute(value, "llvm-config --libfiles"))
        for value in _tokens(_run(llvm_config, mode, "--libfiles", *components).stdout, host)
    ]
    if not libraries:
        raise LintSdkError("llvm-config returned no LLVM link closure")
    systems = _tokens(_run(llvm_config, mode, "--system-libs", *components).stdout, host)
    return libraries, systems


def _windows_unresolvable_compression_token(value: str) -> bool:
    """Whether one llvm-config system-lib token names an LLVM 23 compression library.

    The 23.x Windows llvm-config reports LLVMSupport's static zlib as the bare
    "zs.lib" and its static zstd as an absolute path to zstd_static.lib in the
    official release build machine's zstdbuild tree. The distributed SDK ships
    neither library, so neither token resolves on a consumer machine.
    """
    path = PureWindowsPath(value.casefold())
    return str(path) == "zs.lib" or (path.name == "zstd_static.lib" and "zstdbuild" in path.parts)


_ZLIB_SYMBOLS = ("compress2", "compressBound", "uncompress", "crc32")


def _windows_archive_requirements(libraries: Sequence[Path], llvm_nm: Path) -> tuple[bool, set[str], list[Path]]:
    """One llvm-nm pass answers the xml and compression questions together.

    Returns (needs_xml, needed_compression_providers, opened_archives). The
    pass stops once every question is answered; the opened archives are the
    precise content inputs of both derived decisions, so repository refresh
    re-runs exactly when one of them changes.
    """
    needs_xml = any(path.stem.casefold().removeprefix("lib") == "llvmwindowsmanifest" for path in libraries)
    needed: set[str] = set()
    opened: list[Path] = []
    for library in libraries:
        if needs_xml and needed == {"zlib", "zstd"}:
            break
        archive = _file(library)
        opened.append(archive)
        symbols = _run(llvm_nm, "--undefined-only", "--format=posix", str(archive)).stdout
        for line in symbols.splitlines():
            fields = line.split()
            if len(fields) < 2 or fields[1] != "U":
                continue
            name = fields[0].removeprefix("__imp_").lstrip("_")
            if not needs_xml and (
                name.startswith(("xml", "html", "docb"))
                or name in ("initGenericErrorDefaultFunc", "isolat1ToUTF8", "UTF8Toisolat1", "UTF8ToHtml")
                or "windowsmanifest" in name.casefold()
                or "windows_manifest" in name.casefold()
            ):
                needs_xml = True
            if name in _ZLIB_SYMBOLS:
                needed.add("zlib")
            if name.startswith("ZSTD_"):
                needed.add("zstd")
    return needs_xml, needed, opened


def _windows_compression_libraries(environment: Mapping[str, str], needed: set[str]) -> tuple[list[Path], list[Path]]:
    """Return (import libraries, runtime DLLs) for LLVM 23's compression deps.

    LLVMSupport's compression layer references zlib and zstd, but the
    distributed SDK links both statically and ships neither their bytes nor
    resolvable tokens for them (llvm-config reports a bare zs.lib and a path
    on its own release build machine). The governed vcpkg installed prefix
    provides the import libraries and their DLLs; the analysis actions expose
    the DLLs through the runtime set and PATH. Only providers whose signatures
    are actually undefined in the selected closure are admitted.
    """
    if not needed:
        return [], []
    prefix = _absolute(environment.get("AOBUS_BAZEL_VCPKG_PREFIX", ""), "AOBUS_BAZEL_VCPKG_PREFIX")
    providers = {
        "zlib": (prefix / "lib" / "z.lib", prefix / "bin" / "z.dll"),
        "zstd": (prefix / "lib" / "zstd.lib", prefix / "bin" / "zstd.dll"),
    }
    imports: list[Path] = []
    runtime: list[Path] = []
    for provider in sorted(needed):
        library, dll = providers[provider]
        imports.append(_file(library))
        runtime.append(_file(dll))
    return imports, runtime


def _windows_system_libraries(
    systems: Sequence[str], roots: Sequence[Path], needs_xml: bool
) -> tuple[list[str], list[Path]]:
    """Return system tokens without the repairable xml2s.lib, plus its real bytes.

    This SDK's llvm-config reports a global xml2s.lib even for Support alone,
    while LLVMWindowsManifest is not part of clang-tidy's target initializer
    closure: the token is honored only with the archive evidence *needs_xml*.
    A required non-OS dependency must have real governed bytes, not a bare
    linker token justified by the MSVC/Windows system-library trust boundary.
    """
    if not any(value.casefold() == "xml2s.lib" for value in systems):
        return list(systems), []
    extra = (
        [_one_library(roots, ["xml2s.lib"], "xml2s.lib required by the selected Windows LLVM archives")]
        if needs_xml
        else []
    )
    return [value for value in systems if value.casefold() != "xml2s.lib"], extra


def discover_sdk(
    host: str, environment: Mapping[str, str], windows_manifest: Path, macos_contract: Path
) -> LintSdkProjection:
    """Query selected tools and validate the actual import, without preparing it."""
    if host not in ("linux", "macos", "windows"):
        raise LintSdkError(f"Unsupported lint execution host: {host}")
    root = None
    policy = []
    if host == "windows":
        manifest = windows_llvm_sdk.read_manifest(windows_manifest)
        try:
            root, cached = windows_llvm_sdk.ready_root(environment, manifest)
        except windows_llvm_sdk.WindowsLlvmSdkSelectedFileMissing as error:
            # The manifest owner stays authoritative for roots, precedence and
            # markers; only its typed selected-file absence becomes deferrable.
            raise LintSdkSelectedFileMissing(str(error), error.path) from None
        policy = [windows_manifest, *(root / entry for entry in manifest.required_files)]
        if cached:
            policy.append(root / windows_llvm_sdk.MARKER)
    elif host == "macos":
        root = _absolute(environment.get("AOBUS_LLVM_ROOT", ""), "AOBUS_LLVM_ROOT")
        policy = [macos_contract]
    suffix = ".exe" if host == "windows" else ""
    llvm_config = _tool(environment, "AOBUS_LINT_LLVM_CONFIG", "llvm-config" + suffix, root)
    tidy = _tool(environment, "AOBUS_LINT_CLANG_TIDY", "clang-tidy" + suffix, root)
    clang = _tool(environment, "AOBUS_LINT_CLANG", "clang-cl.exe" if host == "windows" else "clang", root)
    fixture_compiler = clang if host == "windows" else _tool(environment, "AOBUS_LINT_CLANGXX", "clang++", root)
    version = _run(llvm_config, "--version").stdout.strip()
    if re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", version) is None:
        raise LintSdkError(f"Invalid llvm-config version: {version}")
    for tool in dict.fromkeys((tidy, clang, fixture_compiler)):
        if _version(_run(tool, "--version").stdout) != version:
            raise LintSdkError(f"LLVM SDK tools disagree on version: {llvm_config} versus {tool}")
    if host == "windows" and version != manifest.version:
        raise LintSdkError(f"Windows LLVM SDK {version} does not match the shared manifest {manifest.version}")
    if host == "macos":
        contract = json.loads(macos_contract.read_text(encoding="utf-8"))
        if version.split(".")[0] != contract["homebrew"]["llvmMajorVersion"]:
            raise LintSdkError("LLVM SDK does not match the governed macOS compiler major")
    prefix = _absolute(_run(llvm_config, "--prefix").stdout.strip(), "llvm-config --prefix")
    llvm_include = _absolute(_run(llvm_config, "--includedir").stdout.strip(), "llvm-config --includedir")
    llvm_lib = _absolute(_run(llvm_config, "--libdir").stdout.strip(), "llvm-config --libdir")
    roots = _clang_roots(environment, [prefix, tidy.resolve().parent.parent, llvm_lib.parent])
    clang_includes = [
        candidate / "include" for candidate in roots if (candidate / "include/clang-tidy/ClangTidy.h").is_file()
    ]
    if len(set(path.resolve() for path in clang_includes)) != 1:
        raise LintSdkError("Select exactly one governed Clang/Tidy header provider (including Nix's split dev output)")
    includes = list(dict.fromkeys([llvm_include, clang_includes[0]]))
    llvm_header = _file(llvm_include / "llvm/Config/llvm-config.h")
    header_version = re.search(
        r'^#define LLVM_VERSION_STRING "([^"]+)"', llvm_header.read_text(encoding="utf-8"), re.MULTILINE
    )
    if header_version is None or header_version[1] != version:
        raise LintSdkError("LLVM headers disagree with the selected llvm-config version")
    clang_header = _file(clang_includes[0] / "clang/Basic/Version.inc")
    clang_version = re.search(
        r'^#define CLANG_VERSION_STRING "([^"]+)"', clang_header.read_text(encoding="utf-8"), re.MULTILINE
    )
    if clang_version is None or clang_version[1] != version:
        raise LintSdkError("Clang headers disagree with the selected native tools")
    resource_query = "-print-resource-dir" if host != "windows" else "/clang:-print-resource-dir"
    resource_dir = _absolute(_run(clang, resource_query).stdout.strip(), "Clang resource directory")
    _file(resource_dir / "include/stddef.h")
    copts = _compile_flags(
        _run(llvm_config, "--cxxflags").stdout,
        _run(llvm_config, "--has-rtti").stdout.strip(),
        _run(llvm_config, "--assertion-mode").stdout.strip(),
        host,
    )
    target_components: list[str] = []
    # Content watches are the archives llvm-nm opened, at the caller's path.
    inspected_archives: list[Path] = []
    if host == "windows":
        clang_libraries = {name: _one_library(roots, [name + ".lib"], name) for name in _WINDOWS_CLANG_LIBRARIES}
        llvm_nm = _file((root or prefix) / "bin/llvm-nm.exe")
        force_linker = clang_includes[0] / "clang-tidy/ClangTidyForceLinker.h"
        modules, target_components = _tidy_main_requirements(roots, clang_libraries["clangTidyMain"], llvm_nm)
        libraries = [*clang_libraries.values(), *modules]
        policy.extend([force_linker, llvm_nm])
        inspected_archives.append(clang_libraries["clangTidyMain"])
    llvm_libraries, systems = _llvm_link_interface(llvm_config, host, target_components)
    system_arguments: list[str] = []
    if host == "windows":
        systems = [
            value.removeprefix("-l") + ".lib" if value.startswith("-l") else value.strip('"') for value in systems
        ]
        # Drop the unlinkable compression tokens first: a missing input file fails the
        # link even when no archive member references llvm::compression. The governed
        # vcpkg providers below supply the real bytes instead.
        systems = [value for value in systems if not _windows_unresolvable_compression_token(value)]
        needs_xml, compression_needed, opened_archives = _windows_archive_requirements(
            [*libraries, *llvm_libraries], llvm_nm
        )
        compression_imports, compression_runtime = _windows_compression_libraries(environment, compression_needed)
        libraries.extend(compression_imports)
        policy.extend([*compression_imports, *compression_runtime])
        systems, xml_libraries = _windows_system_libraries(systems, roots, needs_xml)
        inspected_archives.extend(opened_archives)
        # clangDriver's MSVC discovery uses the Windows version APIs; llvm-config
        # describes LLVM's system interface, not this Clang dependency.
        systems.append("version.lib")
        libraries.extend(xml_libraries)
        if any("diaguids" in value.lower() for value in systems):
            systems = [value for value in systems if "diaguids" not in value.lower()]
        if "#define LLVM_ENABLE_DIA_SDK 1" in llvm_header.read_text(encoding="utf-8"):
            dia = _file(
                _absolute(environment.get("VSINSTALLDIR", ""), "VSINSTALLDIR") / "DIA SDK/lib/amd64/diaguids.lib"
            )
            libraries.append(dia)
        analysis_arguments = [f"-resource-dir={resource_dir}", "-D_USE_STD_VECTOR_ALGORITHMS=0"]
        system_arguments = []
        # Enumerate bin even when it currently has no DLLs: membership, not a
        # hash of each runtime file, is what admits a newly added DLL.
        runtime = sorted((root / "bin").glob("*.dll")) if root is not None else []
        # The compression DLLs from the governed vcpkg prefix join the same
        # runtime admission; the analysis actions resolve them through PATH.
        runtime.extend(compression_runtime)
    else:
        cpp = _one_library(
            roots, ["libclang-cpp.so", "libclang-cpp.so.*", "libclang-cpp.dylib", "libclang-cpp.*.dylib"], "clang-cpp"
        )
        if host == "macos":
            # The Homebrew clang-tidy executable statically links and exports
            # the full clang-tidy surface; plugins bind those symbols at load.
            # Bundling the static archives instead privatizes the LLVM 23
            # Registry storage under Mach-O two-level namespaces: the archive
            # member ClangTidy.cpp.o defines the storage accessor, the plugin
            # links its own copy, and the host sees no checks. macOS therefore
            # links only the shared libclang-cpp.
            libraries = [cpp]
        else:
            libraries = [
                _one_library(roots, [f"lib{name}.a"], name)
                for name in ("clangTidyReadabilityModule", "clangTidyUtils", "clangTidy")
            ]
            libraries.append(cpp)
        runtime = [cpp, *llvm_libraries]
        analysis_arguments = [f"-resource-dir={resource_dir}"]
        system_arguments = []
        # macOS analysis replays the native TU's include path and inputs. Its
        # standalone fixtures receive the same projection from their Bazel rule.
        if host != "macos" and (shim := environment.get("AOBUS_LIBCXX_EXPECTED_SHIM")):
            if Path(shim).is_dir():
                system_arguments.append("-isystem" + shim)
        probe = _run(clang, "-E", "-x", "c++", "-", "-v", input_text="")
        for line in probe.stderr.splitlines():
            if line.startswith(" /nix") and Path(line.strip()).is_dir():
                argument = "-isystem" + line.strip()
                if argument not in system_arguments:
                    system_arguments.append(argument)
        # llvm-config's standard-library selection is a link contract as well.
        systems.extend(flag for flag in copts if flag.startswith("-stdlib="))
        if host == "macos":
            # The plugin binds the host-executable's exported clang-tidy
            # surface at load; its references stay undefined through the link.
            systems.append("-Wl,-undefined,dynamic_lookup")
    fixture_arguments = list(system_arguments)
    if host == "macos":
        xcrun = _tool(environment, "AOBUS_LINT_XCRUN", "xcrun")
        macos_sdk = _absolute(_run(xcrun, "--show-sdk-path").stdout.strip(), "selected macOS SDK")
        if not macos_sdk.is_dir():
            raise LintSdkError(f"Selected native macOS SDK is missing: {macos_sdk}")
        shim_path = _absolute(environment.get("AOBUS_LIBCXX_EXPECTED_SHIM", ""), "AOBUS_LIBCXX_EXPECTED_SHIM")
        _file(shim_path / "__expected/expected.h")
        fixture_arguments = [
            "--no-default-config",
            "-stdlib=libc++",
            "-isysroot",
            str(macos_sdk),
            "-mmacosx-version-min=" + contract["deploymentTarget"],
            *system_arguments,
        ]
        policy.extend(
            [
                xcrun,
                *(path for path in (macos_sdk / "SDKSettings.json", macos_sdk / "SDKSettings.plist") if path.is_file()),
            ]
        )
    return LintSdkProjection(
        host=host,
        version=version,
        resource_dir=resource_dir,
        sdk_root=root or prefix,
        clang=fixture_compiler,
        clang_tidy=tidy,
        includes=includes,
        libraries=[*libraries, *llvm_libraries],
        copts=copts,
        linkopts=systems,
        system_arguments=system_arguments,
        analysis_arguments=analysis_arguments,
        fixture_arguments=fixture_arguments,
        watch_files=[
            *policy,
            llvm_config,
            tidy,
            clang,
            fixture_compiler,
            llvm_header,
            clang_header,
            llvm_include / "llvm/Config/abi-breaking.h",
            # Precise content inputs of the derived Windows link closure.
            *dict.fromkeys(inspected_archives),
        ],
        watch_directories=[
            *(candidate / "lib" for candidate in roots),
            *includes,
            *([root / "bin"] if host == "windows" and root is not None else []),
        ],
        runtime=runtime,
    )


def _projection_facts(sdk: LintSdkProjection) -> dict[str, Any]:
    """Serialize only admitted native facts; the repository rule owns the graph.

    Standalone paths use pathlib's portable posix wire form: POSIX names keep
    literal backslashes, Windows canonicalizes to forward separators. Embedded
    SDK argument arrays stay verbatim.
    """
    return {
        "host": sdk.host,
        "version": sdk.version,
        "sdk_root": sdk.sdk_root.as_posix(),
        "clang": sdk.clang.as_posix(),
        "clang_tidy": sdk.clang_tidy.as_posix(),
        "resource_dir": sdk.resource_dir.as_posix(),
        "includes": [path.as_posix() for path in sdk.includes],
        "libraries": [path.as_posix() for path in sdk.libraries],
        "runtime": [path.as_posix() for path in sdk.runtime],
        "copts": sdk.copts,
        "linkopts": sdk.linkopts,
        "system_arguments": sdk.system_arguments,
        "analysis_arguments": sdk.analysis_arguments,
        "fixture_arguments": sdk.fixture_arguments,
        "watch_files": [path.as_posix() for path in sdk.watch_files],
        "watch_directories": [path.as_posix() for path in sdk.watch_directories],
    }


def _unavailable_outcome(host: str, error: LintSdkSelectedFileMissing) -> dict[str, Any]:
    """Serialize one typed selected-file absence as a data-only unavailable observation."""
    return {
        "schema": 1,
        "host": host,
        "state": "unavailable",
        "cause": "selected-file-missing",
        "message": str(error),
        "watch_files": [error.path.as_posix()],
        "watch_directories": [],
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", required=True, choices=("linux", "macos", "windows"))
    parser.add_argument("--windows-manifest", required=True, type=Path)
    parser.add_argument("--macos-contract", required=True, type=Path)
    parser.add_argument("--environment-json", required=True)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument(
        "--allow-unavailable",
        action="store_true",
        help="internal opt-in for the Bazel repository rule: report one typed "
        "selected-file absence as an unavailable projection; the direct CLI stays strict",
    )
    args = parser.parse_args()
    try:
        environment = json.loads(args.environment_json)
        if not isinstance(environment, dict) or any(
            not isinstance(key, str) or not isinstance(value, str) for key, value in environment.items()
        ):
            raise LintSdkError("Expected explicit native environment strings")
        facts = _projection_facts(discover_sdk(args.host, environment, args.windows_manifest, args.macos_contract))
        args.output.write_text(json.dumps(facts, ensure_ascii=False) + "\n", encoding="utf-8")
        return 0
    except LintSdkSelectedFileMissing as error:
        # A selected path with '..' after an absent component cannot carry a
        # trustworthy negative watch: the OS fails before the '..', while Bazel
        # may normalize the path to an existing target. Keep such failures hard.
        if not args.allow_unavailable or not error.path.is_absolute() or ".." in error.path.parts:
            print(f"Cannot import existing lint LLVM SDK: {error}", file=sys.stderr)
            return 1
        try:
            outcome = json.dumps(_unavailable_outcome(args.host, error), ensure_ascii=False) + "\n"
            args.output.write_text(outcome, encoding="utf-8")
        except OSError as write_error:
            print(f"Cannot write the lint SDK projection: {write_error}", file=sys.stderr)
            return 1
        return 0
    except (LintSdkError, OSError, ValueError) as error:
        print(f"Cannot import existing lint LLVM SDK: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
