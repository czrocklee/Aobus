"""Coverage regressions for wrong or silently incomplete line measurements."""

import contextlib
import gzip
import hashlib
import importlib.util
import io
import json
import os
import re
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest import mock

from ao.__main__ import main
from ao.core.bazel_native import BazelWorkspaceError
from ao.core.paths import PROJECT_ROOT
from ao.portal import bazel_attempt, bazel_coverage, bazel_test_ownership, build_env
from ao.portal.measurements import CoverageRequest

_SPEC = importlib.util.spec_from_file_location("aobus_coverage_collector", PROJECT_ROOT / "bazel/coverage/collect.py")
assert _SPEC is not None and _SPEC.loader is not None
collector = importlib.util.module_from_spec(_SPEC)
_SPEC.loader.exec_module(collector)

# Exact LLVM B11* bytes retained from a native zero-function translation unit.
_ZERO_FUNCTION_NOTES = bytes.fromhex("6f6e6367 2a313142 ffffffff 01000000 2e000000 00000000 00000000 00000000")
_ZERO_FUNCTION_PROFILE = bytes.fromhex(
    "61646367 2a313142 ffffffff 000000a1 02000000 01000000 00000000 00000000 00000000"
)


def _file(root, name, text):
    path = root / name
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")
    return path


class CollectionFixture:
    def __init__(self, root):
        self.root = root / "execroot"
        self.coverage = root / "coverage"
        self.coverage.mkdir()
        self.output = root / "outputs/aobus-coverage"
        self.output.mkdir(parents=True)
        self.tool = _file(root, "llvm-cov", "selected LLVM reader")
        self.manifest = self.root / "manifest.txt"
        self.source = _file(self.root, "app/runtime/src/Value.cpp", "int value() {\n  return 3;\n}\n")
        self.environment = {
            "AOBUS_COVERAGE_ATTEMPT": "run-fixture",
            "AOBUS_COVERAGE_COMPILER": "clang",
            "TEST_TARGET": "//test:fixture",
        }
        self.notes = []
        self.line_hits = 3

    def add(self, name, *, data=True):
        relative = Path("bazel-out/dbg/bin/test/_objs/fixture") / (name + ".gcno")
        notes = self.root / relative
        notes.parent.mkdir(parents=True, exist_ok=True)
        notes.write_bytes(b"oncg408*samenotes")
        self.notes.append(relative.as_posix())
        self.manifest.write_text("\n".join(["app/runtime/src/Value.cpp", *self.notes]) + "\n", encoding="utf-8")
        profile = self.coverage / self.root.relative_to(self.root.anchor) / relative.with_suffix(".gcda")
        if data:
            profile.parent.mkdir(parents=True, exist_ok=True)
            profile.write_bytes(b"adcg408*samecounters")
        return notes, profile

    def reader(self, argv, **kwargs):
        if argv == [str(self.tool), "gcov", "--version"]:
            return subprocess.CompletedProcess(argv, 0, "LLVM version 23.1.3\n", "")
        pair = Path(kwargs["cwd"])
        if argv != [str(self.tool), "gcov", "-i", "-o", str(pair), str(pair / "object.gcda")]:
            raise AssertionError(f"unexpected gcov command: {argv}")
        _file(
            pair,
            "Value.cpp.gcov",
            f"file:app/runtime/src/Value.cpp\nfunction:1,2,value\nlcount:1,0\nlcount:2,{self.line_hits}\n",
        )
        return subprocess.CompletedProcess(argv, 0, "", "")

    def collect(self, reader=None):
        with mock.patch.object(collector.subprocess, "run", side_effect=reader or self.reader):
            collector.collect(self.root, self.coverage, self.manifest, self.tool, self.output, self.environment)
        return bazel_coverage.parse_lcov((self.output / "coverage.lcov").read_text(encoding="utf-8"))

    def archive(self, path):
        _file(self.output, "test.json", json.dumps({"attempt": self.environment["AOBUS_COVERAGE_ATTEMPT"], "exit": 0}))
        path.parent.mkdir(parents=True, exist_ok=True)
        with zipfile.ZipFile(path, "w") as archive:
            for source in self.output.iterdir():
                entries = source.rglob("*") if source.is_dir() else (source,)
                for entry in entries:
                    if entry.is_file():
                        archive.write(entry, entry.relative_to(self.output.parent))


class StrictCollectionTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="aobus-coverage-")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name).resolve()
        self.fixture = CollectionFixture(self.root)

    def test_generated_gperf_locations_do_not_count_as_authored_lines(self):
        # GCC attributed generated lookup code outside the DSL's line bounds.
        dsl = "core/media/src/file/mp4/AtomDispatch.gperf"
        _file(self.fixture.root, dsl, "entry\n" * 32)
        document = {
            "format_version": "2",
            "files": [
                {"file": dsl, "lines": [{"line_number": 64, "count": 0}]},
                {"file": "app/runtime/src/Value.cpp", "lines": [{"line_number": 2, "count": 3}]},
            ],
        }
        data, identities = collector.gcov_json(json.dumps(document), self.fixture.root, {})
        self.assertEqual(
            bazel_coverage.production_report([data], identities, self.fixture.root),
            {"app/runtime/src/Value.cpp": {2: 3}},
        )

    def test_gcc_and_llvm_keep_test_counters_but_hash_only_authored_production_sources(self):
        authored = self.root / "checkout"
        private = "core/lmdb/src/detail/Value.h"
        frontend = "frontend/cli/src/Main.cpp"
        alias = "bazel-out/dbg/bin/core/lmdb/_virtual_includes/private_headers/lmdb/detail/Value.h"
        support = "bazel-out/dbg/bin/app/runtime/_virtual_includes/support/Fixture.h"
        mappings = {alias: private, support: "app/runtime/testing/Fixture.h"}
        header = _file(authored, private, "inline int value() { return 0; }\n")
        main = _file(authored, frontend, "int main() { return 0; }\n")
        _file(self.fixture.root, frontend, "not the authored view\n")
        tests = ("test/Test.cpp", "testing/Main.cpp", "core/lmdb/test/ValueTest.cpp", "frontend/cli/testing/Helper.cpp")
        records = {alias: 0, frontend: 2, support: 4, **dict.fromkeys(tests, 3)}
        gcc = {
            "format_version": "2",
            "files": [{"file": name, "lines": [{"line_number": 1, "count": hits}]} for name, hits in records.items()],
        }
        llvm = "".join(f"file:{name}\nlcount:1,{hits}\n" for name, hits in records.items())
        for parse, report in ((collector.gcov_json, json.dumps(gcc)), (collector.intermediate, llvm)):
            with self.subTest(reader=parse.__name__):
                lines, identities = parse(report, self.fixture.root, mappings, authored_root=authored)
                self.assertEqual(identities, {private: collector.digest(header), frontend: collector.digest(main)})
                production = {private: {1: 0}, frontend: {1: 2}}
                self.assertEqual(
                    lines, production | {"app/runtime/testing/Fixture.h": {1: 4}} | {name: {1: 3} for name in tests}
                )
                self.assertEqual(bazel_coverage.production_report([lines], identities, authored), production)

    def test_removed_source_roots_are_not_authored_namespaces(self):
        for name in ("lib/audio/Player.cpp", "include/ao/audio/Player.h"):
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, "unknown relative coverage source"):
                collector.source_name(self.fixture.root, name, {})

    def test_test_only_gcov_input_still_requires_valid_line_counters(self):
        gcc = {
            "format_version": "2",
            "files": [{"file": "testing/Helper.cpp", "lines": [{"line_number": 1, "count": -1}]}],
        }
        with self.assertRaisesRegex(ValueError, "malformed gcov JSON line"):
            collector.gcov_json(json.dumps(gcc), self.fixture.root, {})
        with self.assertRaisesRegex(ValueError, "malformed line record"):
            collector.intermediate("file:app/runtime/test/Case.cpp\nlcount:1,-1\n", self.fixture.root, {})

    def test_gcc_parent_relative_header_spelling_keeps_the_authored_line(self):
        reported = "app/runtime/include/ao/rt/completion/../TrackField.h"
        canonical = "app/runtime/include/ao/rt/TrackField.h"
        _file(self.fixture.root, canonical, "inline int field() { return 0; }\n")
        document = {"format_version": "2", "files": [{"file": reported, "lines": [{"line_number": 1, "count": 0}]}]}
        strict, identities = collector.gcov_json(json.dumps(document), self.fixture.root, {})
        stock = bazel_coverage.parse_lcov(f"SF:{reported}\nDA:1,0\nend_of_record\n")
        expected = {canonical: {1: 0}}
        self.assertEqual(strict, expected)
        self.assertEqual(
            bazel_coverage.production_report([stock], identities, self.fixture.root, normalize_authored_parents=True),
            expected,
        )

    def test_gcc_zero_hit_header_line_survives_merging_two_profiles(self):
        fixture = self.fixture
        fixture.tool = _file(self.root, "gcov", "selected GCC reader")
        fixture.environment["AOBUS_COVERAGE_COMPILER"] = "gcc"
        header = "core/audio/include/ao/audio/Value.h"
        _file(fixture.root, header, "inline int value(int n) {\n  if (n) return 1;\n  return 0;\n}\n")
        alias = "bazel-out/dbg/bin/_virtual_includes/value/Value.h"
        standard = _file(self.root, "standard-mappings.txt", f"{alias}:{header}\n")
        fixture.environment["COVERAGE_REPORTED_TO_ACTUAL_SOURCES_FILE"] = str(standard)
        for name in ("first", "second"):
            notes, profile = fixture.add(name)
            notes.write_bytes(bytes.fromhex("6f6e6367 2a323642 ffffffff") + b"notes")
            profile.write_bytes(bytes.fromhex("61646367 2a323642 ffffffff") + b"counters")

        def reader(argv, **kwargs):
            if argv == [str(fixture.tool), "--version"]:
                return subprocess.CompletedProcess(argv, 0, "gcov (GCC) 16.2.0\nJSON format version: 2\n", "")
            pair = Path(kwargs["cwd"])
            self.assertEqual(argv, [str(fixture.tool), "--json-format", "-o", str(pair), str(pair / "object.gcda")])
            report = {
                "format_version": "2",
                "files": [{"file": alias, "lines": [{"line_number": 2, "count": 1}, {"line_number": 3, "count": 0}]}],
            }
            (pair / "object.gcov.json.gz").write_bytes(gzip.compress(json.dumps(report).encode()))
            return subprocess.CompletedProcess(argv, 0, "", "")

        self.assertEqual(fixture.collect(reader), {header: {2: 2, 3: 0}})

    def test_unlinked_archive_notes_do_not_block_an_observed_profile(self):
        self.fixture.add("linked")
        self.fixture.add("unlinked", data=False)
        self.assertEqual(self.fixture.collect(), {"app/runtime/src/Value.cpp": {1: 0, 2: 3}})

    def test_zero_function_profile_does_not_discard_the_measured_profile(self):
        fixture = self.fixture
        fixture.add("a-measured")
        notes, profile = fixture.add("b-zero-functions")
        notes.write_bytes(_ZERO_FUNCTION_NOTES)
        profile.write_bytes(_ZERO_FUNCTION_PROFILE)

        def reader(argv, **kwargs):
            result = fixture.reader(argv, **kwargs)
            if "profile-00001" in str(kwargs.get("cwd", "")):
                (Path(kwargs["cwd"]) / "Value.cpp.gcov").write_bytes(b"")
            return result

        self.assertEqual(fixture.collect(reader), {"app/runtime/src/Value.cpp": {1: 0, 2: 3}})
        self.assertEqual(
            json.loads((fixture.output / "receipt.json").read_text(encoding="utf-8"))["consumed_profiles"], 2
        )

    def test_missing_notes_for_an_observed_counter_do_not_publish_partial_coverage(self):
        self.fixture.add("good")
        (self.fixture.coverage / "unlisted.gcda").write_bytes(b"adcg408*samecounter")
        with self.assertRaises(ValueError):
            self.fixture.collect()
        self.assertFalse((self.fixture.output / "coverage.lcov").exists())

    def test_nonzero_extraction_does_not_publish_partial_coverage(self):
        fixture = self.fixture
        fixture.add("a-good")
        fixture.add("b-bad")

        def reader(argv, **kwargs):
            result = fixture.reader(argv, **kwargs)
            if "profile-00001" in str(kwargs.get("cwd", "")):
                return subprocess.CompletedProcess(argv, 7, result.stdout, "bad counters")
            return result

        with self.assertRaises(ValueError):
            fixture.collect(reader)
        self.assertFalse((fixture.output / "coverage.lcov").exists())

    def test_no_current_profiles_do_not_publish_empty_coverage(self):
        self.fixture.add("unlinked", data=False)
        with self.assertRaises(ValueError):
            self.fixture.collect()
        self.assertFalse((self.fixture.output / "coverage.lcov").exists())

    def test_synthetic_function_location_zero_is_not_an_executable_line(self):
        text = "file:app/runtime/src/Value.cpp\nfunction:0,1,__cxx_global_var_init\nlcount:2,3\n"
        data, _ = collector.intermediate(text, self.fixture.root, {})
        self.assertEqual(data, {"app/runtime/src/Value.cpp": {2: 3}})

    def test_standard_map_keeps_two_same_named_headers_separate(self):
        fixture = self.fixture
        fixture.add("linked")
        first = "core/one/include/ao/one/Value.h"
        second = "app/two/include/ao/two/Value.h"
        for path in (first, second):
            _file(fixture.root, path, "inline int value() { return 3; }\n")
        alias = "bazel-out/dbg/bin/_virtual_includes/one/Value.h"
        generated = "bazel-out/dbg/bin/app/codegen/Tags.h"
        standard = _file(self.root, "standard-mappings.txt", f"{alias}:{first}\n")
        fixture.environment["COVERAGE_REPORTED_TO_ACTUAL_SOURCES_FILE"] = str(standard)

        def reader(argv, **kwargs):
            result = fixture.reader(argv, **kwargs)
            if "cwd" in kwargs:
                _file(
                    Path(kwargs["cwd"]),
                    "Value.cpp.gcov",
                    f"file:{alias}\nlcount:1,2\nfile:{second}\nlcount:1,0\nfile:{generated}\nlcount:7000,1\n",
                )
            return result

        fixture.collect(reader)
        archive = self.root / "outputs.zip"
        fixture.archive(archive)
        data, sources = bazel_coverage._collection(archive, self.root / "retained", "run-fixture", "//test:fixture")
        self.assertEqual(
            bazel_coverage.production_report([data], sources, fixture.root),
            {first: {1: 2}, second: {1: 0}},
        )


class CoverageRunnerTests(unittest.TestCase):
    @unittest.skipUnless(sys.platform == "linux", "The isolated coverage launcher is Linux-only")
    def test_isolated_collector_imports_only_the_declared_execroot_layout(self):
        root = Path(self.enterContext(tempfile.TemporaryDirectory(prefix="aobus-coverage-")))
        execroot = root / "execroot"
        collector_path = "bazel/coverage/collect.py"
        layout_path = "script/ao/policy/source_layout.py"
        source = _file(root / "source", collector_path, (PROJECT_ROOT / collector_path).read_text(encoding="utf-8"))
        script = execroot / collector_path
        script.parent.mkdir(parents=True)
        script.symlink_to(source)
        _file(execroot, layout_path, (PROJECT_ROOT / layout_path).read_text(encoding="utf-8"))
        result = subprocess.run(
            [sys.executable, "-I", "-S", "-B", "-X", "utf8", str(script)],
            cwd=root,
            env={"SPLIT_COVERAGE_POST_PROCESSING": "1"},
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(result.returncode, 1)
        self.assertIn("strict coverage: split coverage processing is unsupported", result.stderr)

    def test_run_under_preserves_runfiles_layout_and_test_exit(self):
        with tempfile.TemporaryDirectory(prefix="aobus-coverage-") as temporary:
            root = Path(temporary).resolve()
            fixture = CollectionFixture(root)
            notes, _ = fixture.add("linked", data=False)
            profile = fixture.coverage / notes.relative_to(fixture.root).with_suffix(".gcda")
            fixture.output = root / "fresh-outputs/aobus-coverage"
            fixture.output.parent.mkdir()
            runfiles = root / "runfiles/_main"
            runfiles.mkdir(parents=True)
            destination = _file(fixture.root, "coverage.dat", "stock outer owns this output")
            environment = fixture.environment | {
                "ROOT": str(fixture.root),
                "COVERAGE_DIR": str(fixture.coverage),
                "COVERAGE_MANIFEST": str(fixture.manifest),
                "COVERAGE_OUTPUT_FILE": str(destination),
                "COVERAGE_GCOV_PATH": str(fixture.tool),
                "TEST_SRCDIR": str(runfiles.parent),
                "TEST_WORKSPACE": "_main",
                "TEST_UNDECLARED_OUTPUTS_DIR": str(fixture.output.parent),
                "GCOV_PREFIX": str(fixture.coverage),
                "GCOV_PREFIX_STRIP": "3",
            }
            arguments = ["test/fixture", "positional-test-argument"]
            calls = []

            def process(argv, **kwargs):
                if argv != arguments:
                    return fixture.reader(argv, **kwargs)
                calls.append(argv)
                self.assertEqual(kwargs["cwd"], runfiles)
                self.assertEqual(kwargs["env"]["GCOV_PREFIX"], str(fixture.coverage))
                profile.parent.mkdir(parents=True)
                profile.write_bytes(b"adcg408*samecounters")
                return subprocess.CompletedProcess(argv, 3)

            with (
                mock.patch.dict(os.environ, environment, clear=True),
                mock.patch.object(collector.Path, "cwd", return_value=runfiles),
                mock.patch.object(collector.subprocess, "run", side_effect=process),
            ):
                self.assertEqual(collector.main(arguments), 3)
            self.assertEqual(calls, [arguments])
            self.assertEqual(destination.read_text(encoding="utf-8"), "stock outer owns this output")
            self.assertTrue((fixture.output / "coverage.lcov").is_file())


class ProductionReportTests(unittest.TestCase):
    def test_lcov_accumulates_duplicate_line_and_source_records_without_losing_zero_hits(self):
        text = (
            "SF:core/audio/src/Ctor.cpp\nDA:5,2\nDA:5,3\nDA:7,0\nLF:2\nLH:1\nend_of_record\n"
            "SF:core/audio/src/Ctor.cpp\nDA:7,4\nDA:9,0\nLF:2\nLH:1\nend_of_record\n"
        )
        self.assertEqual(bazel_coverage.parse_lcov(text), {"core/audio/src/Ctor.cpp": {5: 5, 7: 4, 9: 0}})

    def test_scope_retains_zero_hits_and_does_not_match_a_sibling_prefix(self):
        with tempfile.TemporaryDirectory(prefix="aobus-coverage-") as temporary:
            root = Path(temporary)
            report = {"app/runtime/src/Foo.cpp": {1: 1, 2: 0}, "app/runtime-tools/Bar.cpp": {1: 2}}
            for name in report:
                _file(root, name, "one\ntwo\n")
            identities = bazel_coverage._source_identity(root)
            selected = bazel_coverage.production_report([report], identities, root, ["app/runtime/"])
            self.assertEqual(selected, {"app/runtime/src/Foo.cpp": {1: 1, 2: 0}})

    def test_only_component_production_sources_contribute_identities_and_hits(self):
        root = Path(self.enterContext(tempfile.TemporaryDirectory(prefix="aobus-coverage-")))
        production = {
            "app/runtime/include/ao/rt/Runtime.h": {1: 1},
            "app/runtime/src/Runtime.cpp": {1: 0},
            "core/async/src/Executor.cpp": {1: 4},
            "core/async/include/ao/async/Executor.h": {1: 0},
            "frontend/cli/src/Main.cpp": {1: 2},
        }
        tests = {
            "test/Main.cpp": {1: 8},
            "testing/Fixture.cpp": {1: 8},
            "core/async/test/ExecutorTest.cpp": {1: 8},
            "core/async/testing/Fixture.h": {1: 8},
            "app/runtime/test/RuntimeTest.cpp": {1: 8},
            "app/runtime/testing/Fixture.cpp": {1: 8},
            "frontend/cli/test/MainTest.cpp": {1: 8},
            "frontend/cli/testing/Fixture.cpp": {1: 8},
        }
        removed = {"lib/async/Executor.cpp": {1: 9}, "include/ao/async/Executor.h": {1: 9}}
        for name in production | tests | removed:
            _file(root, name, name)
        identities = bazel_coverage._source_identity(root)
        self.assertEqual(identities, {name: hashlib.sha256(name.encode()).hexdigest() for name in production})
        report = [production | tests | removed]
        self.assertEqual(
            bazel_coverage.production_report(report, identities, root, require_application=True), production
        )
        self.assertEqual(
            bazel_coverage.production_report(report, identities, root, ["app/runtime"]),
            {"app/runtime/include/ao/rt/Runtime.h": {1: 1}, "app/runtime/src/Runtime.cpp": {1: 0}},
        )
        self.assertEqual(
            bazel_coverage.production_report(report, identities, root, ["core/async/include/", "frontend"]),
            {"core/async/include/ao/async/Executor.h": {1: 0}, "frontend/cli/src/Main.cpp": {1: 2}},
        )
        with self.assertRaisesRegex(ValueError, "no real app implementation counters"):
            bazel_coverage.production_report(
                [tests | {"core/async/src/Executor.cpp": {1: 4}}], identities, root, require_application=True
            )

    def test_virtual_and_parent_relative_sources_use_the_canonical_component_role(self):
        root = Path(self.enterContext(tempfile.TemporaryDirectory(prefix="aobus-coverage-")))
        header = "core/lmdb/src/detail/Value.h"
        _file(root, header, "inline int value() { return 0; }\n")
        alias = "bazel-out/dbg/bin/core/lmdb/_virtual_includes/private_headers/lmdb/detail/Value.h"
        fixture = "bazel-out/dbg/bin/frontend/cli/_virtual_includes/support/Value.h"
        mappings = {alias: header, fixture: "frontend/cli/testing/Value.h"}
        report = {alias: {1: 0}, fixture: {1: 1}, "app/runtime/src/../test/Value.h": {1: 3}}
        identities = bazel_coverage._source_identity(root)
        self.assertEqual(
            bazel_coverage.production_report(
                [report], identities, root, mappings=mappings, normalize_authored_parents=True
            ),
            {header: {1: 0}},
        )
        _file(root, header, "changed\n")
        with self.assertRaisesRegex(ValueError, "stale source identity"):
            bazel_coverage.production_report([{alias: {1: 0}}], identities, root, mappings=mappings)

    def test_empty_production_data_does_not_claim_full_coverage(self):
        with tempfile.TemporaryDirectory(prefix="aobus-coverage-") as temporary:
            with self.assertRaises(ValueError):
                bazel_coverage.production_report([{"test/FooTest.cpp": {1: 1}}], {}, Path(temporary))

    def test_header_lines_hit_merge_across_suites(self):
        with tempfile.TemporaryDirectory(prefix="aobus-coverage-") as temporary:
            root = Path(temporary)
            name = "core/audio/include/ao/audio/Value.h"
            header = _file(root, name, "one\ntwo\nthree\n")
            reports = [
                {name: {1: 0, 2: 2}, "test/ValueTest.cpp": {1: 8}},
                {name: {1: 5, 2: 1, 3: 0}},
            ]
            merged = bazel_coverage.production_report(reports, {name: collector.digest(header)}, root)
            self.assertEqual(merged, {name: {1: 5, 2: 3, 3: 0}})

    def test_every_requested_scope_needs_measured_lines(self):
        with tempfile.TemporaryDirectory(prefix="aobus-coverage-") as temporary:
            root = Path(temporary)
            name = "core/audio/include/ao/audio/Value.h"
            header = _file(root, name, "one\n")
            with self.assertRaisesRegex(ValueError, "no executable coverage data for scope: app/runtime"):
                bazel_coverage.production_report(
                    [{name: {1: 3}}], {name: collector.digest(header)}, root, ["core/audio/include", "app/runtime"]
                )

    def test_lcov_function_only_baseline_does_not_add_lines(self):
        zero = "SF:app/Value.h\nFN:0,__cxx_global_var_init\nFNDA:3,__cxx_global_var_init\nLH:0\nLF:0\nend_of_record\n"
        measured = "SF:app/Value.cpp\nDA:1,3\nend_of_record\n"
        self.assertEqual(bazel_coverage.parse_lcov(zero + measured), {"app/Value.h": {}, "app/Value.cpp": {1: 3}})


class CoverageGraphTests(unittest.TestCase):
    @staticmethod
    def _actions(label, source, *, instrumented=True):
        action = {"targetId": 1, "configurationId": 1}
        flags = ["-fprofile-arcs", "-ftest-coverage", "-fprofile-update=atomic"] if instrumented else []
        return {
            "targets": [{"id": 1, "label": label}],
            "configuration": [{"id": 1}],
            "actions": [
                action | {"mnemonic": "CppCompile", "arguments": ["c++", *flags, "-c", source]},
                action | {"mnemonic": "CppLink", "arguments": ["c++", "--coverage"]},
            ],
        }

    def test_test_and_production_compiles_are_both_filtered_and_checked(self):
        labels = (
            "//test:audio_test",
            "//test/audio:probe",
            "//testing:main",
            "//testing/shared:fixture",
            "//core/async:async",
            "//core/async/test:probe",
            "//app/runtime:runtime",
            "//app/runtime:runtime_test",
            "//app/runtime:runtime_test_support",
            "//frontend/cli:cli",
            "//frontend/cli:test",
        )
        for compiler in ("gcc", "clang"):
            flags = bazel_coverage._flags(compiler)
            self.assertIn("--instrument_test_targets", flags)
            (pattern,) = [flag.split("=", 1)[1] for flag in flags if flag.startswith("--instrumentation_filter=")]
            for label in labels:
                self.assertRegex(label, pattern)
            for label in (
                "//lib/audio:audio",
                "//include:audio_headers",
                "//coreutils:tool",
                "//testingtools:tool",
                "@external//frontend/cli:cli",
                "//tool:helper",
            ):
                self.assertNotRegex(label, pattern)
        for label in labels:
            with self.subTest(label=label), self.assertRaisesRegex(ValueError, "not gcov instrumented"):
                bazel_coverage._action_proof(self._actions(label, "File.cpp", instrumented=False), False)

    def test_duplicate_target_compiles_and_same_label_exec_keep_their_own_roles(self):
        document = self._actions("//app/runtime:runtime", "app/runtime/src/Main.cpp")
        document["configuration"].append({"id": 2, "isTool": True})
        target, link = document["actions"]
        plain = target | {"arguments": ["c++", "-c", "Other.cpp"]}
        tool = plain | {"configurationId": 2}
        document["actions"] = [target, tool, target.copy(), link]
        self.assertEqual(
            bazel_coverage._action_proof(document, True), {"target_compiles": 2, "exec_compiles": 1, "links": 1}
        )
        document["actions"].append(plain)
        with self.assertRaisesRegex(ValueError, "not gcov instrumented"):
            bazel_coverage._action_proof(document, True)
        tool["arguments"] = ["c++", "--coverage"]
        with self.assertRaisesRegex(ValueError, "coverage leaked into exec compilation"):
            bazel_coverage._action_proof(document, True)
        document["actions"] = [tool, link]
        with self.assertRaisesRegex(ValueError, "no production/test compile actions"):
            bazel_coverage._action_proof(document, True)

    def test_nonselected_compiles_still_reject_forwarding_and_unsafe_counters(self):
        document = self._actions("//app/runtime:runtime", "app/runtime/src/Main.cpp")
        document["targets"].append({"id": 2, "label": "@external//:library"})
        other = document["actions"][0] | {"targetId": 2}
        document["actions"].append(other)
        for flags, reason in (
            (["-Wp,--coverage"], "forwarded coverage option"),
            (["--coverage", "-fprofile-update=single"], "unsafe gcov counter option"),
        ):
            other["arguments"] = ["c++", *flags, "-c", "Other.cpp"]
            with self.subTest(flags=flags), self.assertRaisesRegex(ValueError, reason):
                bazel_coverage._action_proof(document, True)

    def test_component_tests_cannot_prove_application_compilation(self):
        for owner in ("app/runtime", "frontend/cli"):
            with self.subTest(owner=owner):
                label = f"//{owner}:component"
                document = self._actions(label, f"{owner}/src/Main.cpp")
                self.assertEqual(bazel_coverage._action_proof(document, True)["target_compiles"], 1)
                for role in ("test", "testing"):
                    document = self._actions(label, f"{owner}/{role}/Fixture.cpp")
                    with self.assertRaisesRegex(ValueError, "no actual app implementation compile"):
                        bazel_coverage._action_proof(document, True)

    @staticmethod
    def _symlink(source, alias):
        fragments = []
        artifacts = []
        for path in (source, alias):
            parent = 0
            for part in path.split("/"):
                fragments.append({"id": len(fragments) + 1, "parentId": parent, "label": part})
                parent = len(fragments)
            artifacts.append({"id": len(artifacts) + 1, "pathFragmentId": parent})
        return {
            "targets": [{"id": 1, "label": "//core/lmdb:private_headers"}],
            "configuration": [{"id": 1}],
            "pathFragments": fragments,
            "artifacts": artifacts,
            "depSetOfFiles": [{"id": 1, "directArtifactIds": [1]}],
            "actions": [
                {"mnemonic": "Symlink", "targetId": 1, "configurationId": 1, "inputDepSetIds": [1], "outputIds": [2]}
            ],
        }

    def test_virtual_headers_require_a_declared_source_namespace(self):
        alias = "bazel-out/dbg/bin/_virtual_includes/headers/Value.h"
        for source in ("core/lmdb/src/Value.h", "frontend/cli/testing/Value.h", "testing/Value.h"):
            with self.subTest(source=source):
                self.assertEqual(bazel_coverage._action_mappings(self._symlink(source, alias)), {alias: source})
        for source in ("coreutils/Value.h", "lib/audio/Value.h", "include/ao/audio/Value.h"):
            with self.subTest(source=source), self.assertRaisesRegex(ValueError, "unsupported virtual header Symlink"):
                bazel_coverage._action_mappings(self._symlink(source, alias))

    def test_private_header_alias_requires_lmdb_implementation_source(self):
        for source in ("core/lmdb/testing/Value.h", "core/lmdb/include/ao/lmdb/Value.h", "core/library/src/Value.h"):
            with self.subTest(source=source):
                document = self._symlink(source, "bazel-out/dbg/bin/_virtual_includes/private/Value.h")
                mappings = bazel_coverage._action_mappings(document)
                with self.assertRaisesRegex(ValueError, "unexpected private implementation header source"):
                    bazel_coverage._analysis_proof(document, frozenset(), mappings, {}, {}, {})

    def test_library_requires_private_header_aliases(self):
        document = self._actions("//core/library:library", "core/library/src/MusicLibrary.cpp")
        with self.assertRaisesRegex(ValueError, "lacks private implementation header aliases"):
            bazel_coverage._analysis_proof(document, frozenset(), {}, {}, {}, {})


class CoverageAdmissionTests(unittest.TestCase):
    def test_scope_admission_rejects_test_directories_and_descendants_before_measurement(self):
        for owner in ("", "core/async/", "app/runtime/", "frontend/cli/"):
            for role in ("test", "testing"):
                for suffix in ("", "/", "/support/Fixture.h"):
                    scope = owner + role + suffix
                    with self.subTest(scope=scope), self.assertRaisesRegex(ValueError, "not a production prefix"):
                        bazel_coverage.normalize_scopes([scope])
        self.assertEqual(
            bazel_coverage.normalize_scopes(
                ["core/", "frontend/cli/src", "app/runtime/testing-tools", "app/runtime/include/"]
            ),
            ("core", "frontend/cli/src", "app/runtime/testing-tools", "app/runtime/include"),
        )

    def test_invalid_report_scope_is_rejected_during_cli_preflight(self):
        with mock.patch.object(bazel_coverage.native, "native_platform", return_value="linux"):
            for scope in ("core/../app", "lib", "lib/audio", "include", "include/ao/audio"):
                with self.subTest(scope=scope), contextlib.redirect_stderr(io.StringIO()):
                    with self.assertRaises(SystemExit) as failure:
                        build_env.requires_build_env("measure", ["coverage", "--scope", scope])
                    self.assertEqual(failure.exception.code, 1)

    def test_analysis_rejects_a_report_scope(self):
        with mock.patch.object(bazel_coverage.native, "native_platform", return_value="linux"):
            with self.assertRaises(BazelWorkspaceError):
                bazel_coverage.validate_options(CoverageRequest(analysis_only=True, scope=("core",)))

    def test_child_environment_blocks_ambient_profile_and_rc_redirection(self):
        hostile = {
            "LLVM_PROFILE_FILE": "/personal/out",
            "GCOV_PREFIX": "/personal/data",
            "GCOV_PREFIX_STRIP": "99",
            "IGNORE_COVERAGE_COLLECTION_FAILURES": "1",
            "bAzElRc": "/personal/config.bazelrc",
            "JAVA_HOME": "/personal/jdk",
            "JAVABIN": "/personal/java",
            "KEEP": "value",
        }
        home = Path("/owned/selected-jdk")
        with mock.patch.dict(os.environ, hostile, clear=True):
            parent = dict(os.environ)
            self.assertEqual(
                bazel_coverage._environment(home),
                {"KEEP": "value", "JAVA_HOME": str(home), "JAVABIN": str(home / "bin/java")},
            )
            self.assertEqual(dict(os.environ), parent)

    def test_analysis_attempt_does_not_launch_coverage(self):
        with tempfile.TemporaryDirectory(prefix="aobus-coverage-") as temporary:
            root = Path(temporary).resolve()
            attempt = bazel_coverage._Attempt(root, CoverageRequest(analysis_only=True))
            attempt.java_home = attempt.server_java_home = root
            with (
                mock.patch.object(
                    bazel_coverage.bazel_workspace, "invocation", return_value=["bazel", f"--server_javabase={root}"]
                ),
                mock.patch.object(bazel_coverage.subprocess, "run") as process,
                self.assertRaises(BazelWorkspaceError),
            ):
                attempt.bazel("coverage", Path("bazel"), root, "coverage", [])
            process.assert_not_called()


class CoverageCommandTests(unittest.TestCase):
    label = "//test:fixture"
    configuration = "a" * 64
    suite = "//:coverage_core_tests"

    def setUp(self):
        temporary = self.enterContext(tempfile.TemporaryDirectory(prefix="aobus-coverage-cli-"))
        self.tree = Path(temporary).resolve() / "tree"
        self.output_archive = self.tree / "testlogs/outputs.zip"
        self.summary = {
            "id": {"testSummary": {"label": self.label, "configuration": {"id": self.configuration}}},
            "testSummary": {"overallStatus": "PASSED", "totalRunCount": 1},
        }
        execution = self.tree / "execution"
        execution.mkdir(parents=True)
        self.fixture = CollectionFixture(execution)
        java = self.tree / "jdk"
        _file(java, "bin/java", "fixture JVM")
        _file(java, "lib/jrt-fs.jar", "fixture runtime")
        prepared = self.tree / "prepared"
        _file(prepared, "request.json", "{}")
        _file(prepared, "aobus.bazelrc", "")
        self.executable = self.tree / "bazel"
        reader = self.fixture.tool
        reader_identity = {"path": str(reader), "sha256": hashlib.sha256(reader.read_bytes()).hexdigest()}
        self.enterContext(mock.patch.object(bazel_coverage, "PROJECT_ROOT", self.fixture.root))
        self.enterContext(mock.patch.object(bazel_coverage.native, "native_platform", return_value="linux"))
        workspace = bazel_coverage.bazel_workspace
        self.enterContext(mock.patch.object(workspace, "_linux_server_javabase", return_value=java))
        self.enterContext(mock.patch.object(workspace, "prepare_workspace", return_value=prepared))
        self.enterContext(mock.patch.object(workspace, "bazel_executable", return_value=self.executable))
        compiler_identity = {"files": [reader_identity]}
        self.enterContext(mock.patch.object(bazel_coverage, "_compiler_identity", return_value=compiler_identity))
        self.enterContext(
            mock.patch.object(bazel_coverage, "nix_cc_wrapper", return_value={"tools": {"gcov": str(reader)}})
        )
        self.fixture.add("linked")

    def _bazel(self, argv, *, stdout, stderr, **kwargs):
        self.assertEqual(argv[0], str(self.executable))
        # The launcher emits startup options as --flag or --flag=value, never
        # a separate value token, so the first non-option is the subcommand.
        command, *arguments = argv[next(i for i, arg in enumerate(argv[1:], 1) if not arg.startswith("--")) :]
        operands = [arg for arg in arguments if not arg.startswith("--")]
        selection = f"set({self.label})"
        if command == "query" and operands == [f"tests({self.suite})"] and "--output=label" in arguments:
            stdout.write((self.label + "\n").encode())
        elif command == "cquery" and operands == [selection] and "--output=jsonproto" in arguments:
            target = {"type": "RULE", "rule": {"name": self.label, "ruleClass": "cc_test"}}
            stdout.write(
                json.dumps(
                    {
                        "results": [{"target": target, "configurationId": 1}],
                        "configurations": [{"id": 1, "checksum": self.configuration}],
                    }
                ).encode()
            )
        elif command == "aquery" and operands == [f"deps({selection})"] and "--output=jsonproto" in arguments:
            action = {"targetId": 1, "configurationId": 1}
            compile_args = ["clang++", "-fprofile-arcs", "-ftest-coverage", "-fprofile-update=atomic"]
            stdout.write(
                json.dumps(
                    {
                        "targets": [{"id": 1, "label": self.label}],
                        "configuration": [{"id": 1}],
                        "actions": [
                            action | {"mnemonic": "CppCompile", "arguments": compile_args},
                            action | {"mnemonic": "CppLink", "arguments": ["clang++", "--coverage"]},
                        ],
                    }
                ).encode()
            )
        elif command == "coverage" and operands == [self.suite] and "--compiler=clang" in arguments:
            (bep,) = [Path(arg.split("=", 1)[1]) for arg in arguments if arg.startswith("--build_event_json_file=")]
            self._write_coverage(bep, stderr)
            if self.interrupt_wait:
                raise KeyboardInterrupt
            return subprocess.CompletedProcess(argv, self.child_exit)
        else:
            self.fail(f"unexpected Bazel invocation: {argv}")
        return subprocess.CompletedProcess(argv, 0)

    def _write_coverage(self, bep, stderr):
        self.fixture.environment["AOBUS_COVERAGE_ATTEMPT"] = bep.parent.name
        self.fixture.output = self.tree / "outputs" / bep.parent.name / "aobus-coverage"
        self.fixture.output.mkdir(parents=True)
        hits = 7 if self.child_exit else 3
        self.fixture.line_hits = hits
        self.fixture.collect()
        self.fixture.archive(self.output_archive)
        report = f"SF:app/runtime/src/Value.cpp\nDA:1,0\nDA:2,{hits}\nend_of_record\n"
        stock = _file(self.tree, "testlogs/test.lcov", report)
        relative = "bazel-out/_coverage/_coverage_report.dat"
        combined = _file(self.fixture.root, relative, report)
        timestamp = str(combined.stat().st_mtime_ns // 1_000_000)
        stderr.write(f"INFO: LCOV coverage report is located at {combined}\n and execpath is {relative}\n".encode())
        if self.child_exit:
            # Even usable test artifacts cannot make a nonzero Bazel exit pass.
            stderr.write(b"Bazel fixture failed after writing coverage data\n")
        identity = {"label": self.label, "configuration": {"id": self.configuration}}
        finished = {"finishTimeMillis": timestamp, "exitCode": {"code": self.bep_exit}}
        action_summary = {"actionData": [{"mnemonic": "CoverageReport", "actionsExecuted": 1}]}
        events = [
            {"id": {"started": {}}, "started": {"buildToolVersion": "9.2.0", "startTimeMillis": timestamp}},
            {"id": {"workspace": {}}, "workspaceInfo": {"localExecRoot": str(self.fixture.root)}},
            {
                "id": {"testResult": identity | {"run": 1, "shard": 1, "attempt": 1}},
                "testResult": {
                    "status": "PASSED",
                    "testActionOutput": [
                        {"name": path.name, "uri": path.as_uri()} for path in (self.output_archive, stock)
                    ],
                },
            },
            {"progress": {"stdout": "before\u2028after"}},
            self.summary,
            {"id": {"buildFinished": {}}, "finished": finished},
            {"id": {"buildMetrics": {}}, "buildMetrics": {"actionSummary": action_summary}, "lastMessage": True},
        ]
        if self.missing_last_message:
            del events[-1]["lastMessage"]
        rows = [json.dumps(event, ensure_ascii=False) for event in events]
        if self.truncated:
            rows[-1] = '{"id":'
        bep.write_text("\n".join(rows), encoding="utf-8")

    def _measure(self, *, child_exit=0, bep_exit=0, truncated=False, missing_last_message=False, interrupt_wait=False):
        self.child_exit = child_exit
        self.bep_exit = bep_exit
        self.truncated = truncated
        self.missing_last_message = missing_last_message
        self.interrupt_wait = interrupt_wait
        return self._run("measure", "coverage")

    def _run(self, *command):
        coverage = self.tree / "coverage"
        previous = set(coverage.glob("run-*/receipt.json"))
        stdout, stderr = io.StringIO(), io.StringIO()
        with (
            mock.patch.dict(os.environ, clear=True),
            mock.patch.object(bazel_coverage.subprocess, "run", side_effect=self._bazel),
            contextlib.redirect_stdout(stdout),
            contextlib.redirect_stderr(stderr),
        ):
            status = main([*command, "--path", str(self.tree), "--suite", "core", "--compiler", "clang"])
        (receipt,) = set(coverage.glob("run-*/receipt.json")) - previous
        return status, stdout.getvalue(), stderr.getvalue(), receipt

    @staticmethod
    def _path_markers(output, marker):
        return [Path(path) for path in re.findall(rf"(?:^|; ){marker}: (.+)$", output, re.MULTILINE)]

    @staticmethod
    def _coverage_phase(receipt):
        (phase,) = [phase for phase in receipt["phases"] if phase["name"] == "coverage"]
        return phase

    def _assert_no_published_report(self, stdout, receipt):
        self.assertEqual(self._path_markers(stdout, "report"), [])
        self.assertNotIn("report", receipt)
        self.assertNotIn("report_sha256", receipt)

    def _assert_diagnostic_archive_retained(self, receipt, receipt_path):
        retention = receipt["artifact_retention"]
        self.assertEqual(retention["status"], "diagnostic-only")
        (archive,) = retention["archives"]
        self.assertTrue(archive["diagnostic_only"])
        retained = Path(archive["retained"])
        self.assertEqual(retained.parent, receipt_path.parent)
        self.assertEqual(retained.read_bytes(), self.output_archive.read_bytes())

    def test_failed_retries_retain_diagnostics_without_publishing_a_successful_report(self):
        status, stdout, stderr, successful_receipt = self._measure()
        self.assertEqual(status, 0, stderr)
        saved_receipt = successful_receipt.read_bytes()
        success = json.loads(saved_receipt)
        self.assertEqual((success["status"], success["exit"], success["bazel_exit"]), ("passed", 0, 0))
        self.assertEqual(success["test_results"][0]["runs"], 1)
        report = Path(success["report"])
        self.assertEqual(report.parent, successful_receipt.parent)
        saved_report = report.read_bytes()
        self.assertEqual(bazel_coverage.parse_lcov(saved_report.decode()), {"app/runtime/src/Value.cpp": {1: 0, 2: 3}})
        self.assertEqual(self._path_markers(stdout, "report"), [report])

        for truncated, bep_exit in ((False, 0), (True, 23)):
            with self.subTest(truncated_bep=truncated):
                status, stdout, stderr, receipt_path = self._measure(
                    child_exit=23, bep_exit=bep_exit, truncated=truncated
                )
                self.assertNotEqual(status, 0)
                failure = json.loads(receipt_path.read_bytes())
                self._assert_no_published_report(stdout, failure)
                self.assertEqual(
                    (failure["status"], failure["exit"], failure.get("bazel_exit")), ("failed", status, 23), stderr
                )
                phase = self._coverage_phase(failure)
                self.assertEqual(phase["exit"], 23)
                phase_stderr = Path(phase["stderr"])
                self.assertEqual(phase_stderr.parent, receipt_path.parent)
                self.assertIn("Bazel fixture failed", phase_stderr.read_text(encoding="utf-8"))
                self.assertEqual(self._path_markers(stderr, "receipt"), [receipt_path])
                self._assert_diagnostic_archive_retained(failure, receipt_path)
                self.assertEqual(report.read_bytes(), saved_report)
                self.assertEqual(successful_receipt.read_bytes(), saved_receipt)

    def test_valid_archive_requires_a_fresh_summary_in_the_selected_configuration(self):
        summary = self.summary
        for change, reason in (
            ({"testSummary": summary["testSummary"] | {"totalNumCached": 1}}, "did not execute freshly"),
            ({"testSummary": summary["testSummary"] | {"totalRunCount": 2}}, "did not execute exactly once"),
            (
                {"id": {"testSummary": {"label": self.label, "configuration": {"id": "b" * 64}}}},
                "summaries are missing",
            ),
        ):
            with self.subTest(reason=reason):
                self.summary = summary | change
                status, stdout, stderr, receipt_path = self._measure()
                self.assertNotEqual(status, 0)
                receipt = json.loads(receipt_path.read_bytes())
                self.assertIn(reason, receipt["error"], stderr)
                self._assert_diagnostic_archive_retained(receipt, receipt_path)
                self._assert_no_published_report(stdout, receipt)

    def test_truncated_bep_after_zero_bazel_exit_retains_diagnostics_without_a_report(self):
        status, stdout, stderr, receipt_path = self._measure(truncated=True)

        self.assertNotEqual(status, 0)
        receipt = json.loads(receipt_path.read_bytes())
        self.assertEqual((receipt["status"], receipt["exit"], receipt["bazel_exit"]), ("failed", status, 0), stderr)
        self.assertEqual(self._coverage_phase(receipt)["exit"], 0)
        self.assertIn("bep_error", receipt)
        self.assertEqual(self._path_markers(stderr, "receipt"), [receipt_path])
        self._assert_diagnostic_archive_retained(receipt, receipt_path)
        self._assert_no_published_report(stdout, receipt)
        self.assertFalse(receipt_path.with_name("coverage.lcov").exists())

    def test_successful_child_without_a_terminal_bep_marker_does_not_publish_a_report(self):
        status, stdout, stderr, receipt_path = self._measure(missing_last_message=True)

        self.assertNotEqual(status, 0)
        receipt = json.loads(receipt_path.read_bytes())
        self.assertEqual((receipt["status"], receipt["exit"], receipt["bazel_exit"]), ("failed", status, 0), stderr)
        self.assertIn("bep_error", receipt)
        self.assertEqual(self._path_markers(stderr, "receipt"), [receipt_path])
        self._assert_no_published_report(stdout, receipt)
        self.assertFalse(receipt_path.with_name("coverage.lcov").exists())

    def test_sources_write_failure_leaves_lcov_without_passing_the_attempt(self):
        coverage = self.tree / "coverage"
        write_json = bazel_coverage.native.write_json
        error = "fixture could not write sources.json"

        def fail_sources_write(path, value):
            if path.name == "sources.json" and path.parent.parent == coverage:
                self.assertTrue(path.with_name("coverage.lcov").is_file())
                raise OSError(error)
            write_json(path, value)

        with mock.patch.object(bazel_coverage.native, "write_json", side_effect=fail_sources_write):
            status, stdout, stderr, receipt_path = self._measure()

        self.assertNotEqual(status, 0)
        receipt = json.loads(receipt_path.read_bytes())
        self.assertEqual((receipt["status"], receipt["exit"], receipt["bazel_exit"]), ("failed", status, 0), stderr)
        self.assertIn(error, receipt["error"])
        self.assertEqual(self._path_markers(stderr, "receipt"), [receipt_path])
        report = receipt_path.with_name("coverage.lcov")
        self.assertEqual(
            bazel_coverage.parse_lcov(report.read_text(encoding="utf-8")), {"app/runtime/src/Value.cpp": {1: 0, 2: 3}}
        )
        self._assert_no_published_report(stdout, receipt)

    def test_interrupted_wait_does_not_snapshot_or_publish_usable_coverage_outputs(self):
        status, stdout, stderr, receipt_path = self._measure(interrupt_wait=True)

        self.assertEqual(status, 130, stderr)
        bep = receipt_path.with_name("coverage.bep.json")
        self.assertTrue(json.loads(bep.read_text(encoding="utf-8").splitlines()[-1])["lastMessage"])
        self.assertTrue(zipfile.is_zipfile(self.output_archive))
        receipt = json.loads(receipt_path.read_bytes())
        self.assertEqual((receipt["status"], receipt["exit"]), ("interrupted", 130))
        self.assertNotIn("bazel_exit", receipt)
        self.assertIsNone(self._coverage_phase(receipt)["exit"])
        self.assertEqual(receipt["writer_state"], "unknown")
        self.assertEqual(receipt["artifact_retention"]["status"], "not-attempted")
        self.assertNotIn("test_output_archives", receipt)
        self.assertEqual(list(receipt_path.parent.rglob("*.zip")), [])
        self._assert_no_published_report(stdout, receipt)
        self.assertFalse(receipt_path.with_name("coverage.lcov").exists())

    def test_instrumentation_check_records_analysis_passed_without_a_report(self):
        # Stub the analysis proof; this case checks the command's receipt, not the action graph.
        with mock.patch.object(bazel_coverage, "_analyze") as analyze:
            status, stdout, stderr, receipt_path = self._run("check", "instrumentation")

        self.assertEqual(status, 0, stderr)
        analyze.assert_called_once()
        receipt = json.loads(receipt_path.read_bytes())
        self.assertEqual((receipt["status"], receipt["exit"], receipt["mode"]), ("analysis-passed", 0, "analysis-only"))
        self.assertEqual(self._path_markers(stdout, "receipt"), [receipt_path])
        self._assert_no_published_report(stdout, receipt)
        self.assertFalse(receipt_path.with_name("coverage.lcov").exists())


class CurrentArtifactTests(unittest.TestCase):
    def test_artifact_uri_must_be_canonical_and_stay_inside_the_selected_tree(self):
        with tempfile.TemporaryDirectory(prefix="aobus-coverage-") as temporary:
            parent = Path(temporary).resolve()
            root = parent / "owned"
            inside = _file(root, "artifact.txt", "inside")
            outside = _file(parent, "outside.txt", "outside")
            self.assertEqual(bazel_attempt.test_output_file({"uri": inside.as_uri()}, root=root), inside)
            self.assertEqual(bazel_attempt.test_output_file({"uri": outside.as_uri()}), outside)
            with self.assertRaisesRegex(ValueError, "outside the owned tree"):
                bazel_attempt.test_output_file({"uri": outside.as_uri()}, root=root)
            with self.assertRaisesRegex(ValueError, "noncanonical"):
                bazel_attempt.test_output_file(
                    {"uri": inside.as_uri().replace("artifact.txt", "%61rtifact.txt")}, root=root
                )
            traversal = root.as_uri() + "/../outside.txt"
            with self.assertRaisesRegex(ValueError, "outside the owned tree"):
                bazel_attempt.test_output_file({"uri": traversal}, root=root)

    def test_missing_second_configuration_is_not_covered_by_first_result(self):
        with tempfile.TemporaryDirectory(prefix="aobus-coverage-") as temporary:
            root = Path(temporary).resolve()
            archive = _file(root, "outputs.zip", "fixture")
            stock = _file(root, "test.lcov", "fixture")
            label = "//test:fixture"
            event = {
                "id": {
                    "testResult": {"label": label, "configuration": {"id": "one"}, "run": 1, "shard": 1, "attempt": 1}
                },
                "testResult": {
                    "status": "PASSED",
                    "testActionOutput": [
                        {"name": archive.name, "uri": archive.as_uri()},
                        {"name": stock.name, "uri": stock.as_uri()},
                    ],
                },
            }
            first = bazel_test_ownership.ConfiguredTarget(label, "one")
            other = bazel_test_ownership.ConfiguredTarget(label, "two")
            self.assertEqual(
                bazel_coverage._test_artifacts([event], frozenset({first}), root=root)[first][:2], (archive, stock)
            )
            with self.assertRaises(ValueError):
                bazel_coverage._test_artifacts([event], frozenset({first, other}), root=root)

    def test_stale_combined_report_is_not_used_for_a_new_invocation(self):
        with tempfile.TemporaryDirectory(prefix="aobus-coverage-") as temporary:
            tree = Path(temporary).resolve()
            execroot = tree / "state/output/execroot/_main"
            relative = "bazel-out/_coverage/_coverage_report.dat"
            report = _file(execroot, relative, "retained report")
            written = report.stat().st_mtime_ns // 1_000_000
            diagnostics = _file(
                tree,
                "coverage.stderr.log",
                f"INFO: LCOV coverage report is located at {report}\n and execpath is {relative}\n",
            )
            events = [
                {"id": {"started": {}}, "started": {"startTimeMillis": str(written - 5000)}},
                {"id": {"workspace": {}}, "workspaceInfo": {"localExecRoot": str(execroot)}},
                {"id": {"buildFinished": {}}, "finished": {"finishTimeMillis": str(written + 5000)}},
                {
                    "buildMetrics": {
                        "actionSummary": {"actionData": [{"mnemonic": "CoverageReport", "actionsExecuted": 1}]}
                    }
                },
            ]
            self.assertEqual(bazel_coverage._combined_artifact(events, diagnostics, tree), report)
            events[0]["started"]["startTimeMillis"] = str(written + 1)
            with self.assertRaises(ValueError):
                bazel_coverage._combined_artifact(events, diagnostics, tree)

    def test_bazel_92_unicode_artifact_decodes_to_native_path_once(self):
        with tempfile.TemporaryDirectory(prefix="aobus-coverage-") as temporary:
            root = Path(temporary).resolve()
            path = _file(root, "coverage-覆盖-Résumé %20/outputs.zip", "current archive")
            # Bazel 9.2's captured wire mixes raw Latin-1 with escapes for C1 bytes.
            wire = root.as_uri() + "/coverage-è¦%C2%86ç%C2%9B%C2%96-RÃ©sumÃ©%20%2520/outputs.zip"
            self.assertEqual(bazel_attempt.test_output_file({"uri": wire}, root=root), path)

    def test_partial_bep_retains_completed_archive_without_proving_success(self):
        with tempfile.TemporaryDirectory(prefix="aobus-coverage-") as temporary:
            root = Path(temporary).resolve()
            archive = _file(root, "testlogs/outputs.zip", "diagnostic archive")
            attempt = root / "attempt"
            attempt.mkdir()
            label = "//test:fixture"
            expected = frozenset({bazel_test_ownership.ConfiguredTarget(label, "one")})
            events = [
                {"id": {"started": {}}, "started": {"buildToolVersion": "9.2.0"}},
                {
                    "id": {"testResult": {"label": label, "configuration": {"id": "one"}}},
                    "testResult": {"testActionOutput": [{"name": archive.name, "uri": archive.as_uri()}]},
                },
            ]
            bep = _file(attempt, "coverage.bep.json", "\n".join(json.dumps(event) for event in events) + '\n{"id":')
            retention = bazel_coverage._retain_archives(bep, attempt, root, expected)
            self.assertEqual(
                [Path(row["retained"]).read_bytes() for row in retention["archives"]], [archive.read_bytes()]
            )
            with self.assertRaises(ValueError):
                bazel_coverage._events(bep)
