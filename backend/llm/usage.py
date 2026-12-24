"""Token counts and timings of each model call, reported by the providers.

Providers call ``report_usage`` after every successful call. The chat collects the calls of
one request with ``collect`` (a context variable, so concurrent requests stay apart and async
tasks started inside inherit it) to store and report token use; the eval runner registers a
process-wide listener with ``listen``. A failing listener never breaks a chat.
"""

import logging
import time
from collections.abc import Callable, Iterator
from contextlib import contextmanager
from contextvars import ContextVar
from dataclasses import asdict, dataclass
from typing import Any


logger = logging.getLogger(__name__)
NANOSECONDS = 1_000_000_000


@dataclass(frozen=True)
class Usage:
    provider: str
    model: str
    kind: str  # "stream" (plain chat) or "complete" (tool-capable turn)
    seconds: float  # wall-clock time of the whole call, measured by the client
    first_token_seconds: float | None = None  # streaming only: until the first visible text
    prompt_tokens: int | None = None
    completion_tokens: int | None = None  # includes reasoning tokens where the provider counts them
    reasoning_tokens: int | None = None
    # Server-side timings, when the provider reports them (Ollama does).
    prompt_seconds: float | None = None
    generation_seconds: float | None = None
    load_seconds: float | None = None
    # Time the model spent reasoning before its answer. Ollama leaves thinking out of its token
    # count and generation time (it shows only in the total), so it is derived from the total.
    thinking_seconds: float | None = None
    thinking_tokens: int | None = None  # streamed thinking chunks, about one token each

    def to_dict(self) -> dict[str, Any]:
        return asdict(self)


_listeners: list[Callable[[Usage], None]] = []
_collector: ContextVar[Callable[[Usage], None] | None] = ContextVar("usage_collector", default=None)


def report_usage(usage: Usage) -> None:
    collector = _collector.get()
    for listener in [*_listeners, *([collector] if collector else [])]:
        try:
            listener(usage)
        except Exception:
            logger.exception("A usage listener failed.")


@contextmanager
def collect(collector: Callable[[Usage], None]) -> Iterator[None]:
    """Send the usage of calls made in this context (and tasks started in it) to `collector`."""
    token = _collector.set(collector)
    try:
        yield
    finally:
        _collector.reset(token)


@contextmanager
def listen(listener: Callable[[Usage], None]) -> Iterator[None]:
    _listeners.append(listener)
    try:
        yield
    finally:
        _listeners.remove(listener)


class Stopwatch:
    """Times a call from creation; ``first_token`` marks the first visible streamed text."""

    def __init__(self) -> None:
        self.started = time.monotonic()
        self.first_token_at: float | None = None

    def first_token(self) -> None:
        if self.first_token_at is None:
            self.first_token_at = time.monotonic()

    @property
    def seconds(self) -> float:
        return round(time.monotonic() - self.started, 4)

    @property
    def first_token_seconds(self) -> float | None:
        return None if self.first_token_at is None else round(self.first_token_at - self.started, 4)


def ollama_usage(response: Any, *, model: str, kind: str, stopwatch: Stopwatch,
                 thinking_chunks: int | None = None) -> Usage:
    """Read Ollama's counters (durations are in nanoseconds) from a final chunk or response."""
    def seconds(name: str) -> float | None:
        value = getattr(response, name, None)
        return round(value / NANOSECONDS, 4) if isinstance(value, int) else None

    def count(name: str) -> int | None:
        value = getattr(response, name, None)
        return value if isinstance(value, int) else None

    parts = [seconds(name) for name in ("load_duration", "prompt_eval_duration", "eval_duration")]
    total = seconds("total_duration")
    thinking = round(max(0.0, total - sum(parts)), 4) if total is not None and None not in parts else None
    return Usage(
        provider="ollama", model=model, kind=kind,
        seconds=stopwatch.seconds, first_token_seconds=stopwatch.first_token_seconds,
        prompt_tokens=count("prompt_eval_count"), completion_tokens=count("eval_count"),
        prompt_seconds=seconds("prompt_eval_duration"), generation_seconds=seconds("eval_duration"),
        load_seconds=seconds("load_duration"),
        thinking_seconds=thinking, thinking_tokens=thinking_chunks or None,
    )


def openai_usage(usage: Any, *, model: str, kind: str, stopwatch: Stopwatch) -> Usage:
    details = getattr(usage, "completion_tokens_details", None)
    reasoning = getattr(details, "reasoning_tokens", None)
    return Usage(
        provider="openai", model=model, kind=kind,
        seconds=stopwatch.seconds, first_token_seconds=stopwatch.first_token_seconds,
        prompt_tokens=getattr(usage, "prompt_tokens", None) if usage is not None else None,
        completion_tokens=getattr(usage, "completion_tokens", None) if usage is not None else None,
        reasoning_tokens=reasoning if isinstance(reasoning, int) else None,
    )
