"""Native source roles for analysis, matching ao.policy.source_layout."""

COMPONENT_GROUPS = ["core", "app", "frontend"]
TEST_ROOTS = ["test", "testing"]

def is_test_path(path):
    """Classify a source's repository-relative short path."""
    parts = path.split("/", 3)
    return parts[0] in TEST_ROOTS or (len(parts) >= 3 and parts[0] in COMPONENT_GROUPS and parts[2] in TEST_ROOTS)
