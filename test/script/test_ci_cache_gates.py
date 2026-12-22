"""CI cache promotion boundaries that a successful build cannot verify."""

import unittest

import yaml

from ao.core.paths import PROJECT_ROOT

_WORKFLOW = PROJECT_ROOT / ".github" / "workflows" / "ci.yml"
_JOBS = yaml.safe_load(_WORKFLOW.read_text(encoding="utf-8"))["jobs"]


def _step(job: str, name: str) -> dict:
    return next(step for step in _JOBS[job]["steps"] if step.get("name") == name)


def _condition(step: dict) -> str:
    return " ".join(step["if"].removeprefix("${{").removesuffix("}}").split())


class CachePromotionTest(unittest.TestCase):
    def test_only_trusted_jobs_restore_and_only_successful_main_or_isolated_dispatches_save(self):
        manual = "github.event_name == 'workflow_dispatch' && inputs.r2"
        enabled = "vars.AOBUS_BAZEL_R2_CACHE_AUTHORIZED == 'true'"
        main = "github.event_name == 'push' && github.ref == 'refs/heads/main'"
        pr = "github.event_name == 'pull_request' && github.event.pull_request.head.repo.full_name == github.repository"
        for job in ("linux", "macos", "windows"):
            with self.subTest(job=job):
                restore = _step(job, "Restore Bazel snapshot")
                save = _step(job, "Save Bazel snapshot")
                completion = _step(job, "Check Bazel completion")
                cutoff = _step(job, "Mark Bazel snapshot cutoff")
                steps = _JOBS[job]["steps"]
                self.assertLess(steps.index(restore), steps.index(cutoff))
                self.assertLess(steps.index(cutoff), steps.index(completion))
                self.assertEqual(
                    _condition(cutoff),
                    "github.event_name != 'pull_request' && steps.snapshot-restore.outcome != 'skipped'",
                )
                self.assertEqual(cutoff["shell"], "bash")
                self.assertEqual(cutoff["run"], _step("linux", "Mark Bazel snapshot cutoff")["run"])
                self.assertEqual(cutoff["continue-on-error"], restore["continue-on-error"])
                self.assertLess(steps.index(completion), steps.index(save))
                self.assertEqual(completion["id"], "bazel-check")
                self.assertNotIn("R2_", str(completion))
                self.assertNotIn("AOBUS_BAZEL_REMOTE_CACHE", str(completion))
                self.assertEqual(_condition(restore), f"({manual}) || ({enabled} && (({main}) || ({pr})))")
                self.assertEqual(
                    _condition(save),
                    f"success() && steps.bazel-check.outcome == 'success' && (({manual}) || ({enabled} && {main}))",
                )
                summary = _step(job, "Summarize native validation")["run"]
                for step, operation in ((restore, "restore"), (save, "save")):
                    self.assertIn(f'--{operation}-outcome "${{{{ steps.{step["id"]}.outcome }}}}"', summary)
                    self.assertIn(f"script/ao/portal/bazel_snapshot.py {operation}", step["run"])
                    self.assertEqual(
                        step["continue-on-error"], "${{ github.event_name != 'workflow_dispatch' || !inputs.r2 }}"
                    )

    def test_transfer_steps_bind_the_writer_without_a_pull_request_fallback(self):
        for job in ("linux", "macos", "windows"):
            with self.subTest(job=job):
                env = _step(job, "Restore Bazel snapshot")["env"]
                self.assertEqual(_step(job, "Save Bazel snapshot")["env"], env)
                self.assertEqual(env["R2_ENDPOINT"], "${{ secrets.R2_BAZEL_ENDPOINT }}")
                for key in ("ACCESS_KEY_ID", "SECRET_ACCESS_KEY"):
                    self.assertEqual(
                        env[f"R2_{key}"],
                        "${{ case(github.event_name == 'pull_request', "
                        f"secrets.R2_BAZEL_READ_{key}, secrets.R2_BAZEL_WRITE_{key}) "
                        "}}",
                    )

    def test_managed_tools_save_requires_successful_cache_population(self):
        for job, platform, producers in (
            ("macos", "macOS", ("vcpkg-prepare", "buildifier", "prettier")),
            (
                "windows",
                "Windows",
                ("windows-prerequisites", "windows-app-runtime", "vcpkg-prepare", "buildifier", "prettier"),
            ),
        ):
            with self.subTest(job=job):
                condition = _condition(_step(job, f"Save managed {platform} tools"))
                self.assertNotIn("||", condition)
                conditions = {term.strip() for term in condition.split("&&")}
                self.assertLessEqual({f"steps.{producer}.outcome == 'success'" for producer in producers}, conditions)


if __name__ == "__main__":
    unittest.main()
