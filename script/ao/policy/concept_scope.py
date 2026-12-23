"""Frozen concept-report scope: roots, exclusions, overload treatment, and hop chains.

The report measures public declarations and fresh native-compiler include
observations from one configured Debug or Release Bazel cohort. This
module is the denominator contract: changing a field here is a measurement
change, not a silent implementation detail.
"""

from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path

from ao.core.paths import PROJECT_ROOT

SCHEMA_VERSION = 4
REPORT_NAME = "concept-report.json"

CORE_ROOTS = ("include/ao", "core/*/include/ao")
# Platform adapters also have private include/ao trees under app/.
APPLICATION_ROOTS = tuple(
    f"app/{component}/include/ao" for component in ("desktop", "i18n", "runtime", "systemmedia", "uimodel")
)
HEADER_SUFFIXES: tuple[str, ...] = (".h", ".hh", ".hpp", ".hxx")

# Compiler-generated entities never enter the public-declaration total. Public
# callables are counted symmetrically: moving a method to a free function must
# not change the denominator merely because its owner spelling changed.
EXCLUSIONS: tuple[str, ...] = (
    "implicit declarations, including injected class names",
    "anonymous namespaces and function-local types",
    "enumerators; the enum itself is one declaration",
    "non-public class and struct members, fields, and implicit special members",
    "template pattern children of ClassTemplateDecl and FunctionTemplateDecl; the template is one declaration",
    "forward declarations of a name that also has a complete definition in the scanned set",
)

# Each overload is one callable declaration, keyed by qualified name plus
# canonical type.
OVERLOAD_TREATMENT = "each public callable overload, free function or explicit member, is one declaration"
DEPENDENCY_EDGE_TREATMENT = (
    "one edge per source overload and target public type; a member callable has an owner edge so member/free "
    "spelling is symmetric"
)

ROLE_SUFFIXES: tuple[str, ...] = (
    "Coordinator",
    "Presentation",
    "Projection",
    "Recommender",
    "Controller",
    "Formatter",
    "Lifecycle",
    "Dependencies",
    "Resolver",
    "Provider",
    "Registry",
    "Session",
    "Service",
    "Adapter",
    "Builder",
    "Catalog",
    "Context",
    "Parser",
    "Policy",
    "Reader",
    "Writer",
    "Cache",
    "Lease",
    "Model",
    "Store",
)


@dataclass(frozen=True)
class ConstructionChain:
    """One frontend leaf's construction path, counted as crossed API boundaries."""

    leaf: str
    path: str
    steps: tuple[str, ...]

    @property
    def hops(self) -> int:
        return len(self.steps)


# Keep these named leaves stable so structural changes compare the same paths.
# hops is the number of API boundaries after the leaf's translation unit.
CONSTRUCTION_CHAINS: tuple[ConstructionChain, ...] = (
    ConstructionChain(
        leaf="gtk.playback.seekSlider",
        path="frontend/linux-gtk/src/layout/component/playback/SeekSliderComponent.cpp",
        steps=(
            "registerSeekSliderComponent(ComponentRegistry&, PlaybackService&, MessageCatalog)",
            "SeekSliderComponent(PlaybackService&, MessageCatalog)",
            "SeekControlWidget(PlaybackService&, MessageCatalog)",
        ),
    ),
    ConstructionChain(
        leaf="rt.ResourceByteMemoryCache",
        path="app/runtime/include/ao/rt/resource/ResourceByteMemoryCache.h",
        steps=("ResourceByteMemoryCache(async::Runtime&, ReadBytes)",),
    ),
    ConstructionChain(
        leaf="uimodel.ActivityStatusFeedProjection",
        path="app/uimodel/src/status/activity/ActivityStatusFeedProjection.h",
        steps=("ActivityStatusFeedProjection(MessageCatalog, NotificationFeedState)",),
    ),
    ConstructionChain(
        leaf="winui.TrackListController",
        path="frontend/windows-winui/src/track/TrackListController.h",
        steps=("TrackListController(ViewService&, WorkspaceService&, Library&, TrackColumnLayouts&, MessageCatalog)",),
    ),
    ConstructionChain(
        leaf="systemmedia.SmtcBridge",
        path="app/systemmedia/include/ao/systemmedia/windows/SmtcBridge.h",
        steps=(
            "SmtcBridge::create(HWND, PlaybackService&, PlaybackActions&, ResourceByteMemoryCache&, async::Runtime&)",
        ),
    ),
)


def public_headers(root: Path = PROJECT_ROOT) -> dict[str, tuple[Path, ...]]:
    """Return sorted self-contained public headers for each measured area."""
    return {
        "core": _headers_under(root, CORE_ROOTS),
        "application": _headers_under(root, APPLICATION_ROOTS),
    }


def validate_construction_chains(root: Path = PROJECT_ROOT) -> list[str]:
    """Return missing catalog paths; an empty list means the seed set is intact."""
    missing: list[str] = []
    for chain in CONSTRUCTION_CHAINS:
        if not (root / chain.path).is_file():
            missing.append(chain.path)
    return missing


def scope_manifest(root: Path = PROJECT_ROOT) -> dict[str, object]:
    """Machine-readable denominator contract copied into every report."""
    return {
        "schemaVersion": SCHEMA_VERSION,
        "coreRoots": _public_roots(root, CORE_ROOTS),
        "applicationRoots": _public_roots(root, APPLICATION_ROOTS),
        "headerSuffixes": list(HEADER_SUFFIXES),
        "exclusions": list(EXCLUSIONS),
        "overloadTreatment": OVERLOAD_TREATMENT,
        "dependencyEdgeTreatment": DEPENDENCY_EDGE_TREATMENT,
        "dedup": "kind plus qualified name; callable declarations also include canonical type",
        "includeWeight": (
            "distinct project headers that appear in the Clang AST location graph "
            "of the header parsed as a translation unit, including the header itself, "
            "with total bytes of those files"
        ),
        "compilerIncludeFanOut": (
            "distinct first-party target-role configured native compile actions whose fresh "
            "same-compiler dependency/preprocessor pass reports the header; median and 95th "
            "percentile across the area; not last-build execution, declared/mandatory Bazel "
            "inputs, or actual rebuild triggers"
        ),
        "compilerIncludeObservation": (
            "requested configured DefaultInfo output-to-input action reachability; execution "
            "actions inventoried separately; declared aquery environment plus explicitly "
            "recorded pinned Bazel 9.2 Windows local TMP/TEMP and missing SYSTEMROOT/SYSTEMDRIVE "
            "completion from this invocation's captured client, never arbitrary ambient or "
            "server inheritance; not a sandbox/remote protocol claim; native formats may include "
            "forced, guard-skipped, and resolved include-probe dependencies"
        ),
        "constructionHops": (
            "frozen frontend leaf chains; each step is one crossed API boundary; "
            "the per-change review updates the named chain rather than an aggregate"
        ),
        "headerIncludes": "reported separately from dependency edges and never substituted for them",
    }


def _public_roots(root: Path, patterns: tuple[str, ...]) -> list[str]:
    return sorted(
        path.relative_to(root).as_posix() for pattern in patterns for path in root.glob(pattern) if path.is_dir()
    )


def _headers_under(root: Path, patterns: tuple[str, ...]) -> tuple[Path, ...]:
    files = (
        path
        for relative in _public_roots(root, patterns)
        for path in (root / relative).rglob("*")
        if path.is_file() and path.suffix in HEADER_SUFFIXES
    )
    return tuple(sorted(files))
