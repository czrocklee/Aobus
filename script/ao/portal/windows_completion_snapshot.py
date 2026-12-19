"""Bounded native observations for the out-of-process Windows completion watchdog.

The only action it takes is :func:`release`, which ends the sampled Bazel
server while its frames still show the known remote-cache channel shutdown hang.
"""

from __future__ import annotations

import ctypes
import os
import re
import subprocess
import sys
import threading
import time
from collections.abc import Iterator
from contextlib import contextmanager
from dataclasses import dataclass
from pathlib import Path


@dataclass
class ClientProcess:
    pid: int
    handle: ctypes.c_void_p | None = None
    created: int | None = None
    reason: str = "not bound"


def _kernel() -> ctypes.CDLL:
    if sys.platform != "win32":
        raise OSError("not Windows")
    return ctypes.windll.kernel32


_OBSERVE = 0x101000  # SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION
_TERMINATE = _OBSERVE | 0x0001  # | PROCESS_TERMINATE


@contextmanager
def _process(pid: int, access: int = _OBSERVE) -> Iterator[ClientProcess]:
    process = ClientProcess(pid)
    if sys.platform == "win32" and 0 < pid <= 0xFFFFFFFF:
        kernel = _kernel()
        kernel.OpenProcess.restype = ctypes.c_void_p
        # Never inheritable.
        raw = kernel.OpenProcess(access, False, ctypes.c_ulong(pid))
        if raw:
            handle = ctypes.c_void_p(raw)
            try:
                # FILETIME is two consecutive DWORDs. Keep its full precision.
                times = [ctypes.c_uint64() for _ in range(4)]
                if kernel.GetProcessTimes(handle, *(ctypes.byref(t) for t in times)):
                    process.handle, process.created = handle, times[0].value
                else:
                    process.reason = "creation time unavailable"
                yield process
            finally:
                process.handle = None
                kernel.CloseHandle(handle)
            return
        process.reason = "OpenProcess unavailable"
    else:
        process.reason = "not Windows or invalid PID"
    yield process


def creation_filetime(pid: int) -> int | None:
    """Call while the spawning Popen still pins its child; no paths or command lines."""
    with _process(pid) as process:
        return process.created


@contextmanager
def client_process(pid: int, *, expected_filetime: int | None, access: int = _OBSERVE) -> Iterator[ClientProcess]:
    """Verify the spawner's identity before observing; never rebind at sample time."""
    if not expected_filetime:
        yield ClientProcess(pid, reason="original creation time unavailable")
        return
    with _process(pid, access) as process:
        if process.created is not None and process.created != expected_filetime:
            process.handle = None
            process.reason = "creation time mismatch"
        yield process


def _state(process: ClientProcess) -> tuple[str, str]:
    if not process.handle:
        return "unknown", process.reason
    kernel = _kernel()
    wait = kernel.WaitForSingleObject(process.handle, 0)
    if wait == 258:  # WAIT_TIMEOUT: nonsignaled process object.
        return "live", ""
    if wait == 0:
        code = ctypes.c_ulong()
        # A signaled process can actually have exited with STILL_ACTIVE (259).
        ok = kernel.GetExitCodeProcess(process.handle, ctypes.byref(code))
        return "exited", f"exit_code={code.value}" if ok else "exit_code=unavailable"
    return "unknown", "process wait failed"


def _bounded(argv: list[str], limit: int, seconds: int) -> tuple[str, bytes]:
    """Only the private pipe sees raw tool output. Never spool it to disk or stderr."""
    try:
        child = subprocess.Popen(argv, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    except OSError:
        return "tool unavailable", b""
    try:
        assert child.stdout is not None
        fd = child.stdout.fileno()
        if sys.platform == "win32":
            import _winapi
            import msvcrt

            handle = msvcrt.get_osfhandle(fd)
        else:
            os.set_blocking(fd, False)
        data = bytearray()
        deadline = time.monotonic() + seconds
        while (remaining := deadline - time.monotonic()) > 0:
            finished = child.poll() is not None
            count = min(65536, limit + 1 - len(data))
            try:
                # Read only available bytes. No reader thread or pending read to
                # strand at timeout, even if a descendant holds a pipe end open.
                if sys.platform == "win32":
                    count = min(count, int(_winapi.PeekNamedPipe(handle)[0]))
                chunk = os.read(fd, count) if count else b""
            except BlockingIOError, BrokenPipeError:
                chunk = b""
            if chunk:
                data.extend(chunk)
                if len(data) > limit:
                    return "truncated", bytes(data[:limit])
            elif finished:
                return ("tool failed", b"") if child.returncode else ("ok", bytes(data))
            else:
                time.sleep(min(0.02, remaining))
        return "timeout", b""
    except OSError:
        return "tool pipe unavailable", b""
    finally:
        try:
            if child.poll() is None:
                child.kill()
            child.wait(timeout=0.5)
        finally:
            if child.stdout is not None:
                child.stdout.close()


# Use the held client PID only. .NET takes an OS scheduler snapshot; only a
# waiting thread has a WaitReason. Never forward PowerShell diagnostic strings.
_THREADS = """
$ErrorActionPreference = 'Stop'
$threads = [Diagnostics.Process]::GetProcessById(PID_LITERAL).Threads
'count=' + $threads.Count
$threads | Select-Object -First 64 | ForEach-Object {
    $state = $_.ThreadState
    $reason = if ($state -eq 'Wait') { $_.WaitReason } else { 'NA' }
    'tid={0} state={1} reason={2}' -f $_.Id,$state,$reason
}
"""


def _threads(pid: int) -> list[str]:
    shell = Path(os.environ["SystemRoot"]) / "System32/WindowsPowerShell/v1.0/powershell.exe"
    argv = [
        str(shell),
        "-NoLogo",
        "-NoProfile",
        "-NonInteractive",
        "-Command",
        _THREADS.replace("PID_LITERAL", str(pid)),
    ]
    status, data = _bounded(argv, 8192, 3)
    rows = [s for s in data.decode("ascii", "replace").splitlines() if re.fullmatch(r"tid=\d+ state=\w+ reason=\w+", s)]
    count = re.match(rb"count=(\d{1,8})\r?\n", data)
    if status != "ok" or not count:
        return [f"threads=unavailable ({status})"]
    if not rows:
        return [f"threads={int(count[1])} (count only; scheduler rows unavailable)"]
    return [f"threads={int(count[1])} (first 64)", *rows]


def _marker(path: Path) -> int:
    with path.open("rb") as marker:
        text = marker.read(32)
    if not re.fullmatch(rb"[1-9][0-9]{0,19}\s*", text) or len(text) == 32:
        raise ValueError("invalid server identity marker")
    return int(text)


def _image(process: ClientProcess) -> Path | None:
    buf = ctypes.create_unicode_buffer(32768)
    length = ctypes.c_ulong(len(buf))
    if _kernel().QueryFullProcessImageNameW(process.handle, 0, buf, ctypes.byref(length)):
        return Path(buf.value)
    return None


_HEADER = re.compile(rb'^".*" #\d+\b.*\btid=0x[A-Fa-f0-9]+\s+nid=(?:0x)?[A-Fa-f0-9]+\b')
_STATE = re.compile(
    rb"\s+java\.lang\.Thread\.State: (NEW|RUNNABLE|BLOCKED|WAITING|TIMED_WAITING|TERMINATED)(?: \([a-z ]+\))?"
)
_FRAME = re.compile(rb"\s+at (?:[\w.@-]+/)?([\w.$<>]+)\([^()]*\)")


def _stacks(data: bytes) -> list[str]:
    # Never copy a thread header/name, arguments, source locations, paths,
    # locks, tool banners, attach errors, or arbitrary diagnostic lines.
    rows: list[str] = []
    after_header = in_thread = False
    for line in data.splitlines():
        if line.startswith(b'"'):
            after_header, in_thread = bool(_HEADER.match(line)), False
            continue
        if after_header and (match := _STATE.fullmatch(line)):
            rows.append("thread state=" + match[1].decode("ascii"))
            in_thread = True
        elif in_thread and (frame := _FRAME.fullmatch(line)) and len(frame[1]) <= 300:
            rows.append("  at " + frame[1].decode("ascii"))
        elif not line:
            in_thread = False
        after_header = False
        if len(rows) >= 2048:
            rows.append("stack rows truncated")
            break
    return rows


_HISTOGRAM = re.compile(
    rb"\s*\d+:\s+(\d+)\s+\d+\s+((?:io\.grpc|io\.netty|com\.google\.devtools\.build\.lib\.remote)\.[\w.$]+)\b.*"
)
_HANG_FRAMES = (
    "  at io.grpc.internal.ManagedChannelImpl.awaitTermination",
    "  at com.google.devtools.build.lib.remote.grpc.ChannelConnectionFactory$ChannelConnection.close",
    "  at com.google.devtools.build.lib.remote.GrpcCacheClient.close",
)


def _histogram(data: bytes) -> list[str]:
    rows = [
        f"class instances={int(match[1])} {match[2].decode('ascii')}"
        for line in data.splitlines()
        if (match := _HISTOGRAM.fullmatch(line)) and len(match[2]) <= 300
    ]
    return rows[:400]


def channel_close_hang(rows: list[str]) -> bool:
    """Recognize one thread blocked closing Bazel's remote-cache gRPC channel."""
    thread: list[str] = []
    for row in [*rows, "thread state=END"]:
        if row.startswith("thread state="):
            frames = [frame for frame in thread if frame in _HANG_FRAMES]
            if frames == list(_HANG_FRAMES):
                return True
            thread = []
        else:
            thread.append(row)
    return False


ServerIdentity = tuple[int, int]
"""A Bazel server JVM's PID and creation FILETIME."""


@contextmanager
def _bound_server(identity: ServerIdentity, access: int = _OBSERVE) -> Iterator[tuple[ClientProcess | None, str]]:
    """Open exactly this live Java process, or report why it is not available."""
    pid, created = identity
    with client_process(pid, expected_filetime=created, access=access) as server:
        if not server.handle:
            yield None, "server identity unverified"
            return
        image = _image(server)
        if not image or image.name.lower() != "java.exe" or _state(server)[0] != "live":
            yield None, "not a live Java server"
            return
        yield server, str(image)


def _marked_server(tree: Path) -> ServerIdentity:
    directory = tree / "state/output/server"
    return _marker(directory / "server.pid.txt"), _marker(directory / "server.starttime")


def _jcmd(image: str) -> Path | None:
    tool = Path(image).with_name("jcmd.exe")
    if tool.is_file():
        return tool
    home = Path(os.environ.get("JAVA_HOME", ""))
    if home.is_absolute() and (home / "bin/jcmd.exe").is_file():
        return home / "bin/jcmd.exe"
    return None


def _thread_print(tool: Path, pid: int) -> tuple[str, list[str]]:
    status, raw = _bounded([str(tool), str(pid), "Thread.print"], 1 << 20, 6)
    stacks = _stacks(raw)
    if not any(row.startswith("  at ") for row in stacks):
        status = f"unavailable ({status}; no method frames)"
    return status, stacks


def _jvm(tree: Path) -> tuple[list[str], ServerIdentity | None]:
    """Sample the output base's server; return its identity only when it shows the hang."""
    try:
        identity = _marked_server(tree)
        with _bound_server(identity) as (server, detail):
            # Pin the verified server through the sample; a bare PID, a Java image,
            # or the PID file's modification time is insufficient on its own.
            if server is None or _marked_server(tree) != identity:
                return [f"jvm=unavailable ({detail if server is None else 'server identity unverified'})"], None
            rows = [f"jvm_pid={server.pid} creation_filetime={server.created}"]
            tool = _jcmd(detail)
            if tool is None:
                return [*rows, "stacks=unavailable (jcmd not found beside Java or in JAVA_HOME)"], None
            status, stacks = _thread_print(tool, server.pid)
            rows += [f"stacks={status}", *stacks]
            if not channel_close_hang(stacks):
                return rows, None
            # Live-object counts tell which channel component never terminated.
            status, raw = _bounded([str(tool), str(server.pid), "GC.class_histogram"], 1 << 23, 30)
            return [*rows, f"histogram={status}", *_histogram(raw)], identity
    except OSError, ValueError, subprocess.TimeoutExpired:
        return ["jvm=unavailable (output-base identity marker or server query inaccessible)"], None


def release(client: ClientProcess, identity: ServerIdentity, stop: threading.Event) -> str:
    """End the sampled server only while it still blocks the original client."""
    try:
        with _bound_server(identity, _TERMINATE) as (server, detail):
            if server is None or not server.handle:
                return f"skipped ({detail})"
            tool = _jcmd(detail)
            if tool is None or not channel_close_hang(_thread_print(tool, server.pid)[1]):
                return "skipped (server no longer shows the channel-close hang)"
            if _state(client)[0] != "live":
                return "skipped (client no longer waiting)"
            # The portal can disarm the watch during the frame probe above.
            if stop.is_set():
                return "skipped (watch disarmed)"
            kernel = _kernel()
            if not kernel.TerminateProcess(server.handle, 1):
                return "failed (TerminateProcess)"
            if kernel.WaitForSingleObject(server.handle, 30000) != 0:
                return "failed (server still running)"
            return "terminated"
    except OSError, ValueError, subprocess.TimeoutExpired:
        return "skipped (server query inaccessible)"


def capture(
    directory: Path, *, pid: int, tree: Path, sample: int, client: ClientProcess, stop: threading.Event | None = None
) -> ServerIdentity | None:
    """Publish client state first: an interrupted slow probe must not lose that answer.

    Return the server's identity when a live client waits on it stuck closing
    its remote-cache channel.
    """
    process = client if client.pid == pid else ClientProcess(pid, reason="bound PID mismatch")
    state, detail = _state(process)
    directory.mkdir(parents=True, exist_ok=True)
    with (directory / f"native-{sample}.txt").open("w", encoding="utf-8") as output:
        output.write(f"client_pid={pid}\nclient_state={state}" + (f" {detail}" if detail else "") + "\n")
        if process.handle:
            output.write(f"client_creation_filetime={process.created}\n")
        output.flush()
        if state == "live":
            try:
                rows = _threads(pid)
            except KeyError, OSError, subprocess.TimeoutExpired:
                rows = ["threads=unavailable (OS query failed)"]
        else:
            rows = ["threads=unavailable (no verified live client)"]
        output.write("\n".join(rows) + "\n")
        output.flush()
        identity = None
        if stop is not None and stop.is_set():
            rows = ["jvm=skipped (watch disarmed)"]
        elif sys.platform == "win32":
            rows, identity = _jvm(tree)
        else:
            rows = ["jvm=unavailable (not Windows)"]
        output.write("\n".join(rows) + "\n")
    return identity if state == "live" else None
