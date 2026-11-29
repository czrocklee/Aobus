"""Process regressions for the Bazel client completion watchdog."""

import io
import json
import os
import re
import sys
import tempfile
import time
import unittest
from concurrent.futures import ThreadPoolExecutor
from contextlib import redirect_stdout
from pathlib import Path
from unittest import mock

from ao.core import proc
from ao.portal import windows_completion_snapshot
from ao.portal.windows_completion_watch import CompletionWatch, _await_terminal

_HANG_GUARD = 40
_RUNNER_FRAME = re.compile(r'[/\\]ao[/\\]core[/\\]proc\.py", line \d+ in (?:run|drain)\b')
_CHILD = r"""
import os
import sys
import time
from pathlib import Path

attempt, code, guard = Path(sys.argv[1]), int(sys.argv[2]), float(sys.argv[3])
sys.stdout.buffer.write(f"ready {os.getpid()}\n".encode("ascii"))
sys.stdout.flush()
with (attempt / "tests.bep.json").open("wb") as bep:
    bep.write(b'{"id":{"buildFinished":{}},"finished":{"overallSuccess":true,"exitCode":{"name":"SUCCESS","code":0}}}\n')
    bep.write(b'{"id":{"buildMetrics":{}},"buildMetrics":{},"lastMessage":true}')
    bep.flush()
    bep.write(b"\n")
if not code:
    deadline = time.monotonic() + guard
    while not (attempt / "release").exists():
        if time.monotonic() >= deadline:
            raise TimeoutError("test controller did not release the child")
        time.sleep(0.02)
sys.stderr.buffer.write(b"natural exit\n")
raise SystemExit(code)
"""


class WindowsCompletionWatchTest(unittest.TestCase):
    def setUp(self):
        self.tree = Path(self.enterContext(tempfile.TemporaryDirectory(prefix="completion-watch-")))
        self.attempt = self.tree / "attempt"
        self.attempt.mkdir()

    def _read_when(self, name, ready):
        deadline = time.monotonic() + _HANG_GUARD
        while time.monotonic() < deadline:
            try:
                text = (self.attempt / name).read_text(encoding="utf-8")
            except FileNotFoundError:
                pass
            else:
                if ready(text):
                    return text
            time.sleep(0.02)
        self.fail(f"{name} was not ready while the child was held open")

    def _assert_samples(self, pid):
        for index in (1, 2):
            sample = self._read_when(f"sample-{index}.json", lambda text: text.endswith("\n"))
            self.assertEqual(json.loads(sample)["pid"], pid)
            self._read_when(f"python-{index}.txt", _RUNNER_FRAME.search)
            if sys.platform == "win32":
                native = self._read_when(f"native-{index}.txt", lambda text: "jvm=" in text and text.endswith("\n"))
                phases = {event["phase"]: event["value"] for event in self._phases()}
                creation = phases["client-creation-filetime"]
                self.assertGreater(creation, 0)
                self.assertIn(f"client_pid={pid}\nclient_state=live\nclient_creation_filetime={creation}\n", native)
                self.assertRegex(native, r"(?m)^threads=(?:\d+ |unavailable )")

    def _phases(self):
        return [json.loads(row) for row in (self.attempt / "phases.jsonl").read_text(encoding="utf-8").splitlines()]

    def _run_child(self, code):
        # A Windows venv redirector has a different PID from its Python child.
        python = sys.executable
        if sys.platform == "win32" and sys.prefix != sys.base_prefix:
            python = str(Path(sys.base_prefix) / "python.exe")
        argv = [python, "-I", "-B", "-c", _CHILD, str(self.attempt), str(code), str(_HANG_GUARD)]
        log = self.attempt / "client.log"
        with (
            io.TextIOWrapper(io.BytesIO(), encoding="utf-8") as output,
            redirect_stdout(output),
            log.open("wb", buffering=0) as sink,
            CompletionWatch(self.attempt, self.tree, delay=120 if code else 0, interval=0.05) as watch,
            ThreadPoolExecutor(max_workers=1) as executor,
        ):
            pending = executor.submit(proc.run, argv, cwd=self.tree, log=sink, observe=watch.observe)
            if not code:
                try:
                    first_line = self._read_when(log.name, lambda text: text.endswith("\n"))
                    pid = int(first_line.removeprefix("ready "))
                    self._assert_samples(pid)
                    self.assertEqual(output.buffer.getvalue(), first_line.encode("ascii"))
                finally:
                    (self.attempt / "release").touch()
            status = pending.result(timeout=_HANG_GUARD)
            watch.phase("bazel-returned")
            self.assertEqual(output.buffer.getvalue(), log.read_bytes())
            self.assertRegex(output.buffer.getvalue(), rb"\Aready \d+\nnatural exit\n\Z")
            return status

    def test_samples_a_live_client_after_terminal_success_then_preserves_output_and_status(self):
        self.assertEqual(self._run_child(0), 0)

    def test_successful_bep_does_not_override_nonzero_client_exit(self):
        self.assertEqual(self._run_child(7), 7)
        self.assertIn(("client-exit", 7), [(event["phase"], event["value"]) for event in self._phases()])
        self.assertFalse(list(self.attempt.glob("sample-*.json")))

    def test_leaving_scope_reaps_the_watchdog_with_a_second_sample_pending(self):
        (self.attempt / "tests.bep.json").write_text(
            '{"id":{"buildFinished":{}},"finished":{"overallSuccess":true}}\n'
            '{"id":{"buildMetrics":{}},"lastMessage":true}\n',
            encoding="utf-8",
        )
        with CompletionWatch(self.attempt, self.tree, delay=0, interval=3600) as watch:
            watch.observe("client-start", os.getpid())
            worker = watch._worker
            self.assertIsNotNone(worker)
            # If the contract breaks, clean up this exact child after the assertion.
            self.addCleanup(worker.wait, timeout=_HANG_GUARD)
            self.addCleanup(worker.kill)
            self._read_when("python-1.txt", bool)
            if sys.platform == "win32":
                self._read_when("native-1.txt", lambda text: "jvm=unavailable" in text)
            self.assertIsNone(worker.poll())

        # poll()/wait() here could reap the worker on behalf of the owner.
        self.assertEqual(worker.returncode, 0, "scope exit did not reap the watchdog")
        self.assertFalse((self.attempt / "sample-2.json").exists())

    def test_incomplete_or_failed_graph_does_not_arm_the_watch(self):
        path = self.attempt / "tests.bep.json"
        finished = '{"id":{"buildFinished":{}},"finished":{"overallSuccess":true}}\n'
        last = '{"id":{"buildMetrics":{}},"lastMessage":true}\n'
        for contents in (finished, last, finished + last.rstrip(), finished.replace("true", "false") + last):
            with self.subTest(contents=contents):
                path.write_text(contents, encoding="utf-8")
                stop = mock.Mock()
                stop.is_set.return_value = False
                stop.wait.return_value = True  # Disarm after inspecting the available records once.
                self.assertFalse(_await_terminal(path, stop, 1))

    def test_jvm_artifact_keeps_frames_but_not_thread_names_or_arbitrary_text(self):
        output = (
            b'"private thread name" #1 [12] prio=5 tid=0x0011 nid=0x000c runnable\n'
            b"  java.lang.Thread.State: RUNNABLE\n  at pkg.Work.run(Private.java:6)\n"
        )
        rows = windows_completion_snapshot._stacks(output + b"tool diagnostic: private data\n")
        self.assertEqual(rows, ["thread state=RUNNABLE", "  at pkg.Work.run"])


if __name__ == "__main__":
    unittest.main()
