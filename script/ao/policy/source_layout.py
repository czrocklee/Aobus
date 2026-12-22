"""Native source roles shared by checkout discovery and build actions."""

COMPONENT_GROUPS = ("core", "app", "frontend")
TEST_ROOTS = ("test", "testing")
ANALYZER_FOLDERS = ("lib", "include", *COMPONENT_GROUPS, *TEST_ROOTS, "tool/lint")
TEST_PATH_PATTERN = rf"^(({'|'.join(COMPONENT_GROUPS)})/[^/]+/)?({'|'.join(TEST_ROOTS)})/"


def is_test_path(relative: str) -> bool:
    """Classify a normalized checkout-relative path, including a test directory itself."""
    parts = relative.split("/", 3)
    return parts[0] in TEST_ROOTS or (len(parts) >= 3 and parts[0] in COMPONENT_GROUPS and parts[2] in TEST_ROOTS)
