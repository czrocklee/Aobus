"""Process regressions for the Bazel client completion watchdog."""

import contextlib
import io
import json
import os
import re
import sys
import tempfile
import threading
import time
import unittest
from concurrent.futures import ThreadPoolExecutor
from contextlib import redirect_stdout
from pathlib import Path
from unittest import mock

from ao.core import proc
from ao.portal import windows_completion_snapshot, windows_completion_watch
from ao.portal.windows_completion_watch import RELEASE_NAME, CompletionWatch, _await_terminal, _release

_HANG_GUARD = 40
_JVM_A = (4242, 1001)
_JVM_B = (4343, 1002)
_TERMINAL_BEP = (
    '{"id":{"buildFinished":{}},"finished":{"overallSuccess":true}}\n{"id":{"buildMetrics":{}},"lastMessage":true}\n'
)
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

    def test_only_one_thread_closing_the_remote_cache_channel_is_the_known_hang(self):
        # Frames as recorded in the hung Windows runs.
        closing = [
            "thread state=TIMED_WAITING",
            "  at java.util.concurrent.CountDownLatch.await",
            "  at io.grpc.internal.ManagedChannelImpl.awaitTermination",
            "  at io.grpc.internal.ForwardingManagedChannel.awaitTermination",
            "  at com.google.devtools.build.lib.remote.grpc.ChannelConnectionFactory$ChannelConnection.close",
            "  at com.google.devtools.build.lib.remote.grpc.SharedConnectionFactory.close",
            "  at com.google.devtools.build.lib.remote.GrpcCacheClient.close",
            "  at com.google.devtools.build.lib.remote.CombinedCache.deallocate",
        ]
        idle = ["thread state=RUNNABLE", "  at io.netty.channel.nio.NioEventLoop.run"]
        hang = windows_completion_snapshot.channel_close_hang
        self.assertTrue(hang(["jvm_pid=1 creation_filetime=2", "stacks=ok", *idle, *closing, *idle]))
        self.assertFalse(hang([*closing[:4], *idle, *closing[4:]]))
        self.assertFalse(hang([row for row in closing if "GrpcCacheClient" not in row]))
        self.assertFalse(hang(["stacks=unavailable (timeout; no method frames)"]))

    def test_histogram_keeps_only_remote_cache_transport_counts(self):
        output = (
            b" num     #instances         #bytes  class name (module)\n"
            b"-------------------------------------------------------\n"
            b"   1:        123456       9876543  [B (java.base@21.0.8)\n"
            b"   2:             3            144  io.grpc.internal.InternalSubchannel\n"
            b"   3:             1             72  io.netty.channel.nio.NioEventLoop$1/0x0000012345 (private)\n"
            b"   4:             2             64  com.google.devtools.build.lib.remote.GrpcCacheClient\n"
            b"   5:             9             99  com.example.private.Secret\n"
            b"Total        123462       9876822\n"
        )
        self.assertEqual(
            windows_completion_snapshot._histogram(output),
            [
                "class instances=3 io.grpc.internal.InternalSubchannel",
                "class instances=1 io.netty.channel.nio.NioEventLoop$1",
                "class instances=2 com.google.devtools.build.lib.remote.GrpcCacheClient",
            ],
        )

    def test_release_is_reported_only_after_the_server_was_terminated(self):
        watch = CompletionWatch(self.attempt, self.tree)
        self.assertFalse(watch.released())
        for outcome, released in (("terminated", True), ("skipped (not a live Java server)", False)):
            with self.subTest(outcome=outcome):

                def end_server(outcome=outcome):
                    record = json.loads((self.attempt / RELEASE_NAME).read_text(encoding="utf-8"))
                    self.assertEqual(record["outcome"], "pending")
                    return outcome

                _release(self.attempt, end_server)
                self.assertEqual(watch.released(), released)

    def _watch(self, samples):
        (self.attempt / "tests.bep.json").write_text(_TERMINAL_BEP, encoding="utf-8")
        with (
            mock.patch.object(windows_completion_watch.os, "write"),
            mock.patch.object(windows_completion_snapshot, "capture", side_effect=samples),
            mock.patch.object(windows_completion_snapshot, "release", return_value="terminated") as release,
        ):
            windows_completion_watch._watch(self.attempt, self.tree, 7, 0, 0, 0, threading.Event())
        return release

    def test_release_binds_to_the_one_jvm_both_samples_saw_hung(self):
        release = self._watch([_JVM_A, _JVM_A])
        release.assert_called_once()
        self.assertEqual(release.call_args.args[1], _JVM_A)
        self.assertTrue(CompletionWatch(self.attempt, self.tree).released())

    def test_samples_from_different_or_unhung_jvms_never_release(self):
        for samples in ([_JVM_A, _JVM_B], [_JVM_A, None], [None, _JVM_A], [None, None]):
            with self.subTest(samples=samples):
                self._watch(samples).assert_not_called()
                self.assertFalse((self.attempt / RELEASE_NAME).exists())


_HUNG = ("thread state=TIMED_WAITING", *windows_completion_snapshot._HANG_FRAMES)


class ReleaseTest(unittest.TestCase):
    def release(self, *, bound=True, stacks=_HUNG, client_state="live", disarm=False):
        server = windows_completion_snapshot.ClientProcess(_JVM_A[0], handle=mock.sentinel.handle, created=_JVM_A[1])
        opened = []

        def bound_server(identity, access):
            opened.append(identity)
            return contextlib.nullcontext(
                (server, "C:/jdk/bin/java.exe") if bound else (None, "not a live Java server")
            )

        kernel = mock.Mock(**{"TerminateProcess.return_value": 1, "WaitForSingleObject.return_value": 0})
        stop = threading.Event()

        def thread_print(tool, pid):
            if disarm:
                stop.set()  # The portal returns while the final probe runs.
            return "ok", list(stacks)

        snapshot = windows_completion_snapshot
        with (
            mock.patch.object(snapshot, "_bound_server", side_effect=bound_server),
            mock.patch.object(snapshot, "_jcmd", return_value=Path("jcmd.exe")),
            mock.patch.object(snapshot, "_thread_print", side_effect=thread_print),
            mock.patch.object(snapshot, "_state", return_value=(client_state, "")),
            mock.patch.object(snapshot, "_kernel", return_value=kernel),
        ):
            outcome = snapshot.release(snapshot.ClientProcess(7), _JVM_A, stop)
        # The output base's current markers are never consulted.
        self.assertEqual(opened, [_JVM_A])
        return outcome, kernel.TerminateProcess

    def test_terminates_the_sampled_server_while_it_still_blocks_the_client(self):
        outcome, terminate = self.release()
        self.assertEqual(outcome, "terminated")
        terminate.assert_called_once_with(mock.sentinel.handle, 1)

    def test_any_changed_condition_leaves_the_server_running(self):
        for changed in (
            {"bound": False},
            {"stacks": ["thread state=RUNNABLE", "  at pkg.Work.run"]},
            {"client_state": "exited"},
            {"disarm": True},
        ):
            with self.subTest(changed=changed):
                outcome, terminate = self.release(**changed)
                self.assertTrue(outcome.startswith("skipped"), outcome)
                terminate.assert_not_called()


if __name__ == "__main__":
    unittest.main()
