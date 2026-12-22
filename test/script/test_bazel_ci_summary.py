"""CI summaries distinguish execution, cached results, failures and missing evidence."""

import io
import json
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path

from ao.portal import bazel_ci_summary, completion


class CiSummaryTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tree = Path(tmp.name)
        self.attempt = self.tree / "checks/fastbuild/check-one"
        self.attempt.mkdir(parents=True)

    def render(self, *args):
        with redirect_stdout(io.StringIO()) as output:
            self.assertEqual(bazel_ci_summary.main(["--tree", str(self.tree), *args]), 0)
        return output.getvalue()

    def events(self, *events):
        (self.attempt / "tests.bep.json").write_text("\n".join(map(json.dumps, events)), encoding="utf-8")

    def test_windows_tests_failed_exit_code_without_overall_success_is_a_failure(self):
        # Shape from PR #158's Windows BEP; protobuf omits the false boolean.
        self.events({"finished": {"exitCode": {"name": "TESTS_FAILED", "code": 3}}}, {"lastMessage": True})
        text = self.render()
        self.assertIn("test graph status **failed (TESTS_FAILED)**", text)
        self.assertNotIn("unknown (TESTS_FAILED)", text)

    def test_no_log_or_truncated_stream_can_establish_success(self):
        (self.attempt / "test.log").write_text("bazel failed to start\n", encoding="utf-8")
        self.assertIn("completion status is unknown", self.render())
        self.events({"finished": {"overallSuccess": True, "exitCode": {"name": "SUCCESS"}}})
        text = self.render()
        self.assertIn("status **incomplete", text)
        self.assertNotIn("passed (SUCCESS)", text)

    def test_summary_appends_distinct_configured_tests_and_separate_cache_counters(self):
        def summary(label, config, runs=1, cached=0):
            return {
                "id": {"testSummary": {"label": label, "configuration": {"id": config}}},
                "testSummary": {"overallStatus": "PASSED", "totalRunCount": runs, "totalNumCached": cached},
            }

        self.events(
            summary("//test:unit", "a"),
            summary("@@//test:unit", "a", cached=1),
            summary("//test:unit", "b", runs=2),
            {"finished": {"overallSuccess": True, "exitCode": {"name": "SUCCESS"}}},
            {
                "lastMessage": True,
                "buildMetrics": {
                    "actionSummary": {
                        "actionCacheStatistics": {"hits": 4},
                        "runnerCount": [{"name": "disk cache hit", "count": 2}],
                    }
                },
            },
        )
        path = self.tree / "summary.md"
        path.write_text("prior content\n", encoding="utf-8")
        self.render("--github-summary", str(path))
        text = path.read_text(encoding="utf-8")
        self.assertTrue(text.startswith("prior content\n"))
        self.assertIn("2 passed target(s), 2 uncached Bazel test run(s), 1 cached run(s)", text)
        self.assertIn("4 hit(s), 0 miss(es)", text)
        self.assertIn("disk cache hit: 2", text)

    def backend_report(self):
        xml = self.tree / "test.xml"
        self.events(
            {
                "id": {"testResult": {"label": "//core/audio:backend_test"}},
                "testResult": {"status": "PASSED", "testActionOutput": [{"name": "test.xml", "uri": xml.as_uri()}]},
            },
        )
        return self.attempt / "tests.bep.json", xml

    def test_passing_backend_target_needs_catch_output_to_report_no_hardware_cases(self):
        bep, xml = self.backend_report()
        self.assertIn("unavailable", bazel_ci_summary.wasapi_case_note(bep, self.tree))
        xml.write_text(
            '<testsuites><testsuite name="backend_test.native.exe" tests="0"><properties><property name="random-seed"/>'
            "</properties></testsuite></testsuites>",
            encoding="utf-8",
        )
        with redirect_stdout(io.StringIO()) as console:
            completion._report_wasapi(bep, self.tree)
        note = console.getvalue().strip()
        self.assertIn("not run (no cases selected)", note)
        # The CI summary describes this attempt even after Bazel replaces the mutable testlog.
        xml.write_text('<testsuites><testsuite tests="1"><testcase/></testsuite></testsuites>', encoding="utf-8")
        self.assertIn("unavailable", bazel_ci_summary.wasapi_case_note(bep, self.tree))
        self.assertIn(note, self.render())

    def test_backend_attempt_keeps_case_results_after_the_next_run_replaces_the_xml(self):
        bep, xml = self.backend_report()
        xml.write_text(
            '<testsuites><testsuite name="backend_test.native.exe" tests="5"><properties>'
            '<property name="random-seed"/></properties><testcase name="endpoint" status="run"/>'
            '<testcase name="playback" status="run"><skipped type="SKIP"/></testcase></testsuite></testsuites>',
            encoding="utf-8",
        )
        with redirect_stdout(io.StringIO()):
            completion._report_wasapi(bep, self.tree)
        xml.unlink()
        summary = self.render()
        self.assertIn("endpoint (ran)", summary)
        self.assertIn("playback (skipped)", summary)

    def test_missing_wasapi_note_is_only_expected_for_windows_attempts(self):
        self.backend_report()
        self.assertNotIn("WASAPI", self.render())
        self.assertIn("WASAPI hardware cases: unavailable (no attempt note)", self.render("--expect-wasapi"))

    def test_backend_failure_is_reported_even_without_xml(self):
        self.events({"id": {"testResult": {"label": "//core/audio:backend_test"}}, "testResult": {"status": "FAILED"}})
        note = bazel_ci_summary.wasapi_case_note(self.attempt / "tests.bep.json", self.tree)
        self.assertIn("not evaluated (Bazel result: FAILED)", note)

    def test_damaged_wasapi_note_does_not_hide_the_bazel_verdict(self):
        self.events({"finished": {"exitCode": {"name": "TESTS_FAILED", "code": 3}}}, {"lastMessage": True})
        (self.attempt / "wasapi.txt").write_bytes(b"\xff")
        summary = self.render()
        self.assertIn("failed (TESTS_FAILED)", summary)
        self.assertIn("WASAPI hardware cases: unavailable", summary)

    def test_an_attempt_with_a_receipt_is_not_counted_again_from_its_bep(self):
        (self.attempt / "receipt.json").write_text(json.dumps({"schema": 1, "status": "passed"}), encoding="utf-8")
        self.events({"finished": {"overallSuccess": True}}, {"lastMessage": True})
        text = self.render()
        self.assertIn("#### `checks/fastbuild/check-one/receipt.json`", text)
        self.assertNotIn("#### `checks/fastbuild/check-one/tests.bep.json`", text)

    def test_snapshot_restore_and_save_have_independent_evidence(self):
        (self.attempt / "restore.json").write_text(
            json.dumps({"schemaVersion": 1, "status": "hit", "bytes": 123, "seconds": 1.2}), encoding="utf-8"
        )
        self.assertIn("Restore: not recorded", self.render())
        args = ("--snapshot-dir", str(self.attempt))
        text = self.render(*args)
        self.assertIn("Restore: hit; 123 bytes; 1.2 s", text)
        self.assertIn("Save: not recorded", text)
        (self.attempt / "save.json").write_text(
            json.dumps({"schemaVersion": 1, "status": "saved", "bytes": 456}), encoding="utf-8"
        )
        self.assertIn(
            "- Save: saved; 456 bytes; step: success", self.render(*args, "--save-outcome", "success").splitlines()
        )

    def test_interrupted_and_skipped_steps_are_distinct_without_receipts(self):
        lines = self.render(
            "--snapshot-dir", str(self.attempt), "--restore-outcome", "failure", "--save-outcome", "skipped"
        ).splitlines()
        self.assertIn("- Restore: not recorded; step: failure", lines)
        self.assertIn("- Save: not recorded; step: skipped", lines)

    def test_receipts_cannot_claim_success_for_the_wrong_operation(self):
        for operation, status in (("restore", "saved"), ("save", "hit"), ("save", "miss")):
            with self.subTest(operation=operation, status=status):
                (self.attempt / f"{operation}.json").write_text(
                    json.dumps({"schemaVersion": 1, "status": status}), encoding="utf-8"
                )
                self.assertIn(f"- {operation.title()}: unavailable", self.render("--snapshot-dir", str(self.attempt)))

    def test_bad_snapshot_evidence_does_not_hide_a_recorded_failure(self):
        (self.attempt / "save.json").write_text(
            json.dumps({"schemaVersion": 1, "status": "failed", "bytes": True, "seconds": -1}), encoding="utf-8"
        )
        for report in (
            '{"status": "hit",',
            '{"schemaVersion": true, "status": "hit"}',
            '{"schemaVersion": 1, "status": []}',
        ):
            with self.subTest(report=report):
                (self.attempt / "restore.json").write_text(report, encoding="utf-8")
                lines = self.render("--snapshot-dir", str(self.attempt)).splitlines()
                self.assertIn("- Restore: unavailable; step: unknown", lines)
                self.assertIn("- Save: failed; step: unknown", lines)


if __name__ == "__main__":
    unittest.main()
