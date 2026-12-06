"""Client for the layout worker process (`layout_worker.py`)."""

import json
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path

WORKSPACE_ROOT = Path(__file__).resolve().parents[2]


class LayoutUnavailable(RuntimeError):
    """The layout worker could not start or stopped answering."""


class LayoutPageError(RuntimeError):
    """The worker is fine but could not analyse one page."""


@dataclass(frozen=True)
class LayoutBox:
    """A detected page region, in PDF points from the page's top-left corner."""

    label: str
    score: float
    x0: float
    y0: float
    x1: float
    y1: float


class LayoutClient:
    """Starts the worker on first use; one request at a time."""

    def __init__(self, command: list[str] | None = None):
        self.command = command or [sys.executable, "-m", "backend.documents.layout_worker"]
        self._process: subprocess.Popen[str] | None = None

    def boxes(self, pdf_path: str | Path, page_index: int) -> list[LayoutBox]:
        reply = self._request({"pdf": str(pdf_path), "page": page_index})
        if "error" in reply:
            raise LayoutPageError(reply["error"])
        return [
            LayoutBox(item["label"], item["score"], *item["box"])
            for item in reply.get("boxes", [])
        ]

    def close(self) -> None:
        process, self._process = self._process, None
        if process is None:
            return
        if process.stdin:
            process.stdin.close()
        try:
            process.wait(timeout=10)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()

    def __enter__(self):
        return self

    def __exit__(self, *_exc):
        self.close()

    def _start(self) -> subprocess.Popen[str]:
        try:
            process = subprocess.Popen(
                self.command,
                cwd=WORKSPACE_ROOT,
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                text=True,
                encoding="utf-8",
            )
        except OSError as error:
            raise LayoutUnavailable(f"Could not start the layout worker: {error}") from error
        self._process = process
        ready = self._read_reply()
        if not ready.get("ready"):
            self.close()
            raise LayoutUnavailable("The layout worker did not start.")
        return process

    def _request(self, payload: dict) -> dict:
        process = self._process if self._process and self._process.poll() is None else self._start()
        try:
            process.stdin.write(json.dumps(payload) + "\n")
            process.stdin.flush()
        except (BrokenPipeError, OSError) as error:
            self.close()
            raise LayoutUnavailable("The layout worker stopped.") from error
        return self._read_reply()

    def _read_reply(self) -> dict:
        line = self._process.stdout.readline() if self._process and self._process.stdout else ""
        if not line:
            self.close()
            raise LayoutUnavailable("The layout worker stopped.")
        try:
            return json.loads(line)
        except json.JSONDecodeError as error:
            self.close()
            raise LayoutUnavailable("The layout worker sent an unreadable reply.") from error
