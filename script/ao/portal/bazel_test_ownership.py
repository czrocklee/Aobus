"""Configured target identities and lexical discovery of test registrations.

bazel_validation checks the discovered sources against executable ownership
reported by the native policy aspect.
"""

from __future__ import annotations

import re
from dataclasses import dataclass
from pathlib import Path
from typing import Any

from ao.core.paths import absolute_path
from ao.portal import test_audit

REGISTERED_TEST_LABELS_FILE = "registered-test-labels.json"


@dataclass(frozen=True, order=True)
class ConfiguredTarget:
    label: str
    configuration: str


def _label(value: Any) -> str:
    if not isinstance(value, str):
        raise ValueError("ownership label must be a string")
    text: str = value.removeprefix("@@").removeprefix("@") if value.startswith(("@@//", "@//")) else value
    if not re.fullmatch(r"//[A-Za-z0-9._+~/-]*:[A-Za-z0-9._+~/-]+", text):
        raise ValueError(f"invalid first-party ownership label: {text}")
    package, name = text[2:].split(":")
    if any(part in {"", ".", "..", "..."} for path in (package, name) if path for part in path.split("/")):
        raise ValueError(f"unsafe ownership label: {text}")
    return text


def _first_party(value: Any) -> bool:
    return isinstance(value, str) and value.startswith(("//", "@//", "@@//"))


def _configuration(value: Any) -> str:
    if not isinstance(value, str) or not re.fullmatch(r"[0-9a-f]{64}", value):
        raise ValueError("configured ownership requires a full configuration checksum")
    return value


def extract_configured_targets(document: Any) -> frozenset[ConfiguredTarget]:
    """Read first-party rule identities from modern cquery --output=jsonproto.

    Keep distinct configurations of the same label. Callers must resolve
    aliases and exclude native constraint metadata before the query.
    """
    if not isinstance(document, dict) or not isinstance(document.get("results"), list):
        raise ValueError("cquery ownership evidence must contain results")
    configurations = {str(item["id"]): item for item in document.get("configurations", [])}
    result = set()
    for item in document["results"]:
        target = item["target"]
        if target.get("type") not in {"RULE", "SOURCE_FILE", "GENERATED_FILE", "PACKAGE_GROUP", "ENVIRONMENT_GROUP"}:
            raise ValueError("unknown cquery ownership target type")
        if target["type"] != "RULE":
            continue
        rule = target["rule"]
        if not _first_party(rule["name"]):
            continue
        if rule.get("ruleClass") == "alias":
            raise ValueError("configured ownership universe must exclude transparent alias nodes")
        if rule.get("ruleClass") in {"constraint_setting", "constraint_value"}:
            raise ValueError("configured ownership universe must exclude native constraint metadata")
        configuration = configurations[str(item["configurationId"])]
        identity = ConfiguredTarget(_label(rule["name"]), _configuration(configuration["checksum"]))
        if identity in result:
            raise ValueError(f"duplicate cquery configured target: {identity}")
        result.add(identity)
    if not result:
        raise ValueError("no configured first-party rules in cquery ownership evidence")
    return frozenset(result)


def discover_registration_sources(root: Path) -> dict[str, tuple[test_audit.TestCase, ...]]:
    """Reuse the lexical detector, including guarded, manual and Benchmark cases."""
    # Discovery returns paths in the shared audit spelling; relate them to the same root.
    root = absolute_path(root)
    result = {}
    for path in test_audit.discover_test_files(root):
        cases, issues = test_audit.scan_test_file(path)
        issues.extend(test_audit.registration_placement_issues(path, cases))
        if issues:
            raise ValueError("\n".join(issue.format(root) for issue in issues))
        if cases:
            result[path.relative_to(root).as_posix()] = tuple(cases)
    return result
