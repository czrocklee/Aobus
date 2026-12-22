"""Tests for the Python lint integration runner."""

import contextlib
import io
import tempfile
import unittest
from dataclasses import replace
from pathlib import Path
from unittest import mock

from phase_support import PhaseRecorder as _PhaseRecorder

from ao.graph import lint_test
from ao.policy import lint_toolchain, tidy_config, windows_llvm_sdk
from ao.portal import build_dir

_FIX_ARGUMENT_PREFIXES = (
    "--export-fixes",
    "-export-fixes",
    "--fix-errors",
    "--fix-notes",
    "--fix",
    "-fix",
)
_TIDY_ARGUMENT_WRAPPERS = ("--tidy-arg=", "--extra-arg=")
_TEST_TOOLS = lint_test.FixtureTools(
    tidy="declared-tools/test-clang-tidy",
    flags=("-resource-dir=test-resources",),
    windows=False,
    plugin=Path("declared-tools/test-plugin"),
)


def _native_result(test: unittest.TestCase, completed):
    """Fake only the admitted native process boundary, not command selection."""

    def invoke(command, **_kwargs):
        test.assertEqual(command[0], _TEST_TOOLS.tidy)
        test.assertIn(f"-load={_TEST_TOOLS.plugin}", command)
        test.assertIn("--", command)
        assert_no_fix_arguments(test, command)
        return completed

    return invoke


def _raw_tidy_argument(token: str) -> str:
    raw = token
    while True:
        for wrapper in _TIDY_ARGUMENT_WRAPPERS:
            if raw.startswith(wrapper):
                raw = raw.removeprefix(wrapper)
                break
        else:
            return raw


def _is_fix_argument(token: str) -> bool:
    raw = _raw_tidy_argument(token)
    return any(raw == prefix or raw.startswith(f"{prefix}=") for prefix in _FIX_ARGUMENT_PREFIXES)


def assert_no_fix_arguments(test: unittest.TestCase, command: list[str]) -> None:
    """Fail if any token is a fix or export flag, including wrapped and joined forms."""
    offenders = [token for token in command if _is_fix_argument(token)]
    test.assertEqual(offenders, [])


class LintTestVerifierTest(unittest.TestCase):
    def test_fixture_discovery_uses_parent_directory_as_check_name(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            check_dir = root / "aobus-example"
            check_dir.mkdir()
            fixture = check_dir / "BasicFixture.cpp"
            fixture.touch()
            objc_fixture = check_dir / "ObjCIvarFixture.mm"
            objc_fixture.touch()
            (check_dir / "notes.txt").touch()

            self.assertEqual(
                lint_test.discover_fixtures(root),
                [lint_test.Fixture(fixture, "aobus-example"), lint_test.Fixture(objc_fixture, "aobus-example")],
            )

    def test_expectations_apply_standalone_annotations_to_the_next_line(self):
        source = """\
// POSITIVE
int bad;
int good; // NEGATIVE
"""

        expectations = lint_test.parse_expectations(source, "aobus-example")

        self.assertEqual(expectations.expected, {2: {"aobus-example"}})
        self.assertEqual(expectations.negated, {3: {"aobus-example"}})

    def test_expectations_support_named_checks(self):
        source = """\
int current; // POSITIVE
int named; // POSITIVE:aobus-other
int forbidden; // NEGATIVE:aobus-other
"""

        expectations = lint_test.parse_expectations(source, "aobus-current")

        self.assertEqual(
            expectations.expected,
            {
                1: {"aobus-current"},
                2: {"aobus-other"},
            },
        )
        self.assertEqual(expectations.negated, {3: {"aobus-other"}})
        self.assertEqual(expectations.messages, {})

    def test_positive_pipe_requires_diagnostic_text_on_the_target_line(self):
        source = """\
// POSITIVE | use starts_with() member instead of find == 0
auto positive = text.find(prefix) == 0;
int other; // POSITIVE:aobus-other | use !starts_with() member instead of find != 0
int plain; // POSITIVE
"""
        expectations = lint_test.parse_expectations(source, "aobus-example")

        self.assertEqual(
            expectations.messages,
            {
                (2, "aobus-example"): "use starts_with() member instead of find == 0",
                (3, "aobus-other"): "use !starts_with() member instead of find != 0",
            },
        )
        self.assertEqual(expectations.expected[4], {"aobus-example"})
        self.assertNotIn(4, {line for line, _alias in expectations.messages})

    def test_empty_explicit_pipe_is_a_marker_contract_error(self):
        path = Path("fixture.cpp")
        for source in (
            "// POSITIVE |\nint bad;\n",
            "// POSITIVE |   \nint bad;\n",
            "int bad; // POSITIVE:aobus-other|\n",
        ):
            with self.subTest(source=source), self.assertRaises(ValueError) as raised:
                lint_test.parse_expectations(source, "aobus-example", path=path)
            self.assertIn("empty explicit diagnostic text in POSITIVE marker", str(raised.exception))
            self.assertIn(f"{path}:", str(raised.exception))
            self.assertIn("omit '|' or provide required text", str(raised.exception))

    def test_message_assertion_fails_wrong_polarity_and_invalid_api(self):
        path = Path("/tmp/case.cpp")
        source = "// POSITIVE | use !starts_with() member instead of find != 0\nint bad;\n"
        cases = (
            f"{path}:2:1: warning: use starts_with() member instead of find == 0 [aobus-example]\n",
            f"{path}:2:1: warning: use std::starts_with instead of find != 0 [aobus-example]\n",
        )
        for output in cases:
            with self.subTest(output=output):
                errors = lint_test.verify_diagnostics({path: source}, output, "aobus-example")
                self.assertTrue(
                    any("diagnostic text mismatch" in error and "[aobus-example]" in error for error in errors)
                )
                self.assertFalse(any("missing expected diagnostic on line" in error for error in errors))
        matched = f"{path}:2:1: warning: use !starts_with() member instead of find != 0 [aobus-example]\n"
        self.assertEqual(lint_test.verify_diagnostics({path: source}, matched, "aobus-example"), [])

    def test_message_assertion_uses_the_context_header_path(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            source = root / "Source.mm"
            header = root / "Declarations.h"
            sources = {
                source: "int ok;\n",
                header: "// POSITIVE | use std::ranges::contains instead of std::ranges::find != end\nint bad;\n",
            }
            required = "use std::ranges::contains instead of std::ranges::find != end"
            wrong = f"{header}:2:1: warning: use std::ranges::find != end [aobus-example]\n"
            errors = lint_test.verify_diagnostics(sources, wrong, "aobus-example")
            self.assertTrue(
                any(str(header.resolve()) in error and "diagnostic text mismatch" in error for error in errors)
            )
            misplaced = f"{source}:2:1: warning: {required} [aobus-example]\n"
            errors = lint_test.verify_diagnostics(sources, misplaced, "aobus-example")
            self.assertTrue(
                any("missing expected diagnostic text" in error and str(header.resolve()) in error for error in errors)
            )
            matched = f"{header}:2:1: warning: {required} [aobus-example]\n"
            self.assertEqual(lint_test.verify_diagnostics(sources, matched, "aobus-example"), [])

    def test_named_alias_without_message_stays_optional(self):
        source = "int named; // POSITIVE:aobus-other | use starts_with() member instead of find == 0\n"
        self.assertEqual(
            lint_test.verify_diagnostics(
                {Path("case.cpp"): "int named; // POSITIVE:aobus-other\n"}, "", "aobus-current"
            ),
            [],
        )
        errors = lint_test.verify_diagnostics({Path("case.cpp"): source}, "", "aobus-current")
        self.assertTrue(
            any("missing expected diagnostic text" in error and "[aobus-other]" in error for error in errors)
        )
        self.assertFalse(any("missing expected diagnostic on line" in error for error in errors))

    def test_any_same_alias_warning_can_satisfy_the_required_substring(self):
        path = Path("/tmp/case.cpp")
        source = "int bad; // POSITIVE | contains\n"
        output = (
            f"{path}:1:1: warning: unrelated wording [aobus-example]\n"
            f"{path}:1:1: warning: use std::ranges::contains instead [aobus-example]\n"
        )
        self.assertEqual(lint_test.verify_diagnostics({path: source}, output, "aobus-example"), [])

    def test_negative_prose_aliases_use_the_first_word(self):
        prose = """\
// NEGATIVE: a defaulted destructor still owns cleanup through an RAII member.
// NEGATIVE: an inherited RAII base still owns cleanup for the derived value.
// NEGATIVE: an abstract lifecycle interface cannot itself be constructed as a discarded value.
// NEGATIVE: a raw pointer observes an RAII object but does not own its cleanup.
// NEGATIVE: a dependent generic parameter can be instantiated as either a value or a pointer.
// NEGATIVE: a dependent member can be instantiated as either a value or a pointer.
// NEGATIVE: a parameter carries an established lock lifetime across a call boundary.
"""
        expectations = lint_test.parse_expectations(prose, "aobus-example")
        self.assertEqual({alias for checks in expectations.negated.values() for alias in checks}, {"a", "an"})

    def test_marker_conflicts_fail_instead_of_letting_a_later_marker_pass(self):
        path = Path("/tmp/conflict.cpp")
        overlapping = (
            (
                "// POSITIVE | alpha-token\nint bad; // POSITIVE | beta-token\n",
                f"{path.resolve()}:2:1: warning: beta-token only [aobus-example]\n",
                "conflicting POSITIVE diagnostic text",
            ),
            (
                "// POSITIVE\nint bad; // NEGATIVE\n",
                f"{path.resolve()}:2:1: warning: present [aobus-example]\n",
                "conflicting POSITIVE and NEGATIVE markers",
            ),
            (
                "// NEGATIVE\nint bad; // POSITIVE\n",
                f"{path.resolve()}:2:1: warning: present [aobus-example]\n",
                "conflicting POSITIVE and NEGATIVE markers",
            ),
        )
        for source, output, fragment in overlapping:
            with self.subTest(fragment=fragment, source=source), self.assertRaises(ValueError) as raised:
                lint_test.verify_diagnostics({path: source}, output, "aobus-example")
            message = str(raised.exception)
            self.assertIn(fragment, message)
            self.assertIn(str(path.resolve()), message)
            self.assertIn("on line 2", message)

        physical = "int bad; // POSITIVE:alias-a // NEGATIVE:alias-b\n"
        with self.assertRaises(ValueError) as raised:
            lint_test.parse_expectations(physical, "aobus-example", path=Path("fixture.cpp"))
        self.assertIn("unsupported multiple lint fixture markers on one line", str(raised.exception))
        self.assertIn("fixture.cpp:1", str(raised.exception))

        distinct = "// POSITIVE:alias-a | alpha-token\nint bad; // POSITIVE:alias-b | beta-token\n"
        both = (
            f"{path.resolve()}:2:1: warning: alpha-token [alias-a]\n"
            f"{path.resolve()}:2:1: warning: beta-token [alias-b]\n"
        )
        self.assertEqual(lint_test.verify_diagnostics({path: distinct}, both, "aobus-example"), [])
        identical = "// POSITIVE | alpha-token\nint bad; // POSITIVE | alpha-token\n"
        matched = f"{path.resolve()}:2:1: warning: alpha-token [aobus-example]\n"
        self.assertEqual(lint_test.verify_diagnostics({path: identical}, matched, "aobus-example"), [])
        preserved = "// POSITIVE | alpha-token\nint bad; // POSITIVE\n"
        self.assertEqual(
            lint_test.parse_expectations(preserved, "aobus-example").messages,
            {(2, "aobus-example"): "alpha-token"},
        )
        literal = "int NEGATIVE = 1; // POSITIVE | mentions POSITIVE and // notes\n"
        expectations = lint_test.parse_expectations(literal, "aobus-example")
        self.assertEqual(expectations.expected, {1: {"aobus-example"}})
        self.assertEqual(expectations.negated, {})
        self.assertEqual(expectations.messages[(1, "aobus-example")], "mentions POSITIVE and // notes")

    def test_live_fixtures_parse(self):
        saw_message = False
        for fixture in lint_test.discover_fixtures():
            for path, source in lint_test._fixture_sources(fixture).items():
                expectations = lint_test.parse_expectations(source, fixture.check, path=path)
                self.assertTrue(all(required for required in expectations.messages.values()), path)
                saw_message = saw_message or bool(expectations.messages)
        self.assertTrue(saw_message)

    def test_diagnostic_verification_reports_missing_unexpected_and_negative_cases(self):
        source = """\
// POSITIVE
int missing;
int forbidden; // NEGATIVE
int unexpected;
"""
        output = """\
/tmp/case.cpp:3:1: warning: forbidden [aobus-example]
/tmp/case.cpp:4:1: warning: surprise [aobus-other]
"""

        self.assertEqual(
            lint_test.verify_diagnostics({Path("/tmp/case.cpp"): source}, output, "aobus-example"),
            [
                f"missing expected diagnostic on line {Path('/tmp/case.cpp').resolve()}:2: [aobus-example]",
                f"diagnostic found on explicitly NEGATIVE line {Path('/tmp/case.cpp').resolve()}:3: [aobus-example]",
                f"unexpected diagnostic on line {Path('/tmp/case.cpp').resolve()}:4: [aobus-other]",
            ],
        )

    def test_diagnostic_verification_does_not_require_other_named_checks(self):
        source = "int named; // POSITIVE:aobus-other\n"

        self.assertEqual(lint_test.verify_diagnostics({Path("case.cpp"): source}, "", "aobus-current"), [])

    def test_header_diagnostic_cannot_replace_a_source_diagnostic(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            source = Path(temp_dir) / "Source.mm"
            header = Path(temp_dir) / "Declarations.h"
            sources = {source: "// POSITIVE\nint missing;\n", header: "// NEGATIVE\nint forbidden;\n"}

            errors = lint_test.verify_diagnostics(
                sources, f"{header}:2:1: warning: wrong file [aobus-example]\n", "aobus-example"
            )

            self.assertEqual(len(errors), 2)
            self.assertIn(f"missing expected diagnostic on line {source.resolve()}:2: [aobus-example]", errors)
            self.assertIn(f"diagnostic found on explicitly NEGATIVE line {header.resolve()}:2: [aobus-example]", errors)

    def test_source_diagnostic_cannot_hide_a_forbidden_header_diagnostic(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            source = Path(temp_dir) / "Source.mm"
            header = Path(temp_dir) / "Declarations.h"
            sources = {source: "// POSITIVE\nint expected;\n", header: "// NEGATIVE\nint forbidden;\n"}
            output = "".join(f"{path}:2:1: warning: same line [aobus-example]\n" for path in sources)

            self.assertEqual(
                lint_test.verify_diagnostics(sources, output, "aobus-example"),
                [f"diagnostic found on explicitly NEGATIVE line {header.resolve()}:2: [aobus-example]"],
            )

    def test_each_file_requires_its_own_positive_diagnostic(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            source = Path(temp_dir) / "Source.mm"
            header = Path(temp_dir) / "Declarations.h"
            sources = dict.fromkeys((source, header), "// POSITIVE\nint expected;\n")
            output = f"{source}:2:1: warning: expected [aobus-example]\n"

            self.assertEqual(
                lint_test.verify_diagnostics(sources, output, "aobus-example"),
                [f"missing expected diagnostic on line {header.resolve()}:2: [aobus-example]"],
            )
            output += f"{header}:2:1: warning: expected [aobus-example]\n"
            self.assertEqual(lint_test.verify_diagnostics(sources, output, "aobus-example"), [])

    def test_diagnostic_paths_normalize_relative_and_native_absolute_spellings(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            source = root / "Source.mm"
            output = (
                "nested/../Source.mm:2:1: warning: relative [aobus-example]\n"
                f"{source.as_posix()}:2:1: warning: slash spelling [aobus-example]\n"
                f"{source}:2:1: warning: native spelling [aobus-example]\n"
                f"{root / 'other' / 'Source.mm'}:2:1: warning: different file [aobus-example]\n"
            )
            with mock.patch.object(lint_test, "PROJECT_ROOT", root):
                actual = lint_test.parse_diagnostics(output)

            self.assertEqual(
                actual,
                {
                    (source.resolve(), 2): {"aobus-example"},
                    ((root / "other/Source.mm").resolve(), 2): {"aobus-example"},
                },
            )

    def test_diagnostic_from_an_unknown_file_is_not_discarded(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            header = Path(temp_dir) / "External.h"
            errors = lint_test.verify_diagnostics(
                {Path(temp_dir) / "Source.mm": ""},
                f"{header}:2:1: warning: external [aobus-example]\n",
                "aobus-example",
            )
            self.assertEqual(errors, [f"unexpected diagnostic on line {header.resolve()}:2: [aobus-example]"])

    def test_expected_warnings_cannot_hide_untagged_compiler_errors(self):
        path = Path("fixture.cpp")
        fixture = lint_test.Fixture(path, "aobus-example")
        warning = f"{path}:1:1: warning: expected [aobus-example]\n"
        for status in (0, 1):
            for error in (
                f"{path}:2:1: error: unknown type\n",
                f"{path}:2:1: fatal error: missing header\n",
                "fixture.cpp(2,1): error: unknown type\n",
                "clang-cl: error: invalid argument\n",
                "error: invalid argument\n",
            ):
                with self.subTest(status=status, error=error):
                    result = lint_test.subprocess.CompletedProcess([], status, stdout=warning + error)
                    errors = lint_test._diagnostic_errors(fixture, {path.resolve(): "int bad; // POSITIVE\n"}, result)
                    self.assertIn("clang-tidy reported a fatal compiler diagnostic", errors)

    def test_expected_warnings_cannot_hide_a_native_tool_failure(self):
        path = Path("fixture.cpp")
        fixture = lint_test.Fixture(path, "aobus-example")
        warning = f"{path}:1:1: warning: expected [aobus-example]\n"
        source = {path.resolve(): "int value; // POSITIVE\n"}
        findings = lint_test.subprocess.CompletedProcess([], 1, stdout=warning)
        self.assertEqual(lint_test._diagnostic_errors(fixture, source, findings), ["clang-tidy exited with status 1"])

        # Warning markers cannot admit status 1, with or without an additional
        # failure banner left by an external launcher.
        failed = lint_test.subprocess.CompletedProcess([], 1, stdout=f"FAILED: {path}\n=== Failed logs ===\n{warning}")
        errors = lint_test._diagnostic_errors(fixture, source, failed)
        self.assertIn("clang-tidy exited with status 1", errors)

    def test_echoed_source_lines_are_not_compiler_errors(self):
        # clang-tidy echoes the warned source line behind an "<indent>N | " gutter; fake error headers or the
        # diagnostic tag inside that echo must not read as fatal compiler errors.
        path = Path("/tmp/case/Echoed.cpp")
        warned_line = (
            "    static int const staticValue = 1; // POSITIVE parse: error: bad "
            "fake.cpp:1:2: error: bad fake.cpp(1,2): error: bad [clang-diagnostic-error]\n"
        )
        source = (
            "// SPDX-License-Identifier: MIT\n"
            "// Copyright (c) 2024-2026 Aobus Contributors\n"
            "\n"
            "int main()\n"
            "{\n" + warned_line + "    (void)staticValue;\n"
            "    return 0;\n"
            "}\n"
        )
        fixture = lint_test.Fixture(path, "readability-identifier-naming")
        warning = (
            f"{path}:6:22: warning: invalid case style for static constant 'staticValue' "
            "[readability-identifier-naming]\n"
            "    6 |     static int const staticValue = 1; // POSITIVE parse: error: bad "
            "fake.cpp:1:2: error: bad fake.cpp(1,2): error: bad [clang-diagnostic-error]\n"
            "      |                      ^~~~~~~~~~~\n"
            "      |                      kStaticValue\n"
            "    7 |     (void)staticValue;\n"
            "      |           ~~~~~~~~~~~\n"
            "      |           kStaticValue\n"
        )
        self.assertFalse(lint_test.has_fatal_compiler_error(warning))
        self.assertFalse(lint_test.has_fatal_compiler_error(warning, tag="[clang-diagnostic-error]"))

        result = lint_test.subprocess.CompletedProcess([], 0, stdout=warning)
        errors = lint_test._diagnostic_errors(fixture, {path: source}, result)
        self.assertEqual(errors, [])

        fatals = (
            f"{path}:9:1: error: unknown type name 'ParseError' [clang-diagnostic-error]\n",
            f"{path}:9:1: fatal error: 'Missing.h' file not found [clang-diagnostic-error]\n",
            f"{path}(9,1): error: unresolved external symbol [clang-diagnostic-error]\n",
            "clang-cl: error: invalid argument\n",
            "error: invalid argument\n",
            f"{path}:9:1: error: cannot recover from 'fake.cpp:1:2: warning: bad'\n",
        )
        for fatal in fatals:
            with self.subTest(fatal=fatal.splitlines()[0]):
                self.assertTrue(lint_test.has_fatal_compiler_error(fatal))
                result = lint_test.subprocess.CompletedProcess([], 1, stdout=warning + fatal)
                errors = lint_test._diagnostic_errors(fixture, {path: source}, result)
                self.assertIn("clang-tidy reported a fatal compiler diagnostic", errors)
        self.assertTrue(
            lint_test.has_fatal_compiler_error(
                f"{path}:9:1: error: injected [clang-diagnostic-error]\n", tag="[clang-diagnostic-error]"
            )
        )

    def test_diagnostic_header_parser_reads_first_headers_at_any_severity(self):
        for line, severity in (
            ("/tmp/x.cpp:6:22: warning: invalid case style [aobus]", "warning"),
            ("C:/src/x.cpp:3:5: error: unknown type\n", "error"),
            ("C:\\src\\x.cpp(9,1): error: unresolved\n", "error"),
            ("scratch.cpp(1): fatal error C1034: no include path set\n", "fatal error"),
            ("clang-tidy.exe: error: no checks enabled\n", "error"),
            ("clang-cl: error: invalid argument\n", "error"),
            ("fatal error: 'Missing.h' file not found\n", "fatal error"),
            ("error: invalid argument\n", "error"),
            ("remark: include preprocessing note\n", "remark"),
            ("x.cpp:3:1: note: in included file\n", "note"),
        ):
            with self.subTest(line=line):
                header = lint_test.parse_diagnostic_header(line)
                self.assertIsNotNone(header, line)
                assert header is not None
                self.assertEqual(header.severity, severity)
        for line in (
            "    6 |     static int const x = 1; // parse: error: bad fake.cpp:1:2: error: bad\n",
            "      |                      ^~~~~~~~~~~\n",
            "In file included from /tmp/x.cpp:3:\n",
        ):
            with self.subTest(line=line):
                self.assertIsNone(lint_test.parse_diagnostic_header(line), line)
        # The FIRST header classifies; a message quoting another header cannot.
        header = lint_test.parse_diagnostic_header("/tmp/x.cpp:3:5: warning: quotes fake.cpp:1:2: error: bad\n")
        self.assertIsNotNone(header)
        assert header is not None
        self.assertEqual(header.severity, "warning")
        self.assertFalse(header.is_error)
        header = lint_test.parse_diagnostic_header(
            "/tmp/x.cpp:9:1: error: cannot recover from 'y.cpp:1:2: warning: fake'\n"
        )
        self.assertIsNotNone(header)
        assert header is not None
        self.assertTrue(header.is_error)
        # Of the two location grammars the header whose severity starts earliest is read,
        # so a message quoting the other form cannot win.
        for line, severity in (
            ("warning: quoting fake.cpp:1:2: error: bad\n", "warning"),
            ("fatal error: quoting fake.cpp:1:2: warning: bad\n", "fatal error"),
            ("error: quoting fake.cpp:1:2: warning: bad\n", "error"),
            ("clang-cl: warning: quoting fake.cpp:1:2: error: bad\n", "warning"),
            ("clang-cl: error: quoting fake.cpp:1:2: warning: bad\n", "error"),
            ("warning C4996: quoting fake.cpp:1:2: error: bad\n", "warning"),
            ("/repo/warning.cpp:1:2: error: bad\n", "error"),
            ("warning.cpp:1:2: error: bad\n", "error"),
            ("error.cpp(1,2): warning: bad\n", "warning"),
            ("clang-cl: warningfile.cpp:1:2: error: bad\n", "error"),
            ("x.cpp(1,2): error: quotes y.cpp:3:4: warning: bad\n", "error"),
            ("x.cpp:3:4: warning: quotes y.cpp(1,2): error: bad\n", "warning"),
        ):
            with self.subTest(line=line):
                header = lint_test.parse_diagnostic_header(line)
                self.assertIsNotNone(header, line)
                assert header is not None
                self.assertEqual(header.severity, severity)
                self.assertEqual(header.is_error, severity in ("error", "fatal error"))

    def test_diagnostic_locations_belong_to_the_first_header_not_quoted_messages(self):
        for line, location in (
            ("warning: quoted other/Table.def:1:1: warning: text", None),
            ("clang-tidy: warning: quoted other/Table.def(1,1): warning: text", None),
            ("first.cpp:2:3: warning: quoted other.cpp(4,5): error: text", "first.cpp"),
            ("first.cpp(2,3): warning: quoted other.cpp:4:5: error: text", "first.cpp"),
            (r"C:\source\Header.h(7): note: referenced here", r"C:\source\Header.h"),
        ):
            with self.subTest(line=line):
                header = lint_test.parse_diagnostic_header(line)
                self.assertIsNotNone(header)
                self.assertEqual(header.path, location)

    def test_bare_or_driver_headers_never_reinterpret_quoted_locations(self):
        # A bare warning quoting an error location is not a false failure;
        # a bare or driver error quoting a warning location fails.
        path = Path("/tmp/case/Bare.cpp")
        fixture = lint_test.Fixture(path, "aobus-example")
        source = {path: "int value; // POSITIVE\n"}
        warning = f"{path}:1:11: warning: expected [aobus-example]\nwarning: quoting fake.cpp:1:2: error: bad\n"
        findings = lint_test.subprocess.CompletedProcess([], 1, stdout=warning)
        self.assertEqual(lint_test._diagnostic_errors(fixture, source, findings), ["clang-tidy exited with status 1"])
        passed = lint_test.subprocess.CompletedProcess([], 0, stdout=warning)
        self.assertEqual(lint_test._diagnostic_errors(fixture, source, passed), [])

        fatals = (
            "error: quoting fake.cpp:1:2: warning: bad\n",
            "clang-cl: error: quoting fake.cpp:1:2: warning: bad\n",
        )
        for fatal in fatals:
            with self.subTest(fatal=fatal.strip()):
                self.assertTrue(lint_test.has_fatal_compiler_error(fatal))
                result = lint_test.subprocess.CompletedProcess([], 1, stdout=warning + fatal)
                errors = lint_test._diagnostic_errors(fixture, source, result)
                self.assertIn("clang-tidy reported a fatal compiler diagnostic", errors)

    def test_tidy_command_uses_only_verified_tools_and_the_explicit_fixture_profile(self):
        fixture = lint_test.Fixture(Path("/tmp/BasicFixture.cpp"), "aobus-example")

        command = lint_test._tidy_command(
            fixture,
            Path("unused-work"),
            "--tidy-arg=--extra-arg=-std=c++26",
            tools=_TEST_TOOLS,
        )

        self.assertEqual(command[0], _TEST_TOOLS.tidy)
        self.assertIn(f"-load={_TEST_TOOLS.plugin}", command)
        self.assertIn("--extra-arg=-std=c++26", command)
        self.assertEqual(command[command.index("--") - 1], str(fixture.path))
        self.assertEqual(command[command.index("--") + 1 :], [*_TEST_TOOLS.flags, "-x", "c++"])
        self.assertNotIn("--no-build", command)
        self.assertNotIn("ao", command)
        self.assertFalse(any(arg.startswith("--tidy-arg=") for arg in command))
        assert_no_fix_arguments(self, command)

    def test_fixture_tidy_args_define_a_parseable_warning_profile(self):
        include_dir = Path("/tmp/fixture")

        args = lint_test._fixture_tidy_args(include_dir)

        self.assertIn("--tidy-arg=--extra-arg=-Wno-error", args)
        self.assertIn("--tidy-arg=--extra-arg=-Wno-unused-variable", args)
        self.assertIn(
            f"--tidy-arg=--extra-arg=-I{lint_test.PROJECT_ROOT / 'core/utility/include'}",
            args,
        )
        self.assertIn(f"--tidy-arg=--extra-arg=-I{include_dir}", args)
        self.assertIn("--tidy-arg=--extra-arg=c++", args)
        self.assertNotIn("--tidy-arg=--extra-arg=-fblocks", args)
        self.assertFalse(any(arg.startswith("--header-filter=") for arg in args))
        assert_no_fix_arguments(self, list(args))

    def test_objective_cpp_fixture_uses_objective_cpp_language(self):
        args = lint_test._fixture_tidy_args(Path("/tmp/fixture"), "objective-c++")

        self.assertIn("--tidy-arg=--extra-arg=objective-c++", args)
        self.assertIn("--tidy-arg=--extra-arg=-fblocks", args)
        self.assertNotIn("--tidy-arg=--extra-arg=c++", args)

    def test_objective_cpp_header_diagnostics_stay_in_the_fixture_directory(self):
        include_dir = Path("/tmp/fixture [owned]")
        args = lint_test._fixture_tidy_args(include_dir, "objective-c++")
        header_filter = next(arg.removeprefix("--header-filter=") for arg in args if arg.startswith("--header-filter="))

        self.assertRegex(f"{include_dir.as_posix()}/Declarations.h", header_filter)
        self.assertNotRegex(f"{include_dir.as_posix()}-other/Declarations.h", header_filter)


class LintTestRunnerTest(unittest.TestCase):
    def test_objective_cpp_context_follows_local_headers_without_loading_unincluded_siblings(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            source = root / "Source.mm"
            first = root / "First.h"
            second = root / "Second.h"
            source.write_text('#import "First.h"\n', encoding="utf-8")
            first.write_text('#include "Second.h"\n', encoding="utf-8")
            second.write_text('#include "First.h"\nint value; // NEGATIVE\n', encoding="utf-8")
            (root / "Unincluded.h").write_text("int other; // POSITIVE\n", encoding="utf-8")

            sources = lint_test._fixture_sources(lint_test.Fixture(source, "aobus-example"))

            self.assertEqual(set(sources), {path.resolve() for path in (source, first, second)})
            self.assertEqual(lint_test.verify_diagnostics(sources, "", "aobus-example"), [])

    def test_diagnostic_stage_verifies_the_included_header_expectations(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            source = root / "Source.mm"
            header = root / "Declarations.h"
            source.write_text('#include "Declarations.h"\nint expected; // POSITIVE\n', encoding="utf-8")
            header.write_text("// NEGATIVE\nint forbidden;\n", encoding="utf-8")
            completed = lint_test.subprocess.CompletedProcess(
                [], 1, stdout=f"{header}:2:1: warning: wrong file [aobus-example]\n"
            )

            with mock.patch.object(lint_test.subprocess, "run", side_effect=_native_result(self, completed)):
                success, log = lint_test._run_diagnostic(
                    lint_test.Fixture(source, "aobus-example"),
                    root,
                    root,
                    tools=_TEST_TOOLS,
                )

            self.assertFalse(success)
            output = log.read_text(encoding="utf-8")
            self.assertIn(f"missing expected diagnostic on line {source.resolve()}:2", output)
            self.assertIn(f"explicitly NEGATIVE line {header.resolve()}:2", output)

    def test_diagnostic_stage_rejects_nonzero_tidy_exit_without_expected_output(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            fixture_path = root / "BasicFixture.cpp"
            fixture_path.write_text("int valid;\n", encoding="utf-8")
            fixture = lint_test.Fixture(fixture_path, "aobus-example")
            completed = lint_test.subprocess.CompletedProcess([], 2, stdout="clang-tidy failed\n")

            with mock.patch.object(lint_test.subprocess, "run", side_effect=_native_result(self, completed)):
                success, log = lint_test._run_diagnostic(fixture, root, root, tools=_TEST_TOOLS)

            self.assertFalse(success)
            self.assertIn("clang-tidy exited with status 2", log.read_text(encoding="utf-8"))

    def test_diagnostic_stage_accepts_zero_native_exit_for_expected_warnings(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            fixture_path = root / "BasicFixture.cpp"
            fixture_path.write_text("int bad; // POSITIVE\n", encoding="utf-8")
            fixture = lint_test.Fixture(fixture_path, "aobus-example")
            completed = lint_test.subprocess.CompletedProcess(
                [],
                0,
                stdout=f"{fixture_path}:1:1: warning: expected [aobus-example]\n",
            )

            with mock.patch.object(lint_test.subprocess, "run", side_effect=_native_result(self, completed)):
                success, log = lint_test._run_diagnostic(fixture, root, root, tools=_TEST_TOOLS)

            self.assertTrue(success)
            self.assertNotIn("clang-tidy exited", log.read_text(encoding="utf-8"))

    def test_native_diagnostic_stage_rejects_arbitrary_failures_after_all_expected_warnings(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            path = root / "BasicFixture.cpp"
            path.write_text("int first; // POSITIVE\nint second; // POSITIVE\n", encoding="utf-8")
            output = "".join(f"{path}:{line}:1: warning: expected [aobus-example]\n" for line in (1, 2))
            for status in (1, 2, 3, -6, 3221225477):
                with self.subTest(status=status):
                    result = lint_test.subprocess.CompletedProcess([], status, stdout=output)
                    with mock.patch.object(lint_test.subprocess, "run", side_effect=_native_result(self, result)):
                        success, log = lint_test._run_diagnostic(
                            lint_test.Fixture(path, "aobus-example"),
                            root,
                            root,
                            tools=_TEST_TOOLS,
                        )
                    self.assertFalse(success)
                    self.assertIn(f"clang-tidy exited with status {status}", log.read_text(encoding="utf-8"))
                    self.assertNotIn("missing expected diagnostic", log.read_text(encoding="utf-8"))

    def test_diagnostic_stage_rejects_compiler_errors_even_with_expected_warnings(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            fixture_path = root / "BasicFixture.cpp"
            fixture_path.write_text("int bad; // POSITIVE\n", encoding="utf-8")
            fixture = lint_test.Fixture(fixture_path, "aobus-example")
            completed = lint_test.subprocess.CompletedProcess(
                [],
                1,
                stdout=(
                    f"{fixture_path}:1:1: warning: expected [aobus-example]\n"
                    f"{fixture_path}:2:1: error: missing type [clang-diagnostic-error]\n"
                ),
            )

            with mock.patch.object(lint_test.subprocess, "run", side_effect=_native_result(self, completed)):
                success, log = lint_test._run_diagnostic(fixture, root, root, tools=_TEST_TOOLS)

            self.assertFalse(success)
            text = log.read_text(encoding="utf-8")
            self.assertIn("clang-tidy reported a fatal compiler diagnostic", text)
            self.assertIn("clang-tidy exited with status 1", text)

    def test_runner_requires_verified_tools_before_any_native_or_output_work(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            work = Path(temp_dir) / "work"
            with mock.patch.object(lint_test.subprocess, "run") as native:
                with self.assertRaisesRegex(TypeError, "tools"):
                    lint_test.run(work)
                with self.assertRaisesRegex(ValueError, "caller-verified FixtureTools"):
                    lint_test.run(work, tools=None)
            native.assert_not_called()
            self.assertFalse(work.exists())

    def test_compiler_error_smoke_requires_fatal_errors_but_allows_unused_code(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)

            def run_canary(command, **_kwargs):
                self.assertEqual(command[0], _TEST_TOOLS.tidy)
                self.assertIn(f"-load={_TEST_TOOLS.plugin}", command)
                name = Path(command[command.index("--") - 1]).stem
                if name == "unused-code":
                    return lint_test.subprocess.CompletedProcess(command, 0, stdout="")
                return lint_test.subprocess.CompletedProcess(
                    command,
                    1,
                    stdout=f"{name}.cpp:1:1: error: injected [clang-diagnostic-error]\n",
                )

            with mock.patch.object(lint_test.subprocess, "run", side_effect=run_canary):
                success, _log = lint_test._run_compiler_error_smoke(root, root, tools=_TEST_TOOLS)

            self.assertTrue(success)

    def test_host_environment_override_reaches_diagnostic_and_compiler_error_launches(self):
        tools = replace(_TEST_TOOLS, environment={"PATH": "sdk-runtime"})
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            fixture_path = root / "BasicFixture.cpp"
            fixture_path.write_text("int bad; // POSITIVE\n", encoding="utf-8")
            environments = []

            def run_native(command, **kwargs):
                environments.append(kwargs.get("env"))
                name = Path(command[command.index("--") - 1]).stem
                if name == "BasicFixture":
                    return lint_test.subprocess.CompletedProcess(
                        command, 0, stdout=f"{fixture_path}:1:1: warning: expected [aobus-example]\n"
                    )
                if name == "unused-code":
                    return lint_test.subprocess.CompletedProcess(command, 0, stdout="")
                return lint_test.subprocess.CompletedProcess(
                    command, 1, stdout=f"{name}.cpp:1:1: error: injected [clang-diagnostic-error]\n"
                )

            with mock.patch.object(lint_test.subprocess, "run", side_effect=run_native):
                diagnostic, _log = lint_test._run_diagnostic(
                    lint_test.Fixture(fixture_path, "aobus-example"), root, root, tools=tools
                )
                smoke, _log = lint_test._run_compiler_error_smoke(root, root, tools=tools)

            self.assertTrue(diagnostic)
            self.assertTrue(smoke)
            self.assertGreater(len(environments), 1)
            self.assertEqual(environments, [tools.environment] * len(environments))

    def test_compiler_error_smoke_rejects_crashes_and_arbitrary_failures_even_after_a_tagged_error(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            for status in (2, -6, 3221225477):
                with self.subTest(status=status):
                    result = lint_test.subprocess.CompletedProcess(
                        [], status, stdout="fixture.cpp:1:1: error: injected [clang-diagnostic-error]\n"
                    )
                    with mock.patch.object(lint_test.subprocess, "run", side_effect=_native_result(self, result)):
                        success, log = lint_test._run_compiler_error_smoke(root, root, tools=_TEST_TOOLS)
                    self.assertFalse(success)
                    self.assertIn(
                        "missing-include canary did not produce a fatal compiler diagnostic",
                        log.read_text(encoding="utf-8"),
                    )

    def test_compiler_error_smoke_rejects_a_suppressed_parse_error(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            completed = lint_test.subprocess.CompletedProcess([], 0, stdout="")

            with mock.patch.object(lint_test.subprocess, "run", side_effect=_native_result(self, completed)):
                success, log = lint_test._run_compiler_error_smoke(root, root, tools=_TEST_TOOLS)

            self.assertFalse(success)
            self.assertIn(
                "missing-include canary did not produce a fatal compiler diagnostic",
                log.read_text(encoding="utf-8"),
            )

    def test_diagnostic_stage_keeps_original_bytes_and_passes_no_fix_arguments(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            fixture_dir = root / "aobus-example"
            fixture_dir.mkdir()
            fixture_path = fixture_dir / "BasicFixture.cpp"
            fixture_path.write_text('#include "Sibling.h"\nint original; // POSITIVE\n', encoding="utf-8")
            sibling = fixture_dir / "Sibling.h"
            sibling.write_text("struct Sibling {};\n", encoding="utf-8")
            fixture = lint_test.Fixture(fixture_path, "aobus-example")
            original_bytes = fixture_path.read_bytes()
            sibling_bytes = sibling.read_bytes()
            commands = []

            def run_native(command, **_kwargs):
                self.assertEqual(command[0], _TEST_TOOLS.tidy)
                commands.append(command)
                return lint_test.subprocess.CompletedProcess(
                    command, 0, stdout=f"{fixture_path}:2:1: warning: expected [aobus-example]\n"
                )

            with mock.patch.object(lint_test.subprocess, "run", side_effect=run_native):
                success, _log = lint_test._run_diagnostic(fixture, root, root, tools=_TEST_TOOLS)

            self.assertTrue(success)
            self.assertEqual(len(commands), 1)
            assert_no_fix_arguments(self, commands[0])
            self.assertEqual(commands[0][commands[0].index("--") - 1], str(fixture_path))
            self.assertEqual(fixture_path.read_bytes(), original_bytes)
            self.assertEqual(sibling.read_bytes(), sibling_bytes)

    def test_invalid_expectations_fail_before_any_native_work(self):
        cases = (
            ("// POSITIVE |\nint bad;\n", "empty explicit diagnostic text"),
            ("// POSITIVE | alpha\nint bad; // POSITIVE | beta\n", "conflicting POSITIVE diagnostic text"),
            ("int bad; // POSITIVE // NEGATIVE\n", "unsupported multiple lint fixture markers"),
        )
        for source, fragment in cases:
            with self.subTest(fragment=fragment):
                with tempfile.TemporaryDirectory() as temp_dir:
                    root = Path(temp_dir)
                    build_dir = root / "build"
                    build_dir.mkdir()
                    fixture_path = root / "BasicFixture.cpp"
                    fixture_path.write_text(source, encoding="utf-8")
                    fixture = lint_test.Fixture(fixture_path, "aobus-example")
                    recorder = _PhaseRecorder()
                    with (
                        mock.patch.object(lint_test, "phases", recorder),
                        mock.patch.object(lint_test, "discover_fixtures", return_value=[fixture]),
                        mock.patch.object(lint_test.subprocess, "run") as run_native,
                        contextlib.redirect_stdout(io.StringIO()) as output,
                    ):
                        self.assertEqual(lint_test.run(build_dir, tools=_TEST_TOOLS, jobs=1), 1)
                    run_native.assert_not_called()
                    self.assertEqual(recorder.records, [])
                    text = output.getvalue()
                    self.assertIn(fragment, text)
                    self.assertIn(str(fixture_path.resolve()), text)
                    self.assertIn("ERROR:", text)

    def test_expectation_errors_in_mm_and_context_header_fail_before_native_work(self):
        original_discover = lint_test.discover_fixtures
        for profile in (build_dir.LINUX_PROFILE, build_dir.WINDOWS_PROFILE):
            with self.subTest(profile=profile.name), tempfile.TemporaryDirectory() as temp_dir:
                root = Path(temp_dir)
                fixture_root = root / "fixture"
                check = fixture_root / "aobus-example"
                nested = check / "nested"
                nested.mkdir(parents=True)
                (check / "Clean.cpp").write_text("int clean;\n", encoding="utf-8")
                source = check / "Source.mm"
                source.write_text('#include "nested/OnlyContext.h"\n// POSITIVE |\nint value;\n', encoding="utf-8")
                header = nested / "OnlyContext.h"
                header.write_text("// POSITIVE\nint hidden; // NEGATIVE\n", encoding="utf-8")
                build_tree = root / "build"
                build_tree.mkdir()
                recorder = _PhaseRecorder()
                with (
                    mock.patch.object(build_dir, "platform_profile", return_value=profile),
                    mock.patch.object(lint_test, "phases", recorder),
                    mock.patch.object(
                        lint_test,
                        "discover_fixtures",
                        side_effect=lambda fixture_dir=fixture_root: original_discover(fixture_dir),
                    ),
                    mock.patch.object(lint_test, "_windows_fixture_tools") as fixture_tools,
                    mock.patch.object(lint_test.subprocess, "run") as run_native,
                    contextlib.redirect_stdout(io.StringIO()) as output,
                ):
                    self.assertEqual(
                        lint_test.run(
                            build_tree, tools=replace(_TEST_TOOLS, windows=profile.name == "windows"), jobs=1
                        ),
                        1,
                    )
                run_native.assert_not_called()
                fixture_tools.assert_not_called()
                self.assertEqual(recorder.records, [])
                text = output.getvalue()
                self.assertIn(f"{source.resolve()}:2", text)
                self.assertIn("empty explicit diagnostic text", text)
                self.assertIn(f"{header.resolve()}:2", text)
                self.assertIn("conflicting POSITIVE and NEGATIVE markers", text)
                self.assertNotIn("no compatible lint fixtures selected", text)
                self.assertNotIn("=== Diagnostic Verification", text)

    def test_direct_diagnostic_run_raises_on_conflicting_expectations(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            fixture_path = root / "BasicFixture.cpp"
            fixture_path.write_text("// POSITIVE | alpha\nint bad; // POSITIVE | beta\n", encoding="utf-8")
            with mock.patch.object(lint_test.subprocess, "run") as native:
                with self.assertRaises(ValueError) as raised:
                    lint_test._run_diagnostic(
                        lint_test.Fixture(fixture_path, "aobus-example"),
                        root,
                        root,
                        tools=_TEST_TOOLS,
                    )
            native.assert_not_called()
            self.assertIn("conflicting POSITIVE diagnostic text", str(raised.exception))
            self.assertIn(str(fixture_path.resolve()), str(raised.exception))

    def test_runner_aggregates_all_stages_and_removes_only_successful_temporary_workspace(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            build_dir = Path(temp_dir) / "work"
            build_dir.mkdir()
            fixture_path = Path(temp_dir) / "BasicFixture.cpp"
            fixture_path.write_text("int original;\n", encoding="utf-8")
            fixture = lint_test.Fixture(fixture_path, "aobus-example")
            result_log = Path(temp_dir) / "case.log"
            result_log.touch()

            with (
                mock.patch.object(lint_test, "discover_fixtures", return_value=[fixture]),
                mock.patch.object(lint_test, "_run_diagnostic", return_value=(True, result_log)) as run_diagnostic,
                mock.patch.object(lint_test, "_run_source_policy_smoke", return_value=(True, result_log)),
                mock.patch.object(lint_test, "_run_compiler_error_smoke", return_value=(True, result_log)),
                mock.patch.object(lint_test.shutil, "rmtree") as remove_tree,
                contextlib.redirect_stdout(io.StringIO()),
            ):
                self.assertEqual(lint_test.run(build_dir, tools=_TEST_TOOLS, jobs=1), 0)

            run_diagnostic.assert_called_once_with(fixture, build_dir, mock.ANY, tools=_TEST_TOOLS)
            remove_tree.assert_called_once()

    def test_caller_owned_outputs_and_all_stage_logs_survive_completed_success_or_failure(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            source = root / "Fixture.cpp"
            source.write_bytes(b"int clean;\n")
            fixture = lint_test.Fixture(source, "aobus-example")
            stage_logs = []
            for name in ("diagnostic", "policy", "compiler"):
                path = root / (name + ".log")
                path.write_text(name + " evidence\n", encoding="utf-8")
                stage_logs.append(path)
            for failed_stage in (None, "diagnostic", "policy", "compiler"):
                with self.subTest(failed_stage=failed_stage):
                    work = root / str(failed_stage)
                    aggregate = work / "suite.log"
                    with (
                        mock.patch.object(lint_test, "discover_fixtures", return_value=[fixture]),
                        mock.patch.object(
                            lint_test, "_run_diagnostic", return_value=(failed_stage != "diagnostic", stage_logs[0])
                        ) as diagnostic,
                        mock.patch.object(
                            lint_test,
                            "_run_source_policy_smoke",
                            return_value=(failed_stage != "policy", stage_logs[1]),
                        ) as policy,
                        mock.patch.object(
                            lint_test,
                            "_run_compiler_error_smoke",
                            return_value=(failed_stage != "compiler", stage_logs[2]),
                        ) as compiler,
                        mock.patch.object(lint_test.shutil, "rmtree") as remove,
                        contextlib.redirect_stdout(io.StringIO()),
                    ):
                        self.assertEqual(
                            lint_test.run(root / "unused", tools=_TEST_TOOLS, work=work, log=aggregate),
                            int(failed_stage is not None),
                        )
                    self.assertTrue(work.is_dir())
                    remove.assert_not_called()
                    diagnostic.assert_called_once()
                    policy.assert_called_once()
                    compiler.assert_called_once()
                    retained = aggregate.read_text(encoding="utf-8")
                    for name, path in zip(("diagnostic", "policy", "compiler"), stage_logs, strict=True):
                        self.assertEqual(path.read_text(encoding="utf-8"), name + " evidence\n")
                        self.assertIn(name + " evidence\n", retained)
                    self.assertIn("TESTS PASSED" if failed_stage is None else "TESTS FAILED", retained)
                    self.assertEqual(source.read_bytes(), b"int clean;\n")


class WindowsLintFixtureTest(unittest.TestCase):
    def setUp(self):
        self.version, _, self.required_files = windows_llvm_sdk.read_manifest(windows_llvm_sdk.MANIFEST)
        temporary = tempfile.TemporaryDirectory(prefix="aobus windows fixtures ")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.build = self.root / "work"
        self.sdk = self.root / "LLVM SDK"
        self.build.mkdir()
        self.host = self.root / "declared-tools/AobusClangTidy.exe"
        self.host.parent.mkdir(parents=True)
        self.host.touch()
        for relative in self.required_files:
            path = self.sdk / relative
            path.parent.mkdir(parents=True, exist_ok=True)
            path.touch()
        self.includes = [self.root / "MSVC include", self.root / "Windows SDK include"]
        for path in self.includes:
            path.mkdir()
        for patcher in (
            mock.patch.object(build_dir, "platform_profile", return_value=build_dir.WINDOWS_PROFILE),
            mock.patch.dict(
                lint_test.os.environ,
                {"INCLUDE": ";".join(map(str, self.includes)), "CXX": "ambient-g++", "PATH": "ambient-tools"},
                clear=True,
            ),
        ):
            patcher.start()
            self.addCleanup(patcher.stop)

    def verified_context(self) -> lint_toolchain.TidyToolchain:
        return lint_toolchain.TidyToolchain(
            clang_tidy=str(self.host),
            plugin=None,
            resource_dir=self.sdk / "lib" / "clang" / "22",
            expected_llvm_version=self.version,
            sdk_root=self.sdk,
        )

    def test_tools_use_only_configured_static_host_sdk_and_exact_vs_includes(self):
        tools = lint_test._windows_fixture_tools(self.build, self.verified_context())
        self.assertEqual(tools.tidy, str(self.host))
        self.assertFalse(hasattr(tools, "compiler"))
        resource = self.sdk / "lib/clang/22"
        self.assertIn(f"/clang:-resource-dir={resource}", tools.flags)
        self.assertIn("/X", tools.flags)
        self.assertEqual(
            [flag for flag in tools.flags if flag.startswith("/imsvc")],
            [f"/imsvc{resource / 'include'}", *(f"/imsvc{path}" for path in self.includes)],
        )
        self.assertNotIn("ambient-g++", " ".join(tools.flags))
        self.assertNotIn("g++", tools.flags)

    def test_missing_declared_host_never_selects_other_configurations_sdk_tidy_or_unix_plugin(self):
        self.host.unlink()
        (self.host.parent / "libAobusLintPlugin.so").touch()
        for config in ("Debug", "Release"):
            path = self.host.parent / config / self.host.name
            path.parent.mkdir()
            path.touch()
        source = self.root / "Fixture.cpp"
        source.write_bytes(b"int clean;\n")
        fixture = lint_test.Fixture(source, "aobus-example")
        tools = lint_test._windows_fixture_tools(self.build, self.verified_context())

        def missing_host(command, **_kwargs):
            self.assertEqual(command[0], str(self.host))
            self.assertFalse(any("load=" in argument for argument in command))
            raise FileNotFoundError("declared host disappeared")

        for config in ("both", "Release only"):
            if config == "Release only":
                (self.host.parent / "Debug" / self.host.name).unlink()
            with (
                self.subTest(config=config),
                mock.patch.object(
                    lint_test.subprocess,
                    "run",
                    side_effect=missing_host,
                ) as native,
            ):
                with self.assertRaisesRegex(FileNotFoundError, "declared host disappeared"):
                    lint_test._run_diagnostic(fixture, self.build, self.root, tools=tools)
            native.assert_called_once()
        self.assertEqual(source.read_bytes(), b"int clean;\n")

    def test_the_windows_suite_requires_a_prepared_toolchain_context(self):
        context = self.verified_context()
        for field in ("expected_llvm_version", "resource_dir", "sdk_root"):
            with self.subTest(field=field), self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()):
                lint_test._windows_fixture_tools(self.build, replace(context, **{field: None}))
        with mock.patch.object(lint_test.subprocess, "run") as native, self.assertRaisesRegex(TypeError, "tools"):
            lint_test.run(self.build)
        native.assert_not_called()

    def test_compiler_tolerant_include_shapes_follow_the_compiler_search(self):
        # Native cl.exe accepts trailing semicolons, empty segments, and absent
        # directories; the fixture tools mirror that search, preserving
        # nonempty order, instead of a directory policy.
        for label, value in (
            ("trailing semicolon", ";".join(map(str, self.includes)) + ";"),
            ("empty middle entry", f"{self.includes[0]};;{self.includes[1]}"),
            ("stale directory", f"{self.includes[0]};{self.root / 'missing'}"),
        ):
            with self.subTest(label=label), mock.patch.dict(lint_test.os.environ, {"INCLUDE": value}):
                tools = lint_test._windows_fixture_tools(self.build, self.verified_context())
            expected = [entry for entry in value.split(";") if entry.strip()]
            resource = self.sdk / "lib/clang/22"
            self.assertEqual(
                [flag for flag in tools.flags if flag.startswith("/imsvc")],
                [f"/imsvc{resource / 'include'}", *(f"/imsvc{entry}" for entry in expected)],
            )

    def test_verified_toolchain_context_supplies_the_fixture_tools(self):
        context = self.verified_context()
        # An unrelated scratch directory cannot select a different SDK/host.
        # The verified context, not output-directory discovery, owns the tools.
        unrelated_work = self.root / "unrelated work"
        tools = lint_test._windows_fixture_tools(unrelated_work, context)
        self.assertEqual(tools.tidy, str(self.host))
        self.assertIn(f"/clang:-resource-dir={self.sdk / 'lib/clang/22'}", tools.flags)
        self.assertFalse(hasattr(tools, "compiler"))
        for relative in self.required_files:
            (self.sdk / relative).unlink()
            with (
                self.subTest(relative=relative),
                self.assertRaises(SystemExit),
                contextlib.redirect_stderr(io.StringIO()),
            ):
                lint_test._windows_fixture_tools(self.build, context)
            (self.sdk / relative).touch()

    def test_run_uses_preconstructed_verified_tools_without_reselecting_a_host(self):
        tools = lint_test._windows_fixture_tools(self.build, self.verified_context())
        fixture_path = self.root / "Basic.cpp"
        fixture_path.write_text("int clean;\n", encoding="utf-8")
        fixture = lint_test.Fixture(fixture_path, "aobus-example")
        log = self.root / "case.log"
        log.touch()
        with (
            mock.patch.object(lint_test, "discover_fixtures", return_value=[fixture]),
            mock.patch.object(lint_test, "_windows_fixture_tools") as fixture_tools,
            mock.patch.object(lint_test, "_run_diagnostic", return_value=(True, log)) as run_diagnostic,
            mock.patch.object(lint_test, "_run_source_policy_smoke", return_value=(True, log)),
            mock.patch.object(lint_test, "_run_compiler_error_smoke", return_value=(True, log)),
            contextlib.redirect_stdout(io.StringIO()),
        ):
            self.assertEqual(lint_test.run(self.build, tools=tools, jobs=1), 0)
        fixture_tools.assert_not_called()
        self.assertEqual(run_diagnostic.call_args.kwargs["tools"], tools)

    def test_native_fixture_command_has_fixed_cl_flags_shared_config_and_no_load(self):
        tools = lint_test._windows_fixture_tools(self.build, self.verified_context())
        fixture = lint_test.Fixture(self.root / "fixture.h", "aobus-example")
        command = lint_test._tidy_command(
            fixture,
            self.build,
            "--tidy-arg=--extra-arg=-std=c++26",
            *lint_test._fixture_tidy_args(self.root, windows=True),
            tools=tools,
        )
        self.assertEqual(command[0], str(self.host))
        self.assertEqual(command[command.index("--") - 1], str(fixture.path))
        self.assertEqual(command[command.index("--") + 1 :], list(tools.flags))
        self.assertIn("--extra-arg=-std=c++26", command)
        assert_no_fix_arguments(self, command)
        self.assertIn("--extra-arg=/clang:-std=c++26", command)
        self.assertIn(f"--extra-arg=/I{lint_test.PROJECT_ROOT / 'core/utility/include'}", command)
        self.assertIn("--extra-arg=/WX-", command)
        self.assertIn(f"-config={tidy_config.config_for(tidy_config.checks_for('STRICT', 'aobus-example'))}", command)
        self.assertFalse(any("load=" in argument or "tidy-arg=" in argument for argument in command))

    def test_windows_fixture_config_matches_the_portal_strict_policy(self):
        tools = lint_test._windows_fixture_tools(self.build, self.verified_context())
        # The portal runs explicit fixtures as STRICT; a check disabled there
        # must stay disabled for the direct host.
        for check in ("aobus-modernize-braced-initialization", "modernize-use-auto"):
            fixture = lint_test.Fixture(self.root / "fixture.cpp", check)
            command = lint_test._tidy_command(fixture, self.build, tools=tools)
            expected = tidy_config.config_for(tidy_config.checks_for("STRICT", check))
            self.assertIn(f"-config={expected}", command)
        self.assertIn("-modernize-use-auto", tidy_config.checks_for("STRICT", "modernize-use-auto").split(","))

    def test_direct_host_requires_zero_exit_even_after_all_expected_warnings(self):
        path = self.root / "Diagnostic.cpp"
        path.write_text("int first; // POSITIVE\nint second; // POSITIVE\n", encoding="utf-8")
        output = "".join(f"{path}:{line}:1: warning: expected [aobus-example]\n" for line in (1, 2))
        tools = lint_test._windows_fixture_tools(self.build, self.verified_context())
        for status in (0, 1, 2, 3, -6, -1073741819, 3221225477, 1073741845):
            with self.subTest(status=status):
                result = lint_test.subprocess.CompletedProcess([], status, stdout=output)

                def invoke(command, result=result, **_kwargs):
                    self.assertEqual(command[0], str(self.host))
                    self.assertEqual(command[command.index("--") + 1 :], list(tools.flags))
                    return result

                with mock.patch.object(lint_test.subprocess, "run", side_effect=invoke):
                    success, log = lint_test._run_diagnostic(
                        lint_test.Fixture(path, "aobus-example"), self.build, self.root, tools=tools
                    )
                self.assertEqual(success, status == 0)
                text = log.read_text(encoding="utf-8")
                self.assertNotIn("missing expected diagnostic", text)
                if status:
                    self.assertIn(f"clang-tidy exited with status {status}", text)

    def test_native_runner_runs_the_diagnostic_stage_and_accounts_for_mm(self):
        fixtures = []
        for name, source in (
            ("Diagnostic.h", "int bad; // POSITIVE\n"),
            ("Plain.cpp", "int original;\n"),
            ("Deferred.mm", "int value;\n"),
        ):
            path = self.root / name
            path.write_text(source, encoding="utf-8")
            fixtures.append(lint_test.Fixture(path, "aobus-example"))
        log = self.root / "case.log"
        log.touch()
        with (
            mock.patch.object(lint_test, "discover_fixtures", return_value=fixtures),
            mock.patch.object(lint_test, "_run_diagnostic", return_value=(True, log)) as diagnostic,
            mock.patch.object(lint_test, "_run_source_policy_smoke", return_value=(True, log)),
            mock.patch.object(lint_test, "_run_compiler_error_smoke", return_value=(True, log)) as compiler,
            contextlib.redirect_stdout(io.StringIO()) as output,
        ):
            self.assertEqual(
                lint_test.run(
                    self.build, tools=lint_test._windows_fixture_tools(self.build, self.verified_context()), jobs=1
                ),
                0,
            )
        self.assertEqual([call.args[0] for call in diagnostic.call_args_list], fixtures[:2])
        self.assertIn("tools", diagnostic.call_args.kwargs)
        compiler.assert_called_once()
        self.assertIn("[DEFER] aobus-example/Deferred.mm", output.getvalue())
        self.assertIn("2 selected, 1 Objective-C++ deferred (not tested)", output.getvalue())

    def test_valid_objective_cpp_only_suite_is_incompatible_without_native_work(self):
        fixture_root = self.root / "fixtures"
        check = fixture_root / "aobus-example"
        check.mkdir(parents=True)
        (check / "Only.mm").write_text("int value; // NEGATIVE\n", encoding="utf-8")
        original_discover = lint_test.discover_fixtures
        tools = lint_test._windows_fixture_tools(self.build, self.verified_context())
        with (
            mock.patch.object(
                lint_test,
                "discover_fixtures",
                side_effect=lambda fixture_dir=fixture_root: original_discover(fixture_dir),
            ),
            mock.patch.object(lint_test, "_windows_fixture_tools") as fixture_tools,
            mock.patch.object(lint_test, "_run_diagnostic") as diagnostic,
            mock.patch.object(lint_test.subprocess, "run") as run_native,
            contextlib.redirect_stdout(io.StringIO()) as output,
        ):
            self.assertEqual(lint_test.run(self.build, tools=tools, jobs=1), 1)
        run_native.assert_not_called()
        fixture_tools.assert_not_called()
        diagnostic.assert_not_called()
        text = output.getvalue()
        self.assertIn("[DEFER] aobus-example/Only.mm", text)
        self.assertIn("0 selected, 1 Objective-C++ deferred (not tested)", text)
        self.assertIn("ERROR: no compatible lint fixtures selected", text)


if __name__ == "__main__":
    unittest.main()
