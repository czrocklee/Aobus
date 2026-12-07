"""Shared spy for ``phases.measure`` calls; validation of the real recorder lives in ``test_phases.py``."""

from __future__ import annotations

from ao.core import phases


class _RecordedPhase:
    """Context-manager view over one recorded call; assignment writes back the record."""

    def __init__(self, record: dict[str, object]) -> None:
        self._record = record

    def __enter__(self) -> _RecordedPhase:
        return self

    def __exit__(self, exc_type: object, exc_value: object, traceback: object) -> bool:
        return False

    @property
    def status(self) -> object:
        return self._record["status"]

    @status.setter
    def status(self, value: object) -> None:
        self._record["status"] = value


class PhaseRecorder:
    """``phases.measure`` spy recording phase name, metadata, and status assignments.

    Arguments are validated by the real ``phases.validate_metadata``. ``status`` holds only what the measured body
    assigned (default 0, which the configure-failure tests rely on); no END record, status mapping, or log I/O is
    simulated.
    """

    def __init__(self) -> None:
        self.records: list[dict[str, object]] = []

    def measure(self, phase: str, **metadata: object) -> _RecordedPhase:
        phases.validate_metadata(phase, **metadata)
        record: dict[str, object] = {"name": phase, **metadata, "status": 0}
        self.records.append(record)
        return _RecordedPhase(record)
