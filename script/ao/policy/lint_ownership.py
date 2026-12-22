"""Consumer routing and platform deferrals, shared by whole-graph and scoped lint."""

from collections.abc import Sequence
from pathlib import PurePosixPath

from ao.policy.source_layout import COMPONENT_GROUPS, TEST_ROOTS, is_test_path


def component_parts(parent: tuple[str, ...]) -> tuple[str, ...] | None:
    """Map a public/private source directory to its actual implementation component."""
    if parent[:2] == ("include", "ao"):
        return ("lib", *parent[2:])
    if parent[:4] == ("app", "include", "ao", "rt"):
        return ("app", "runtime", *parent[4:])
    if parent[:3] == ("app", "include", "ao"):
        return ("app", *parent[3:])
    if parent and parent[0] in COMPONENT_GROUPS:
        if parent[2:4] == ("include", "ao"):
            return parent[:2] + parent[5:]
        if parent[2:3] == ("src",):
            return parent[:2] + parent[3:]
        return parent
    if parent and parent[0] in ("lib", "tool", *TEST_ROOTS):
        return parent
    return None


def common_prefix(left: Sequence[str], right: Sequence[str]) -> int:
    count = 0
    for first, second in zip(left, right, strict=False):
        if first != second:
            break
        count += 1
    return count


def same_component(item: str, source: str) -> bool:
    if is_test_path(item) != is_test_path(source):
        return False
    directory = component_parts(PurePosixPath(item).parent.parts)
    return directory is not None and component_parts(PurePosixPath(source).parent.parts) == directory


def consumer_rank(item: str, owner: str, source: str) -> tuple[bool, int, str, str]:
    """Rank one consumer: same component first, then the longest shared prefix."""
    return (
        not same_component(item, source),
        -common_prefix(PurePosixPath(item).parts, PurePosixPath(source).parts),
        owner,
        source,
    )


NATIVE_PLATFORMS = ("linux", "macos", "windows")
GTK_PREFIXES = ("app/linux-gtk/", "test/linux-gtk/", "frontend/linux-gtk/")
SYSTEM_MEDIA_LINUX_PREFIXES = (
    "app/systemmedia/linux/",
    "app/include/ao/systemmedia/linux/",
    "test/systemmedia/linux/",
    "app/systemmedia/include/ao/systemmedia/linux/",
    "app/systemmedia/src/linux/",
    "app/systemmedia/test/linux/",
    "app/systemmedia/testing/linux/",
)


def platform_incompatible(path: str, platform: str) -> bool:
    """Identify native ownership by OS, not by absence of a compile command.

    The platform is explicit so the portal's ambient profile and a declared
    graph action defer exactly the same paths. Callers own their
    unknown-platform contract: this policy refuses a platform it cannot
    classify.
    """
    if platform not in NATIVE_PLATFORMS:
        raise ValueError(f"unsupported native platform: {platform}")
    parts = tuple(part.casefold() for part in PurePosixPath(path).parts)
    joined = "/".join(parts)
    test_root = parts[2:4] if parts and parts[0] in COMPONENT_GROUPS else parts[:2]
    directory = component_parts(parts[:-1]) or ()
    if len(directory) > 2 and directory[:2] == ("app", "systemmedia") and directory[2] in TEST_ROOTS:
        directory = directory[:2] + directory[3:]
    # A test owns its platform the way its subject does: FooWindowsTest.cpp
    # belongs with FooWindows.cpp.
    stem = PurePosixPath(path).stem.casefold().removesuffix("test")
    owned_by_windows = (
        parts[:2] in {("app", "windows"), ("app", "windows-winui"), ("frontend", "windows-winui")}
        or directory[:3] == ("app", "systemmedia", "windows")
        or test_root == ("test", "windows")
        or parts[:2] == ("test", "winui")
        or "wasapi" in joined
        or "win32" in joined
        or "winui" in joined
        or stem.endswith("windows")
        or joined == "tool/lint/aobusclangtidymain.cpp"
    )
    owned_by_linux = (
        joined.startswith(GTK_PREFIXES + SYSTEM_MEDIA_LINUX_PREFIXES)
        or test_root == ("test", "linux")
        or "alsa" in joined
        or "pipewire" in joined
        or stem.endswith("linux")
    )
    owned_by_macos = (
        parts[:2] in {("app", "macos-appkit"), ("frontend", "macos-appkit")}
        or directory[:3] == ("app", "systemmedia", "macos")
        or test_root == ("test", "macos")
        or parts[:2] == ("test", "macos-appkit")
        or "coreaudio" in joined
        or "corefoundation" in joined
        or stem.endswith("macos")
    )
    if platform == "linux":
        return owned_by_windows or owned_by_macos
    if platform == "windows":
        return owned_by_linux or owned_by_macos or stem.endswith("posix")
    return owned_by_windows or owned_by_linux
