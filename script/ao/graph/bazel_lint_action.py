"""Non-LLVM launcher for cacheable Bazel lint verification and context reports."""

from __future__ import annotations

import argparse
import json
import os
import posixpath
import re
import shlex
import subprocess
import sys
import tempfile
from pathlib import Path, PurePath
from typing import Any

# Supports both the portal package and a declared Python script action. The
# lexical path keeps imports inside the action's declared module closure.
if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).absolute().parents[2]))

from ao.graph.bazel_lint_schema import Identity, completed_outcome, exec_path, load_json
from ao.policy import tidy_config, tidy_policy
from ao.policy.source_layout import ANALYZER_FOLDERS, COMPONENT_GROUPS, is_test_path
from ao.policy.tidy_diagnostics import parse_diagnostic_header


def _json(path: Path, value: object) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, indent=2) + "\n", encoding="utf-8")


def _arguments(value: object, name: str) -> list[str]:
    if not isinstance(value, list) or any(not isinstance(arg, str) or not arg or "\x00" in arg for arg in value):
        raise ValueError(f"{name} must be an array of nonempty strings")
    return value


def _stable_policy_fields(data: dict[str, Any]) -> dict[str, Any]:
    """Validate the checkout-independent fields the published policy carries."""
    args = _arguments(data.get("clang_tidy_args"), "clang_tidy_args")
    tidy_config.validate_diagnostic_arguments(args)
    # Raw options may only adjust diagnostic presentation. Native compiler
    # context and keyed policy fields own every other analysis input.
    supported = {
        "--quiet",
        "--system-headers",
        "--system-headers=true",
        "--system-headers=false",
        "--enable-check-profile",
        "--use-color=false",
    }
    for argument in args:
        if argument not in supported:
            raise ValueError(f"unsupported Bazel clang-tidy diagnostic argument: {argument}")
    for name in ("check", "header_filter"):
        if data.get(name) is not None and (not isinstance(data[name], str) or not data[name] or "\x00" in data[name]):
            raise ValueError(f"{name} must be null or a nonempty string")
    # The explicit clang-analyzer profile opts into experimental checks; the
    # ordinary lint profile always publishes a disabled alpha switch.
    return {
        "check": data.get("check"),
        "header_filter": data.get("header_filter"),
        "clang_tidy_args": args,
        "alpha": data["alpha"],
    }


def validate_configuration(data: dict[str, Any]) -> dict[str, Any]:
    stable = _stable_policy_fields(data)
    root = data.get("source_root")
    if not isinstance(root, str) or not Path(root).is_absolute() or not Path(root).is_dir():
        raise ValueError("source_root must be an existing absolute checkout")
    return {"source_root": root, **stable}


def prepare(args: argparse.Namespace) -> int:
    """Render fixture policy at repository time, without starting clang-tidy."""
    # Fixture discovery is repository-time only and imports no portal commands.
    from ao.policy.lint_fixtures import expected_aobus_checks

    configuration = validate_configuration(load_json(args.configuration))
    expected = sorted(expected_aobus_checks(Path(configuration["source_root"]) / "test/lint/fixture"))
    # The published policy is checkout-stable: the absolute root stays a
    # repository-time input for fixture discovery and never reaches actions.
    _json(args.output, {"schema": 1, **_stable_policy_fields(configuration), "expected_checks": expected})
    return 0


def _policy(path: Path) -> dict[str, Any]:
    """Validate the stable published policy without requiring a producer directory."""
    data = load_json(path)
    _stable_policy_fields(data)
    expected = _arguments(data.get("expected_checks"), "expected checks")
    if (
        not expected
        or len(set(expected)) != len(expected)
        or any(re.fullmatch(r"aobus-[a-z0-9-]+", item) is None for item in expected)
    ):
        raise ValueError("invalid fixture-derived checker registry")
    return data


def _sdk(path: Path) -> dict[str, Any]:
    data = load_json(path)
    version = data.get("version")
    if not isinstance(version, str) or re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", version) is None:
        raise ValueError("SDK metadata requires an exact LLVM version")
    if data.get("platform") not in ("linux", "macos", "windows"):
        raise ValueError("SDK metadata requires the native platform")
    expected_kind = "standalone" if data["platform"] == "windows" else "plugin"
    if data.get("host_kind") != expected_kind:
        raise ValueError("SDK host kind differs from its native platform")
    for key in ("system_arguments", "analysis_arguments"):
        arguments = _arguments(data.get(key), key)
        if any(argument.startswith("@") for argument in arguments):
            raise ValueError("SDK arguments contain an unresolved response")
    if data["platform"] == "windows":
        resource = data.get("resource_dir")
        if not isinstance(resource, str) or not (Path(resource) / "include").is_dir():
            raise ValueError("Windows SDK metadata requires a materialized resource_dir")
        if data["analysis_arguments"] != list(tidy_policy.windows_analysis_arguments(Path(resource))):
            raise ValueError("Windows SDK arguments differ from the shared audited analysis arguments")
    return data


# The explicit clang-analyzer check groups of the analyze command. The check
# override replaces the groups entirely; the test exception keeps Catch2
# fixtures' REQUIRE-terminated paths from reporting NewDeleteLeaks.
_ANALYZER_CHECK_GROUPS = (
    "clang-analyzer-core.*",
    "clang-analyzer-cplusplus.*",
    "clang-analyzer-deadcode.*",
    "clang-analyzer-nullability.*",
    "clang-analyzer-osx.*",
    "clang-analyzer-optin.cplusplus.*",
    "clang-analyzer-optin.performance.*",
    "clang-analyzer-optin.portability.*",
    "clang-analyzer-security.*",
    "clang-analyzer-unix.*",
    "clang-analyzer-valist.*",
)
_ANALYZER_TEST_EXCEPTION = "-clang-analyzer-cplusplus.NewDeleteLeaks"


def _analyzer_checks(policy: dict[str, Any], main: str) -> str:
    if policy["check"]:
        return f"-*,{policy['check']}"
    groups = list(_ANALYZER_CHECK_GROUPS)
    if policy["alpha"]:
        groups.append("clang-analyzer-alpha.*")
    checks = ",".join(["-*", *groups])
    if is_test_path(main):
        checks += "," + _ANALYZER_TEST_EXCEPTION
    return checks


def _tools(args: argparse.Namespace, sdk: dict[str, Any]) -> tuple[str, list[str]]:
    if not args.tidy.is_file():
        raise ValueError(f"missing clang-tidy host: {args.tidy}")
    if sdk["platform"] == "windows":
        if args.plugin is not None:
            raise ValueError("Windows uses the linked AobusClangTidy host, not a plugin")
    elif args.plugin is None:
        raise ValueError("Unix analysis requires the Aobus clang-tidy plugin")
    if args.plugin is not None and not args.plugin.is_file():
        raise ValueError(f"missing clang-tidy plugin: {args.plugin}")
    return str(args.tidy.absolute()), [f"-load={args.plugin.absolute()}"] if args.plugin is not None else []


def _invoke(command: list[str], *, env: dict[str, str] | None = None) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding="utf-8", env=env
    )


def _runtime_path_env(sdk_path: PurePath | str, windows: bool) -> dict[str, str] | None:
    """Prepend the SDK repository's runtime DLL directories to PATH on Windows.

    The projected runtime set lives next to metadata.json, so the declared
    action inputs materialize under the same relative layout in the sandbox.
    Strict action environments drop the caller PATH, so the standalone host
    resolves its DLL dependencies (zlib, zstd) only through this extension.
    """
    if not windows:
        return None
    directories: list[str] = []
    for dll in sorted((Path(sdk_path).absolute().parent / "runtime").glob("*/*.dll")):
        if dll.is_file():
            directory = str(dll.parent)
            if directory not in directories:
                directories.append(directory)
    if not directories:
        return None
    return {**os.environ, "PATH": os.pathsep.join([*directories, os.environ.get("PATH", "")])}


def _verification_identity(args: argparse.Namespace, policy: dict[str, Any], sdk: dict[str, Any]) -> dict[str, Any]:
    return {
        "sdk": sdk,
        "expected_checks": policy["expected_checks"],
        "tidy": str(args.tidy),
        "plugin": str(args.plugin) if args.plugin is not None else None,
    }


def load_verified_tools(args: argparse.Namespace) -> tuple[dict[str, Any], dict[str, Any], str, list[str]]:
    """Load declared policy/SDK/tools against a cached verification, without children.

    Callers supply ``policy``, ``sdk``, ``verification`` and ``tidy`` Paths plus
    ``plugin`` (a Path or None). The returned host and optional load argument
    can be used by independent analysis consumers without repeating preflight.
    """
    policy, sdk = _policy(args.policy), _sdk(args.sdk)
    verification = load_json(args.verification)
    expected = {"schema": 1, "verified": True, **_verification_identity(args, policy, sdk)}
    if verification.get("verified") is not True or verification != expected:
        raise ValueError("verification does not describe the declared host/SDK/registry")
    host, plugin = _tools(args, sdk)
    return policy, sdk, host, plugin


def verify(args: argparse.Namespace) -> int:
    """One cacheable action owns both version and complete registry verification."""
    args.output.unlink(missing_ok=True)
    policy, sdk = _policy(args.policy), _sdk(args.sdk)
    host, plugin = _tools(args, sdk)
    runtime_env = _runtime_path_env(args.sdk, sdk["platform"] == "windows")
    args.log.parent.mkdir(parents=True, exist_ok=True)
    with args.log.open("w", encoding="utf-8") as log:
        version = _invoke([host, "--version"], env=runtime_env)
        log.write(f"=== version ===\n{version.stdout}")
        log.flush()
        pattern = rf"\b(?:LLVM|clang) version\s+{re.escape(sdk['version'])}(?![0-9.])"
        if version.returncode != 0 or re.search(pattern, version.stdout, re.IGNORECASE) is None:
            raise ValueError("clang-tidy version does not match the governed SDK")
        registry = _invoke([host, *plugin, "-checks=-*,aobus-*", "-list-checks"], env=runtime_env)
        log.write(f"=== registry ===\n{registry.stdout}\nexit: {registry.returncode}\n")
        log.flush()
        if registry.returncode != 0:
            raise ValueError(f"cannot list the selected clang-tidy check registry (exit {registry.returncode})")
        registered = [line.strip() for line in registry.stdout.splitlines() if line.strip().startswith("aobus-")]
        expected, observed = set(policy["expected_checks"]), set(registered)
        errors = []
        if missing := sorted(expected - observed):
            errors.append("fixture checks absent from the selected toolchain: " + ", ".join(missing))
        if extra := sorted(observed - expected):
            errors.append("registered checks without non-blank supported fixtures: " + ", ".join(extra))
        if len(observed) != len(registered):
            errors.append("duplicate registered Aobus checks")
        if errors:
            details = "clang-tidy registry differs from the working fixture registry; " + "; ".join(errors)
            log.write(details + "\n")
            raise ValueError(details)
    _json(args.output, {"schema": 1, "verified": True, **_verification_identity(args, policy, sdk)})
    return 0


def _compile_arguments(identity: Identity, argv: list[str]) -> list[str]:
    for argument in argv:
        lower = argument.lower()
        # Fail closed even for split/function-like definitions and forwarding
        # encodings: native commands must not reference the analysis-only mode.
        if re.search(r"AOBUS_LINT_HEADER_MAIN(?![A-Za-z0-9_])", argument):
            raise ValueError("native context references the reserved header-main analysis mode")
        if (
            argument.startswith("@")
            or any(
                marker in lower
                for marker in (
                    "-fmodule",
                    "-include-pch",
                    "-emit-pch",
                    "-emit-module",
                    ".pcm",
                    ".gch",
                    ".pch",
                    "${",
                    "%{",
                    "<module",
                    "<source",
                )
            )
            or lower.startswith(("/yu", "/yc", "/reference", "/headerunit", "/ifc"))
            or (lower.startswith("/fp") and not lower.startswith("/fp:"))
        ):
            raise ValueError(f"unsupported response/module/PCH compile context: {argument}")
    header = identity.main != identity.source and not _is_fragment(identity)
    if Path(identity.source).suffix.lower() not in (".c", ".cc", ".cpp", ".cxx", ".mm"):
        raise ValueError("native input is not a supported source translation unit")
    if header and Path(identity.main).suffix.lower() not in (".h", ".hh", ".hpp", ".hxx"):
        raise ValueError("only a self-contained header can replace a native source")
    excluded = (
        {arg.casefold() for arg in tidy_policy.WINDOWS_EXCLUDED_COMPILE_ARGUMENTS}
        if identity.platform == "windows"
        else set()
    )
    # A header main that is also the native forced include would re-enter
    # itself; only a proven identity drops the native argument.
    self_forced = _self_forced_include_indices(identity, argv) if header else frozenset()
    rewritten = []
    for index, argument in enumerate(argv):
        if index in self_forced or argument.casefold() in excluded:
            continue
        if argument == identity.source:
            if header:
                language = "objective-c++-header" if identity.source.endswith(".mm") else "c++-header"
                # Keep the remaining native arguments, including a textual forced
                # include. That preamble is not a binary PCH. The selected
                # implementation header is this analysis main file.
                rewritten.extend(["-DAOBUS_LINT_HEADER_MAIN=1", "-x", language])
                rewritten.append(str(Path(identity.main).absolute()))
            else:
                # A fragment main is analyzed inside its consumer translation unit.
                rewritten.append(str(Path(identity.source).absolute()))
        else:
            rewritten.append(argument)
    return rewritten


def _is_fragment(identity: Identity) -> bool:
    return identity.main != identity.source and Path(identity.main).suffix.lower() == ".def"


def _self_forced_include_indices(identity: Identity, argv: list[str]) -> frozenset[int]:
    """Return native forced-include argument indices that re-enter the header main.

    The Windows driver resolves a native ``/FI`` forced include through the
    working directory, then the main file's directory, then the native ``/I``
    include directories. A header-main analysis that selects the forced
    include itself re-enters its own main file, and the analyzer reports that
    self-inclusion as a header cycle. The argument is dropped only when the
    first existing candidate of that resolution is the selected main file as a
    physical identity; absolute values, value-less, unresolved, shadowed, or
    differently resolved spellings keep the native argument unchanged, and
    non-Windows contexts never match this consumer.
    """
    if identity.platform != "windows":
        return frozenset()
    main = posixpath.normpath(identity.main.replace("\\", "/"))
    expected = Path(main).resolve().as_posix().casefold()
    directories = [".", posixpath.dirname(main) or "."]
    forced: list[tuple[int, int | None, str]] = []
    for index, argument in enumerate(argv):
        folded = argument.casefold()
        if folded.startswith("/i") and len(argument) > 2:
            directories.append(argument[2:])
        elif folded == "/i" and index + 1 < len(argv):
            directories.append(argv[index + 1])
        elif folded.startswith("/fi") and len(argument) > 3:
            forced.append((index, None, argument[3:]))
        elif folded == "/fi" and index + 1 < len(argv):
            forced.append((index, index + 1, argv[index + 1]))
    dropped: set[int] = set()
    for flag, value, spelled in forced:
        name = spelled.replace("\\", "/")
        if not name or posixpath.isabs(name) or re.match(r"^[A-Za-z]:", name):
            continue
        for directory in directories:
            candidate = posixpath.normpath(posixpath.join(directory.replace("\\", "/"), name))
            if not Path(candidate).is_file():
                continue
            if Path(candidate).resolve().as_posix().casefold() == expected:
                dropped.add(flag)
                if value is not None:
                    dropped.add(value)
            break
    return frozenset(dropped)


def _nix_wrapper_arguments(argv: list[str]) -> list[str]:
    """Replay the pinned wrapper's ordered additions, never a compiler job.

    clang-tidy reads the database without executing its compiler. NIX_DEBUG=1
    exposes the producer's before/original/after arrays; -### keeps the native
    driver read-only. The raw native argv remains the report context identity.
    """
    result = _invoke([*argv, "-###"], env={**os.environ, "NIX_DEBUG": "1"})
    try:
        if result.returncode != 0:
            raise ValueError(f"native wrapper driver trace failed ({result.returncode})")
        return _traced_wrapper_arguments(argv, result.stdout)
    except ValueError:
        # A failed action discards its outputs, so keep the trace in Bazel's output.
        print(f"native wrapper driver trace tail:\n{_log_tail(result.stdout)}", file=sys.stderr)
        raise


def _traced_wrapper_arguments(argv: list[str], trace: str) -> list[str]:
    names = ("extra flags before", "original flags", "extra flags after")
    sections: list[list[str]] = []
    compiler: str | None = None
    in_section = False
    for line in trace.splitlines():
        if line.startswith(("extra flags", "original flags")):
            match = re.fullmatch(r"(extra flags before|original flags|extra flags after) to (\S+):", line)
            if match is None or len(sections) >= 3 or match[1] != names[len(sections)]:
                raise ValueError("unexpected native wrapper trace sections")
            # The pinned Nix wrappers name the wrapped tool they resolved to:
            # the selected LLVM Clang, or GCC for the native GCC wrapper (its
            # C++ entry is g++). Both producers emit the same section shape.
            if re.fullmatch(
                r"/nix/store/[a-z0-9]{32}-[A-Za-z0-9+._=-]+/bin/(?:clang|gcc|g\+\+|clang\+\+)", match[2]
            ) is None or (compiler is not None and match[2] != compiler):
                raise ValueError("native wrapper trace has inconsistent/non-Nix compilers")
            compiler = match[2]
            sections.append([])
            in_section = True
        elif line.startswith("  ") and in_section:
            encoded = line[2:]
            if (
                "$'" in encoded
                or '$"' in encoded
                or any(ord(character) < 32 or ord(character) == 127 for character in encoded)
            ):
                raise ValueError("unsupported native wrapper shell quoting")
            decoded = shlex.split(encoded, posix=True)
            if len(decoded) != 1:
                raise ValueError("native wrapper trace needs exactly one quoted argument per line")
            sections[-1].append(decoded[0])
        else:
            if in_section and len(sections) < 3:
                raise ValueError("interrupted native wrapper trace section")
            in_section = False
    if len(sections) != 3 or any(not section for section in sections):
        raise ValueError("missing native wrapper trace sections")
    sections = [[] if section == [""] else section for section in sections]
    if any("" in section for section in sections) or sections[1] != [*argv[1:], "-###"]:
        raise ValueError("native wrapper transformed the original compile arguments")
    return [argv[0], *sections[0], *argv[1:], *sections[2]]


# The patched apple_support entry names and the LLVM tool each one executes.
_APPLE_ENTRY_TOOLS = {"wrapped_clang": "clang", "wrapped_clang_pp": "clang++"}


def _apple_entry_arguments(argv: list[str]) -> list[str]:
    """Name the compiler that the native apple_support entry executes.

    clang-tidy finds libc++ beside the database's argv[0]. The entry lives in
    the execution root, so its own path would select the SDK's libc++ instead
    of the selected LLVM's and could read clang configuration files. Argument
    placeholders the entry expands occur only in prefix maps, which the
    frontend never consults. The raw native argv remains the context identity.
    """
    tool = _APPLE_ENTRY_TOOLS.get(PurePath(argv[0]).name) if argv else None
    if tool is None:
        raise ValueError("macOS native context does not start with the apple_support compiler entry")
    root = os.environ.get("APPLE_SUPPORT_LLVM_ROOT", "")
    if not root.startswith("/"):
        raise ValueError("APPLE_SUPPORT_LLVM_ROOT must name the absolute selected LLVM root")
    return [posixpath.join(root, "bin", tool), "--no-default-config", *argv[1:]]


_HELPER_LOCATION = ("script", "ao", "graph", "bazel_lint_action.py")


def _runtime_roots() -> tuple[Path, ...]:
    """Map analysis spellings onto the execution root and the physical checkout.

    The declared helper input is materialized at its checkout-relative path
    below the action's working directory. Its lexical spelling keeps the
    invocation alias (a mapped drive, for example), while resolving it crosses
    Bazel's execroot or sandbox links into the physical checkout; the verified
    suffix keeps each parent a checkout root. A possibly generated identity
    source cannot supply this mapping.
    """
    helper = Path(__file__)
    roots = [Path.cwd()]
    # Native Windows compares path names case-insensitively and a virtiofs
    # checkout may resolve the helper through an uppercased final path; every
    # other host keeps the exact case-sensitive spelling.
    windows = os.name == "nt"
    for spelling in (helper.absolute(), helper.resolve()):
        tail = spelling.parts[-len(_HELPER_LOCATION) :]
        if windows:
            tail = tuple(component.casefold() for component in tail)
        if tail != _HELPER_LOCATION:
            raise ValueError(f"lint action helper is not at its declared checkout path: {spelling}")
        roots.append(spelling.parents[len(_HELPER_LOCATION) - 1])
    return tuple(dict.fromkeys(roots))


_SEPARATOR = r"[/\\]"


def _spelling(path: str, *, windows: bool) -> str:
    if not windows:
        return re.escape(path.rstrip("/"))
    # LLVM uses POSIX ERE, not inline case-insensitive groups. Windows path
    # identity folds ASCII letters only; non-ASCII names remain exact.
    return "".join(
        _SEPARATOR
        if character == "/"
        else f"[{character.lower()}{character.upper()}]"
        if character.isascii() and character.isalpha()
        else re.escape(character)
        for character in path.replace("\\", "/").rstrip("/")
    )


def _ascii_lower(path: str) -> str:
    return path.translate(str.maketrans("ABCDEFGHIJKLMNOPQRSTUVWXYZ", "abcdefghijklmnopqrstuvwxyz"))


def _virtual_headers(context: dict[str, Any]) -> dict[str, str | None]:
    return {
        virtual: None if original is None else exec_path(original)
        for virtual, original in context["virtual_headers"].items()
    }


def _virtual_key(path: str) -> str | None:
    """Return the ``.../_virtual_includes/<key>/`` directory that publishes a header."""
    directory, marker, rest = path.partition("/_virtual_includes/")
    key = rest.partition("/")[0]
    return f"{directory}{marker}{key}/" if marker and key else None


def _spelling_roots(roots: tuple[Path, ...]) -> tuple[Path, ...]:
    # Clang can absolutize relative search hits through Bazel's lexical PWD.
    if sys.platform == "linux" and os.environ.get("PWD") == "/proc/self/cwd":
        alias = Path("/proc/self/cwd")
        try:
            if alias.samefile(roots[0]):
                return (*roots, alias)
        except OSError:
            pass
    return roots


def _spelling_map(
    work: Path,
    roots: tuple[Path, ...],
    declarations: list[list[str]],
    virtual_headers: dict[str, str | None],
    *,
    windows: bool,
) -> Path | None:
    """Bind visible declarations and their verified aliases, independent of search order."""
    paths: dict[str, str] = {}
    owners: dict[str, str] = {}
    for path, name in declarations:
        artifact = exec_path(path)
        spelling = exec_path(name)
        source = virtual_headers.get(artifact, artifact)
        if source is None:
            raise ValueError(f"include declaration has no checkout origin: {artifact}")
        key = _ascii_lower(spelling) if windows else spelling
        owner = owners.setdefault(key, source)
        if owner != source:
            raise ValueError(f"ambiguous include spelling {spelling}: {owner} and {source}")
        previous = paths.setdefault(source, spelling)
        if previous != spelling:
            raise ValueError(f"conflicting include spellings for {source}: {previous} and {spelling}")
        paths[artifact] = spelling
    if not paths:
        return None
    # A complete compile closure can exceed the Windows command-line limit.
    mapping = work / "spellings.json"
    _json(mapping, {"roots": [root.as_posix() for root in _spelling_roots(roots)], "paths": paths})
    return mapping


def _header_filter(
    identity: Identity, policy: dict[str, Any], roots: tuple[PurePath, ...], virtual_headers: dict[str, str | None]
) -> str:
    """Match project headers under each spelling the native include paths produce.

    Bazel include paths are execution-relative, so clang names a header as
    ``include/...``, ``./lib/...`` or a ``_virtual_includes`` symlink, while
    the roots cover absolute spellings. A virtual header qualifies through the
    folder of its checkout original; generated headers never qualify. A
    header main reports only itself. LLVM compiles the filter as a POSIX
    extended expression, so groups must not use Python-only syntax.
    """
    windows = identity.platform == "windows"
    separator = _SEPARATOR if windows else "/"
    if policy["header_filter"] is not None:
        return str(policy["header_filter"])
    if _is_fragment(identity):
        # Clang keeps lexical ../ components in included-file locations. The
        # fragment's basename line filter limits candidates; after the complete
        # attempt is validated, normalized primary locations select the file.
        return ".*"
    roots_expression = "|".join(_spelling(root.as_posix(), windows=windows) + separator for root in roots)
    prefix = rf"({roots_expression}|\.{separator})?"
    analyzer = identity.mode == "ANALYZER"
    if not analyzer and identity.main != identity.source:
        names = [identity.main, *sorted(v for v, original in virtual_headers.items() if original == identity.main)]
        return "^" + prefix + "(" + "|".join(_spelling(name, windows=windows) for name in names) + ")$"
    # Analyzer scopes include test and lint-tool headers, but must still exclude
    # generated/unowned entries in a partially qualifying virtual directory.
    folders = (
        ANALYZER_FOLDERS
        if analyzer
        else tidy_policy.RELAXED_HEADER_FOLDERS
        if identity.mode == "RELAXED"
        else tidy_policy.STRICT_HEADER_FOLDERS
    )
    folder_pattern = "(" + "|".join(_spelling(folder, windows=windows) for folder in folders) + ")" + separator
    if identity.mode == "RELAXED":
        groups = "|".join(_spelling(group, windows=windows) for group in COMPONENT_GROUPS)
        component = r"[^/\\]+" if windows else "[^/]+"
        folder_pattern = f"(({groups}){separator}{component}{separator})?{folder_pattern}"
    accepted_path = re.compile(folder_pattern)
    qualifies: dict[str, list[tuple[str, bool]]] = {}
    for virtual, original in sorted(virtual_headers.items()):
        directory = _virtual_key(virtual)
        if directory is not None:
            accepted = original is not None and accepted_path.match(original) is not None
            qualifies.setdefault(directory, []).append((virtual, accepted))
    alternatives = [folder_pattern]
    for directory, entries in qualifies.items():
        # One directory alternative keeps large header sets within Windows limits.
        if all(accepted for _, accepted in entries):
            alternatives.append(_spelling(directory, windows=windows) + separator)
        else:
            alternatives.extend(_spelling(virtual, windows=windows) + "$" for virtual, accepted in entries if accepted)
    return "^" + prefix + "(" + "|".join(alternatives) + ")"


def _report_path(
    path: str, roots: tuple[PurePath, ...], virtual_headers: dict[str, str | None], *, windows: bool
) -> str:
    """Spell a diagnostic location relative to the execution root, through virtual includes."""
    spelled = path.replace("\\", "/") if windows else path
    folded = _ascii_lower(spelled) if windows else spelled
    for root in roots:
        prefix = root.as_posix().rstrip("/") + "/"
        if folded.startswith(_ascii_lower(prefix) if windows else prefix):
            spelled = spelled[len(prefix) :]
            break
    else:
        if posixpath.isabs(spelled) or (windows and re.match(r"^[A-Za-z]:", spelled)):
            return path
    relative = posixpath.normpath(spelled)
    if original := virtual_headers.get(relative):
        return original
    if windows and "/_virtual_includes/" in (key := _ascii_lower(relative)):
        for virtual, original in virtual_headers.items():
            if _ascii_lower(virtual) == key:
                return original or relative
    return relative


def _report_output(
    text: str, roots: tuple[PurePath, ...], virtual_headers: dict[str, str | None], *, windows: bool
) -> str:
    """Keep reports independent of the sandbox that produced them.

    Analysis runs below a per-action execution root and may reach a checkout
    header through its virtual include symlink. Reports name both through the
    execution-relative checkout path, which the gate maps to the checkout.
    """
    lines = []
    for line in text.splitlines(keepends=True):
        content = line.rstrip("\r\n")
        # Echoed source may quote locations; only headers and clang's complete summary move.
        if (header := parse_diagnostic_header(content)) is not None and header.path is not None:
            start, end = 0, len(header.path)
        elif (summary := re.fullmatch(r"Error while processing (.+)\.", content)) is not None:
            start, end = summary.span(1)
        else:
            lines.append(line)
            continue
        path = _report_path(content[start:end], roots, virtual_headers, windows=windows)
        lines.append(line[:start] + path + line[end:])
    return "".join(lines)


def _fragment_output(text: str, main: str, *, windows: bool) -> str:
    """Keep selected-fragment warning blocks after path normalization.

    Errors and unlocated messages remain part of the consumer attempt. The
    caller validates the complete unfiltered log first so discarded warning
    continuations cannot hide an infrastructure failure.
    """
    expected = _ascii_lower(main) if windows else main
    skipped = False
    output = []
    for line in text.splitlines(keepends=True):
        header = parse_diagnostic_header(line)
        if header is not None and header.severity != "note":
            path = header.path
            if path is not None and windows:
                path = _ascii_lower(path)
            skipped = header.severity == "warning" and path is not None and path != expected
        if not skipped:
            output.append(line)
    return "".join(output)


def _line_filter(spellings: list[str], *, windows: bool) -> str:
    # LLVM matches suffixes literally. Only Windows treats either slash as a
    # separator; on POSIX a backslash may be part of the actual filename.
    names = dict.fromkeys(
        name
        for path in spellings
        for name in ((path, path.replace("\\", "/"), path.replace("/", "\\")) if windows else (path,))
    )
    return json.dumps([{"name": name, "lines": [[1, 2_147_483_647]]} for name in names], separators=(",", ":"))


def _includes(
    path: Path, roots: tuple[Path, ...], virtual_headers: dict[str, str | None], *, windows: bool
) -> list[str]:
    """Return the checkout files a completed analysis included, as consumer evidence."""
    if not path.is_file():
        return []
    included: set[str] = set()
    for line in path.read_text(encoding="utf-8", errors="surrogateescape").splitlines():
        # The frontend escapes each listed path like a string literal, so a
        # Windows path arrives with doubled backslashes.
        if spelled := re.sub(r"\\(.)", r"\1", line.strip()):
            relative = _report_path(spelled, roots, virtual_headers, windows=windows)
            # Generated, external and absolute system headers are not checkout files.
            if not relative.startswith(("bazel-out/", "external/", "/", "../")) and ":" not in relative:
                included.add(relative)
    return sorted(included)


def _log_tail(text: str, lines: int = 40) -> str:
    return "".join(text.splitlines(keepends=True)[-lines:])


def context_identity(context: dict[str, Any]) -> Identity:
    fields = ("schema", "argv", "virtual_headers", "header_spellings")
    return Identity.from_json({key: value for key, value in context.items() if key not in fields})


def analyze(args: argparse.Namespace) -> int:
    """Cache completed positive/negative reports; fail without a report otherwise."""
    args.report.unlink(missing_ok=True)
    policy, sdk, host, plugin = load_verified_tools(args)
    context = load_json(args.context)
    identity = context_identity(context)
    if identity.platform != sdk["platform"]:
        raise ValueError("context platform differs from the verified SDK")
    virtual_headers = _virtual_headers(context)
    native_argv = _arguments(context.get("argv"), "native argv")
    argv = _compile_arguments(identity, native_argv)
    windows = identity.platform == "windows"
    roots = _runtime_roots()
    frontend = tidy_policy.frontend_policy(
        identity.source, winui=tidy_policy.winui_compile_context(identity.source), windows=windows
    )
    analyzer = identity.mode == "ANALYZER"
    if analyzer:
        # The analyzer profile keeps its command's minimal check config; the
        # lint naming/style options never apply to clang-analyzer checks.
        checks = _analyzer_checks(policy, identity.main)
        config = "{Checks: '" + checks + "'}"
    else:
        checks = tidy_config.checks_for(identity.mode, policy["check"]) + frontend.check_suffix
    extra = [f"--extra-arg-before={argument}" for argument in (*sdk["system_arguments"], *sdk["analysis_arguments"])]
    if not windows:
        # Native -Werror would make a header-main-only compiler warning a
        # hard error; compiler diagnostics are disabled lint policy.
        extra.append("--extra-arg=-Wno-error")
    extra.extend(frontend.arguments)
    fragment = _is_fragment(identity)
    if fragment:
        # The consumer stays the main file, which only the line filter keeps
        # out. Windows can spell an included fragment with mixed separators,
        # so the filter names the file alone. Normalized primary locations
        # select the exact fragment after validating the complete attempt.
        extra.append(f"-line-filter={_line_filter([Path(identity.main).name], windows=windows)}")
    elif frontend.selected_path_only and not analyzer:
        aliases = sorted(virtual for virtual, original in virtual_headers.items() if original == identity.main)
        extra.append(f"-line-filter={_line_filter([identity.main, *aliases], windows=windows)}")
    main = str(Path(identity.source if fragment else identity.main).absolute())
    with tempfile.TemporaryDirectory(prefix=".db-", dir=args.report.parent) as temporary:
        work = Path(temporary)
        if not analyzer:
            mapping = _spelling_map(work, roots, context["header_spellings"], virtual_headers, windows=windows)
            config = tidy_config.config_for(checks, source_roots=roots, spelling_map=mapping)
        if identity.platform == "linux":
            # The wrapper replay keeps the native argv as the context identity;
            # the shared projection drops only the GCC-only producer flags that
            # the selected Clang parser must not see.
            argv = _compile_arguments(
                identity, tidy_policy.gcc_analysis_projection(_nix_wrapper_arguments(native_argv))
            )
        elif identity.platform == "macos":
            argv = _compile_arguments(identity, _apple_entry_arguments(native_argv))
        _json(work / "compile_commands.json", [{"directory": str(Path.cwd()), "file": main, "arguments": argv}])
        # The frontend lists every file it includes; ClangTool strips -MD/-MF.
        listing = work / "includes.txt"
        extra.extend(f"--extra-arg={argument}" for argument in ("-Xclang", "-header-include-file", "-Xclang", listing))
        command = [
            host,
            *plugin,
            "--quiet",
            "--use-color=false",
            *policy["clang_tidy_args"],
            f"-config={config}",
            f"-header-filter={_header_filter(identity, policy, roots, virtual_headers)}",
            *extra,
            "-p",
            str(work.absolute()),
            main,
        ]
        result = _invoke(command, env=_runtime_path_env(args.sdk, windows))
        includes = _includes(listing, roots, virtual_headers, windows=windows)
    if fragment and result.returncode == 0 and identity.main not in includes:
        raise ValueError(f"consumer {identity.source} did not include fragment {identity.main}")
    # The analyzer profile has no stale-suppression rule: its checks are not
    # the lint mode's disabled-check policy, so lint NOLINTs stay untouched.
    stale_suppressions = (
        [] if analyzer else tidy_policy.find_stale_nolint_suppressions({identity.mode: [Path(identity.main)]})
    )
    output = _report_output(result.stdout, roots, virtual_headers, windows=windows)
    if stale_suppressions and output and not output.endswith("\n"):
        output += "\n"
    output += "".join(
        f"{identity.main}:{issue.line}:1: warning: NOLINT names disabled check {issue.check} "
        "[aobus-readability-unused-suppression-style]\n"
        for issue in stale_suppressions
    )
    args.log.parent.mkdir(parents=True, exist_ok=True)
    args.log.write_text(output, encoding="utf-8")
    try:
        outcome = completed_outcome(args.log, result.returncode)
        if fragment:
            scoped = _fragment_output(output, identity.main, windows=windows)
            if scoped != output:
                output = scoped
                args.log.write_text(output, encoding="utf-8")
                outcome = completed_outcome(args.log, result.returncode)
    except ValueError:
        # A failed action discards its log, so keep the evidence in Bazel's output.
        print(f"clang-tidy exit {result.returncode}; analyzer output tail:\n{_log_tail(output)}", file=sys.stderr)
        raise
    _json(
        args.report,
        {
            "schema": 1,
            "identity": identity.as_json(),
            "outcome": outcome,
            "tool_exit": result.returncode,
            "includes": includes,
        },
    )
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    preparation = commands.add_parser("prepare")
    for name in ("output", "configuration"):
        preparation.add_argument(f"--{name}", type=Path, required=True)
    preparation.set_defaults(run=prepare)
    verification = commands.add_parser("verify")
    analysis = commands.add_parser("analyze")
    for command in (verification, analysis):
        for name in ("policy", "sdk", "tidy", "log"):
            command.add_argument(f"--{name}", type=Path, required=True)
        command.add_argument("--plugin", type=Path)
    verification.add_argument("--output", type=Path, required=True)
    verification.set_defaults(run=verify)
    for name in ("context", "verification", "report"):
        analysis.add_argument(f"--{name}", type=Path, required=True)
    analysis.set_defaults(run=analyze)
    args = parser.parse_args(argv)
    try:
        return int(args.run(args))
    except (OSError, ValueError, RuntimeError, KeyError, TypeError) as error:
        print(f"Bazel lint {args.command} failed: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
