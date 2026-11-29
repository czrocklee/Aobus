"""Observe the Windows CI test-to-verification handoff; never decide its outcome."""

from __future__ import annotations

import faulthandler
import json
import os
import subprocess
import sys
import threading
import time
from pathlib import Path
from types import TracebackType
from typing import BinaryIO


class CompletionWatch:
    """Keep evidence outside the console pipe that may itself be stalled."""

    def __init__(self, attempt: Path, tree: Path, *, delay: float = 120, interval: float = 10):
        self.attempt = attempt
        self.tree = tree
        self.delay = delay
        self.interval = interval
        self._worker: subprocess.Popen[bytes] | None = None
        self._reader: threading.Thread | None = None

    def __enter__(self) -> CompletionWatch:
        return self

    def phase(self, phase: str, value: int | None = None) -> None:
        entry = {"time_ns": time.time_ns(), "phase": phase, "value": value}
        try:
            with (self.attempt / "phases.jsonl").open("a", encoding="utf-8") as stream:
                stream.write(json.dumps(entry) + "\n")
        except OSError:
            pass  # Diagnostics must not replace Bazel's status or a pending exception.

    def observe(self, phase: str, value: int) -> None:
        self.phase(phase, value)
        if phase != "client-start":
            return
        # The original Popen still owns the client at this point. Do not wait on
        # (or inherit a standard handle from) the real command in the observer.
        try:
            from ao.core.bazel_native import governed_base_executable

            creation = None
            if sys.platform == "win32":
                from ao.portal.windows_completion_snapshot import creation_filetime

                creation = creation_filetime(value)
                self.phase("client-creation-filetime", creation)
            self._worker = subprocess.Popen(
                [
                    str(governed_base_executable()),
                    "-I",
                    "-S",
                    "-B",
                    __file__,
                    str(self.attempt),
                    str(self.tree),
                    str(value),
                    str(creation or 0),
                    str(self.delay),
                    str(self.interval),
                ],
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=subprocess.DEVNULL,
                bufsize=0,
            )
            assert self._worker.stdout is not None
            self._reader = threading.Thread(target=self._stacks, args=(self._worker.stdout,), daemon=True)
            self._reader.start()
        except OSError, RuntimeError:
            self.phase("watch-unavailable")

    def _stacks(self, requests: BinaryIO) -> None:
        # The worker asks for snapshots on its private pipe, not GitHub's tee.
        with requests:
            for sample in (1, 2):
                if requests.read(1) != b"S":
                    break
                try:
                    with (self.attempt / f"python-{sample}.txt").open("w", encoding="utf-8") as stack:
                        faulthandler.dump_traceback(file=stack)
                except OSError, RuntimeError:
                    pass

    def __exit__(self, typ: type[BaseException] | None, exc: BaseException | None, tb: TracebackType | None) -> None:
        worker = self._worker
        if worker is None:
            return
        try:
            assert worker.stdin is not None
            worker.stdin.close()  # EOF also stops the worker if the portal is killed.
            # Allow an in-flight bounded native probe to reap its own child.
            # Killing the worker here could leave PowerShell or jcmd running.
            worker.wait(timeout=15)
            if self._reader is not None and self._reader.ident is not None:
                self._reader.join(timeout=1)
            elif worker.stdout is not None:
                worker.stdout.close()
        except OSError, subprocess.TimeoutExpired:
            self.phase("watch-stop-unconfirmed")


def _await_terminal(path: Path, stop: threading.Event, interval: float) -> bool:
    """Only arm after this invocation's successful finish AND its terminal BEP record."""
    position = 0
    success = False
    while not stop.is_set():
        try:
            with path.open("rb") as stream:
                stream.seek(position)
                for line in stream:
                    if not line.endswith(b"\n"):
                        break  # Retry this offset after Bazel finishes the record.
                    position += len(line)
                    if b'"buildFinished"' not in line and b'"lastMessage"' not in line:
                        continue
                    event = json.loads(line)
                    if "buildFinished" in event["id"]:
                        success = event.get("finished", {}).get("overallSuccess") is True
                    if event.get("lastMessage") is True:
                        return success
        except FileNotFoundError:
            pass
        if stop.wait(min(1, interval)):
            break
    return False


def _monitor(attempt: Path, tree: Path, pid: int, creation: int, delay: float, interval: float) -> None:
    from ao.portal import windows_completion_snapshot as native

    stop = threading.Event()

    def wait_for_parent() -> None:
        try:
            os.read(0, 1)  # No control payload: the owning portal closes its write end.
        finally:
            stop.set()

    threading.Thread(target=wait_for_parent, daemon=True).start()
    with native.client_process(pid, expected_filetime=creation) as client:
        if not _await_terminal(attempt / "tests.bep.json", stop, interval) or stop.wait(delay):
            return
        for sample in (1, 2):
            if sample == 2 and stop.wait(interval):
                break
            (attempt / f"sample-{sample}.json").write_text(
                json.dumps({"time_ns": time.time_ns(), "pid": pid}) + "\n", encoding="utf-8"
            )
            os.write(1, b"S")
            if sys.platform == "win32":
                native.capture(attempt, pid=pid, tree=tree, sample=sample, client=client, stop=stop)


if __name__ == "__main__":
    # The private process uses the same checkout/runfiles and pinned interpreter,
    # without site packages, user Python paths, or the workflow's output handles.
    sys.path.insert(0, str(Path(__file__).absolute().parents[2]))
    attempt_dir = Path(sys.argv[1])
    try:
        _monitor(
            attempt_dir, Path(sys.argv[2]), int(sys.argv[3]), int(sys.argv[4]), float(sys.argv[5]), float(sys.argv[6])
        )
    except Exception as error:
        (attempt_dir / "watch-error.txt").write_text(type(error).__name__ + "\n", encoding="utf-8")
