"""Runs the eval datasets through the real Cowriter services and scores the results.

    python -m backend.evals.runner connections                      # list provider connections
    python -m backend.evals.runner connections --models 2           # ...and the models of one
    python -m backend.evals.runner run --connection 2 --model qwen3:8b [--dataset proofreading]
        [--language pt] [--limit 10] [--validated-only] [--judge-connection 1 --judge-model gpt-5-mini]
    python -m backend.evals.runner run --ollama-url http://127.0.0.1:11435 --model gemma4:31b   # e.g. Modal proxy or Colab tunnel (:11436)
    python -m backend.evals.runner bench --ollama-url URL --model a --model b [run options]   # one run per model
    python -m backend.evals.runner report backend/evals/runs/<run> [<other run> ...]
    python -m backend.evals.runner retrieval [--extraction layout-ocr] [--scope pooled] [--embed-model M]   # search only

Proofreading and autofill call their services directly. Chat cases (tool loop, file QA) go
through the real ``POST /api/chat`` route, with a throwaway project per example, so the system
prompt, memories, saved history, local tools and MCP file tools all behave as in the app.

Everything runs against a copy of the app database inside the run folder (provider connections
included; credentials stay in the OS keyring), so real projects are never read or changed.
A run is resumable: rerunning the same ``--run-dir`` skips the examples that already finished.
"""

import argparse
import json
import os
import re
import shutil
import sqlite3
import subprocess
import sys
import time
from collections import defaultdict
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Callable, Iterable

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from backend.evals import datasets as ds
from backend.evals import prompt_version
from backend.evals.prepare_projects import REPO_ROOT, TEXT_DIR
from backend.evals.scoring import SCORERS, score_file_qa
from backend.llm.usage import Usage, listen


RUNS_DIR = Path(__file__).resolve().parent / "runs"
CHAT_DATASETS = {"tool_loop", "file_qa"}
# Chat stream errors caused by the model's own behaviour are scored as failures, not retried.
MODEL_FAILURES = {"Maximum tool-call rounds exceeded."}
JUDGE_SYSTEM_PROMPT = (
    "You grade answers to questions about a document. You get the question, a reference answer "
    "with supporting quotes, whether the document answers the question at all, and a model's "
    "answer. Reply with JSON only: {\"verdict\": \"correct\" | \"partial\" | \"incorrect\", "
    "\"reason\": \"one sentence\"}.\n"
    "- correct: the answer states the reference answer's key facts (wording and language may "
    "differ; extra correct detail is fine), or, when the document does not answer the question, "
    "the model says it could not find or the text does not give the answer.\n"
    "- partial: some key facts are right but others are missing or wrong.\n"
    "- incorrect: the key facts are wrong or missing, or the model invents an answer the document "
    "does not give."
)
JUDGE_SCHEMA = {
    "type": "object",
    "properties": {
        "verdict": {"type": "string", "enum": ["correct", "partial", "incorrect"]},
        "reason": {"type": "string"},
    },
    "required": ["verdict", "reason"],
}


# ---------------------------------------------------------------- environment


def source_database() -> Path:
    uri = os.environ.get("COWRITER_DATABASE_URI")
    if uri:
        if not uri.startswith("sqlite:///"):
            raise SystemExit("The eval runner only supports SQLite databases.")
        return Path(uri.removeprefix("sqlite:///"))
    return REPO_ROOT / "instance" / "database.db"


PROJECT_TABLES = ("memories", "tool_calls", "messages", "conversations", "documents", "projects")


def prepare_database(run_dir: Path) -> Path:
    """Copy the app database into the run folder once, keeping connections but no projects."""
    target = run_dir / "eval.db"
    if target.exists():
        return target
    source = source_database()
    if not source.exists():
        raise SystemExit(f"No app database at {source}; connect a provider in Cowriter first.")
    run_dir.mkdir(parents=True, exist_ok=True)
    shutil.copy2(source, target)
    with sqlite3.connect(target) as connection:
        tables = {row[0] for row in connection.execute("SELECT name FROM sqlite_master WHERE type='table'")}
        for table in PROJECT_TABLES:
            if table in tables:
                connection.execute(f"DELETE FROM {table}")
    return target


def load_app(database: Path | None = None):
    """Import the Flask app, pointed at ``database`` when given (must happen before import)."""
    if database is not None:
        if "backend.app" in sys.modules:
            raise RuntimeError("backend.app was already imported with another database.")
        os.environ["COWRITER_DATABASE_URI"] = f"sqlite:///{database}"
        os.environ["COWRITER_DOCUMENTS_DIR"] = str(database.parent / "documents")
    from backend.app import app

    return app


def fixture_path(project: str) -> str:
    manifest = TEXT_DIR / f"{project}.json"
    if not manifest.exists():
        raise FileNotFoundError(f"Fixture {project} is not prepared; run python -m backend.evals.prepare_projects")
    path = REPO_ROOT / json.loads(manifest.read_text(encoding="utf-8"))["path"]
    if not path.is_dir():
        raise FileNotFoundError(f"Fixture folder {path} is missing; run python -m backend.evals.prepare_projects")
    return str(path)


# ---------------------------------------------------------------- chat route


def parse_chat_stream(body: str) -> dict[str, Any]:
    """Collect the NDJSON chat events into the answer text and the final state of each tool call."""
    segments: dict[str, list[str]] = {}
    order: list[str] = []
    calls: dict[Any, dict[str, Any]] = {}
    call_order: list[Any] = []
    error = None
    for line in body.splitlines():
        if not line.strip():
            continue
        event = json.loads(line)
        kind = event.get("type")
        if kind == "assistant_start":
            segments[event["id"]] = []
            order.append(event["id"])
        elif kind == "assistant_delta":
            segments.setdefault(event["id"], []).append(event.get("content") or "")
        elif kind == "tool_call":
            record = event.get("tool_call") or event
            key = record.get("id")
            if key not in calls:
                call_order.append(key)
            calls[key] = {
                "name": record.get("tool_name"),
                "arguments": record.get("input_data") or {},
                "status": record.get("status"),
                "error": record.get("error"),
            }
        elif kind == "error":
            error = event.get("error")
    return {
        "answer": "\n\n".join("".join(segments[i]).strip() for i in order if "".join(segments[i]).strip()),
        "tool_calls": [calls[key] for key in call_order],
        "error": error,
    }


class ChatFixture:
    """A throwaway project in the eval database, seeded with an example's settings, memories and history."""

    def __init__(self, app, example: dict[str, Any]):
        self.app = app
        self.example = example
        self.project_id: int | None = None

    def __enter__(self) -> "ChatFixture":
        from backend.database import Project, db
        from backend.services.chat_history import ChatHistoryService
        from backend.services.conversation_service import ConversationService
        from backend.services.memory_service import MemoryService
        from backend.services.project_settings import DEFAULT_SETTINGS, parse_settings, render_description
        from backend.services.tool_service import ToolCallService

        input_ = self.example["input"]
        settings = dict(input_.get("settings") or {})
        title = settings.pop("title", None) or f"Eval {self.example['project']}"
        if "settings" not in input_ and self.example["language"] == "pt":
            settings["language"] = "Portuguese"
        settings = parse_settings({**DEFAULT_SETTINGS, **settings})
        project = Project(
            name=title,
            path=fixture_path(self.example["project"]),
            settings=settings,
            description=render_description(settings),
        )
        db.session.add(project)
        db.session.commit()
        self.project_id = project.id
        self.title, self.description = title, project.description

        for memory in input_.get("memories", []):
            MemoryService().save(project.id, memory["topic"], memory["content"])
        history = ChatHistoryService()
        tools = ToolCallService()
        for index, message in enumerate(input_.get("history", [])):
            if message["role"] == "tool":
                conversation = ConversationService().get_or_create_for_project(project.id)
                record = tools.start_tool_call(
                    conversation_id=conversation.id,
                    provider_call_id=f"seed-{index}",
                    tool_name=message.get("name") or "read_file",
                    input_data=message.get("arguments") or {},
                )
                tools.complete_tool_call(record.id, output_data={"content": message["content"]})
            else:
                history.add_message(project.id, message["role"], message["content"])
        return self

    def final_state(self) -> dict[str, Any]:
        from backend.database import Project, db
        from backend.services.memory_service import MemoryService

        db.session.expire_all()
        project = db.session.get(Project, self.project_id)
        return {
            "settings": {"title": project.name, **(project.settings or {})},
            "memories": [{"topic": m.topic, "content": m.content} for m in MemoryService().for_project(self.project_id)],
        }

    def __exit__(self, *exc_info) -> None:
        from backend.database import Memory, Project, db
        from backend.services.chat_history import ChatHistoryService

        if self.project_id is None:
            return
        db.session.rollback()
        ChatHistoryService().clear(self.project_id)
        Memory.query.filter_by(project_id=self.project_id).delete()
        Project.query.filter_by(id=self.project_id).delete()
        db.session.commit()


# ---------------------------------------------------------------- token usage


def _total(calls: list[Usage], name: str) -> float | None:
    values = [getattr(call, name) for call in calls]
    return round(sum(values), 4) if values and all(v is not None for v in values) else None


def summarize_usage(calls: list[Usage]) -> dict[str, Any] | None:
    """Token counts and timings of one example's model calls.

    Input (prompt-reading) and output (generation) speeds use the provider's own timings when it
    reports them (Ollama); otherwise output speed is estimated from wall-clock time and input
    time is unknown. Ollama reuses cached prompt prefixes, so repeated context can show up as
    fewer input tokens rather than a faster speed.
    """
    if not calls:
        return None
    prompt, completion = _total(calls, "prompt_tokens"), _total(calls, "completion_tokens")
    input_seconds, generation = _total(calls, "prompt_seconds"), _total(calls, "generation_seconds")
    wall = round(sum(call.seconds for call in calls), 4)
    streamed = [call.first_token_seconds for call in calls if call.first_token_seconds is not None]
    return {
        "calls": len(calls),
        "prompt_tokens": prompt,
        "completion_tokens": completion,
        "reasoning_tokens": _total(calls, "reasoning_tokens"),
        "llm_seconds": wall,
        "input_seconds": input_seconds,
        "generation_seconds": generation,
        "load_seconds": _total(calls, "load_seconds"),
        "thinking_seconds": _total(calls, "thinking_seconds"),
        "thinking_tokens": sum(call.thinking_tokens or 0 for call in calls) or None,
        "first_token_seconds": streamed[0] if streamed else None,
        "input_tokens_per_second": round(prompt / input_seconds, 1) if prompt and input_seconds else None,
        "output_tokens_per_second": (
            round(completion / generation, 1) if completion and generation
            else round(completion / wall, 1) if completion and wall else None
        ),
        "output_speed_estimated": not generation,
        "call_seconds": [call.seconds for call in calls],
    }


# ---------------------------------------------------------------- runner


class EvalRunner:
    def __init__(self, app, *, connection_id: int, provider: str, model: str,
                 judge: tuple[int, str, str] | None = None):
        self.app = app
        self.connection_id = connection_id
        self.provider = provider
        self.model = model
        self.judge = judge  # (connection_id, provider, model)

    def run(self, example: dict[str, Any]) -> dict[str, Any]:
        dataset = example["dataset"]
        with self.app.app_context():
            if dataset == "proofreading":
                return self._proofread(example)
            if dataset == "autofill":
                return self._autofill(example)
            return self._chat(example)

    def _proofread(self, example):
        input_ = example["input"]
        result = self.app.extensions["proofread_service"].review(
            connection_id=self.connection_id, provider=self.provider, model=self.model,
            text=input_["draft"], description=None,
            project_path=fixture_path(input_["essay_project"]),
        )
        return {"issues": result["issues"], "topic": result["topic"], "essay_file": result["essay_file"]}

    def _autofill(self, example):
        input_ = example["input"]
        return self.app.extensions["project_suggestions"].suggest(
            connection_id=self.connection_id, provider=self.provider, model=self.model,
            brief=input_.get("brief"),
            project_path=fixture_path(example["project"]) if input_["use_essay"] else None,
        )

    def _chat(self, example):
        input_ = example["input"]
        message = input_.get("user_message") or input_["question"]
        with ChatFixture(self.app, example) as fixture:
            response = self.app.test_client().post("/api/chat", json={
                "connection_id": self.connection_id,
                "provider": self.provider,
                "model": self.model,
                "message": message,
                "project_id": fixture.project_id,
                "title": fixture.title,
                "description": fixture.description,
                "history": [
                    {"role": m["role"], "content": m["content"]}
                    for m in input_.get("history", []) if m["role"] in ("user", "assistant")
                ],
            })
            body = response.get_data(as_text=True)
            if response.status_code != 200:
                raise RuntimeError(f"Chat failed ({response.status_code}): {body[:500]}")
            output = parse_chat_stream(body)
            output["final_state"] = fixture.final_state()
        if output["error"] and output["error"] not in MODEL_FAILURES:
            raise RuntimeError(output["error"])
        return output

    def judge_answer(self, example: dict[str, Any], answer: str) -> dict[str, Any] | None:
        if self.judge is None:
            return None
        from backend.llm.contracts import ChatRequest

        connection_id, provider, model = self.judge
        expected = example["expected"]
        prompt = json.dumps({
            "question": example["input"]["question"],
            "reference_answer": expected["answer"],
            "supporting_quotes": expected["evidence"],
            "document_answers_the_question": expected["answerable"],
            "model_answer": answer or "(no answer)",
        }, ensure_ascii=False, indent=2)
        with self.app.app_context():
            result = self.app.extensions["chat_service"].chat(ChatRequest(
                connection_id=connection_id, provider=provider, model=model,
                message=prompt, system_prompt=JUDGE_SYSTEM_PROMPT, json_schema=JUDGE_SCHEMA,
            ))
        text = result.message
        try:
            verdict = json.loads(text[text.find("{"): text.rfind("}") + 1])
        except ValueError:
            return {"verdict": None, "reason": f"Unreadable judge reply: {text[:200]}"}
        if verdict.get("verdict") not in ("correct", "partial", "incorrect"):
            return {"verdict": None, "reason": f"Unreadable judge reply: {text[:200]}"}
        return verdict

    def score(self, example: dict[str, Any], output: dict[str, Any]) -> dict[str, Any]:
        if example["dataset"] == "file_qa":
            return score_file_qa(example, output, self.judge_answer(example, output.get("answer", "")))
        return SCORERS[example["dataset"]](example, output)


# ---------------------------------------------------------------- selection and storage


def select_examples(datasets: Iterable[str], *, language: str | None, limit: int | None,
                    validated_only: bool, ids: set[str] | None = None) -> list[dict[str, Any]]:
    statuses = (ds.VALIDATED,) if validated_only else (ds.VALIDATED, ds.UNVALIDATED)
    selected = []
    for name in datasets:
        examples = [
            e for e in ds.load_dataset(name, statuses=statuses)
            if (language is None or e["language"] == language) and (not ids or e["id"] in ids)
        ]
        selected.extend(examples[:limit] if limit else examples)  # validated examples come first
    return selected


def load_results(run_dir: Path) -> list[dict[str, Any]]:
    path = run_dir / "results.jsonl"
    if not path.exists():
        return []
    latest: dict[str, dict[str, Any]] = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        if line.strip():
            result = json.loads(line)
            latest[result["id"]] = result  # a retried example replaces its earlier error
    return list(latest.values())


def ollama_version(url: str | None) -> str | None:
    """The version of the Ollama server a run uses (results can change between versions)."""
    if not url:
        return None
    import urllib.request

    try:
        with urllib.request.urlopen(url.rstrip("/") + "/api/version", timeout=60) as response:
            return json.loads(response.read()).get("version")
    except (OSError, ValueError):
        return None


def connection_url(app, connection_id: int) -> str | None:
    from backend.database import ProviderConnection, db

    with app.app_context():
        connection = db.session.get(ProviderConnection, connection_id)
        return connection.endpoint_url if connection is not None and connection.provider == "ollama" else None


def git_commit() -> str | None:
    try:
        return subprocess.run(["git", "rev-parse", "--short", "HEAD"], cwd=REPO_ROOT,
                              capture_output=True, text=True, check=True).stdout.strip()
    except (OSError, subprocess.CalledProcessError):
        return None


def slug(text: str) -> str:
    return re.sub(r"[^A-Za-z0-9.]+", "-", text).strip("-")[:40]


# ---------------------------------------------------------------- report


def _ratio(numerator: float, denominator: float) -> float | None:
    return round(numerator / denominator, 3) if denominator else None


def summarize(results: list[dict[str, Any]]) -> dict[str, Any]:
    """Per dataset: overall metrics plus the same split by language and by validation status."""
    by_dataset: dict[str, list[dict[str, Any]]] = defaultdict(list)
    for result in results:
        by_dataset[result["dataset"]].append(result)
    summary = {}
    for dataset, items in sorted(by_dataset.items()):
        groups = {"all": items}
        for key, label in (("language", "lang"), ("validation_status", "status")):
            for value in sorted({item[key] for item in items}):
                groups[f"{label}={value}"] = [item for item in items if item[key] == value]
        summary[dataset] = {name: _metrics(dataset, group) for name, group in groups.items()}
    return summary


def _metrics(dataset: str, items: list[dict[str, Any]]) -> dict[str, Any]:
    scored = [item for item in items if item.get("score") is not None]
    errors = [item for item in items if item.get("error")]
    passed = [item for item in scored if item["score"].get("passed") is not None]
    metrics: dict[str, Any] = {
        "examples": len(items),
        "errors": len(errors),
        "pass_rate": _ratio(sum(item["score"]["passed"] for item in passed), len(passed)),
        "mean_seconds": _ratio(sum(item.get("seconds", 0) for item in items), len(items)),
    }
    metrics.update(_usage_metrics([item.get("usage") for item in items if item.get("usage")]))
    scores = [item["score"] for item in scored]
    if dataset == "proofreading":
        tp = sum(s["true_positives"] for s in scores)
        fp = sum(s["false_positives"] for s in scores)
        fn = sum(s["false_negatives"] for s in scores)
        precision, recall = _ratio(tp, tp + fp), _ratio(tp, tp + fn)
        topics = [s["topic_correct"] for s in scores if s["topic_correct"] is not None]
        clean = [s for s in scores if s["clean_draft"]]
        type_recall: dict[str, Any] = {}
        for s in scores:
            for issue_type, counts in s["by_type"].items():
                entry = type_recall.setdefault(issue_type, [0, 0])
                entry[0] += counts["found"]
                entry[1] += counts["expected"]
        metrics.update({
            "precision": precision,
            "recall": recall,
            "f1": (_ratio(2 * precision * recall, precision + recall) if precision and recall else 0.0)
            if precision is not None and recall is not None else None,
            "type_accuracy": _ratio(sum(s["type_correct"] for s in scores), tp),
            "recall_by_type": {t: _ratio(found, total) for t, (found, total) in sorted(type_recall.items())},
            "topic_accuracy": _ratio(sum(topics), len(topics)),
            "topic_missing": sum(s["topic_missing"] for s in scores),
            "false_positives_per_clean_draft": _ratio(sum(s["false_positives"] for s in clean), len(clean)),
        })
    elif dataset == "autofill":
        fields: dict[str, list[int]] = {}
        for s in scores:
            for key, ok in s["fields"].items():
                entry = fields.setdefault(key, [0, 0])
                entry[0] += ok
                entry[1] += 1
        metrics.update({
            "field_accuracy": {k: _ratio(ok, total) for k, (ok, total) in sorted(fields.items())},
            "title_present": _ratio(sum(s["title_present"] for s in scores), len(scores)),
            "title_similarity": _ratio(sum(s["title_similarity"] for s in scores), len(scores)),
        })
    elif dataset == "tool_loop":
        no_tool = [s for s in scores if s["no_tool_expected"]]
        with_tool = [s for s in scores if not s["no_tool_expected"]]
        metrics.update({
            "no_tool_accuracy": _ratio(sum(s["no_tool_ok"] for s in no_tool), len(no_tool)),
            "required_calls_made": _ratio(sum(not s["missing_calls"] for s in with_tool), len(with_tool)),
            "unexpected_call_rate": _ratio(sum(bool(s["unexpected_calls"]) for s in scores), len(scores)),
            "state_error_rate": _ratio(sum(bool(s["state_errors"]) for s in scores), len(scores)),
            "failed_tool_calls": sum(s["failed_calls"] for s in scores),
        })
    elif dataset == "file_qa":
        judged = [s for s in scores if s["verdict"] is not None]
        unanswerable = [s for s in judged if not s["answerable"]]
        metrics.update({
            "judged": len(judged),
            "correct": _ratio(sum(s["verdict"] == "correct" for s in judged), len(judged)),
            "partial": _ratio(sum(s["verdict"] == "partial" for s in judged), len(judged)),
            "unanswerable_correct": _ratio(sum(s["verdict"] == "correct" for s in unanswerable), len(unanswerable)),
            "token_f1": _ratio(sum(s["token_f1"] for s in scores), len(scores)),
            "read_file_used": _ratio(sum(bool(s["read_files"]) for s in scores), len(scores)),
        })
    return metrics


def _percentile(values: list[float], share: float) -> float | None:
    if not values:
        return None
    ordered = sorted(values)
    return round(ordered[min(len(ordered) - 1, int(share * len(ordered)))], 2)


def _usage_metrics(usages: list[dict[str, Any]]) -> dict[str, Any]:
    """Speed and token use over a group: sums over sums, so long examples weigh more."""
    if not usages:
        return {}

    def total(key):
        values = [u[key] for u in usages if u.get(key) is not None]
        return sum(values) if values else None

    prompt, completion = total("prompt_tokens"), total("completion_tokens")
    timed = [u for u in usages if u.get("input_seconds") and u.get("prompt_tokens")]
    generated = [u for u in usages if u.get("generation_seconds") and u.get("completion_tokens")]
    calls = [seconds for u in usages for seconds in u.get("call_seconds", [])]
    first_tokens = [u["first_token_seconds"] for u in usages if u.get("first_token_seconds") is not None]
    return {
        "llm_calls_per_example": _ratio(sum(u["calls"] for u in usages), len(usages)),
        "input_tokens_per_example": _ratio(prompt, len(usages)) if prompt is not None else None,
        "output_tokens_per_example": _ratio(completion, len(usages)) if completion is not None else None,
        "reasoning_tokens_per_example": _ratio(total("reasoning_tokens"), len(usages)) if total("reasoning_tokens") else None,
        "input_seconds_per_example": _ratio(sum(u["input_seconds"] for u in timed), len(timed)) if timed else None,
        "thinking_seconds_per_example": _ratio(total("thinking_seconds"), len(usages)) if total("thinking_seconds") else None,
        "thinking_tokens_per_example": _ratio(total("thinking_tokens"), len(usages)) if total("thinking_tokens") else None,
        "input_tokens_per_second": _ratio(sum(u["prompt_tokens"] for u in timed), sum(u["input_seconds"] for u in timed)) if timed else None,
        "output_tokens_per_second": (
            _ratio(sum(u["completion_tokens"] for u in generated), sum(u["generation_seconds"] for u in generated))
            if generated else _ratio(completion, sum(u["llm_seconds"] for u in usages)) if completion else None
        ),
        "first_token_seconds": _ratio(sum(first_tokens), len(first_tokens)) if first_tokens else None,
        "model_load_seconds": round(total("load_seconds"), 2) if total("load_seconds") else None,
        "call_seconds_p50": _percentile(calls, 0.5),
        "call_seconds_p95": _percentile(calls, 0.95),
    }


SPEED_METRICS = (
    "input_tokens_per_example", "output_tokens_per_example", "input_seconds_per_example",
    "thinking_seconds_per_example", "thinking_tokens_per_example",
    "input_tokens_per_second", "output_tokens_per_second", "first_token_seconds",
    "call_seconds_p50", "call_seconds_p95",
)

HEADLINES = {
    "proofreading": ("f1", "precision", "recall", "topic_accuracy"),
    "autofill": ("pass_rate", "title_present"),
    "tool_loop": ("pass_rate", "no_tool_accuracy", "required_calls_made", "unexpected_call_rate"),
    "file_qa": ("correct", "unanswerable_correct", "token_f1", "read_file_used"),
}


def format_report(runs: list[tuple[str, dict[str, Any]]]) -> str:
    """A plain-text table: one column per run, the headline metrics of each dataset as rows."""
    names = [name for name, _ in runs]
    width = max(12, *(len(n) for n in names))
    lines = [f"{'':47}" + "".join(f"{n:>{width + 2}}" for n in names)]
    datasets = sorted({d for _, summary in runs for d in summary})
    for dataset in datasets:
        groups = sorted({g for _, summary in runs for g in summary.get(dataset, {})}, key=lambda g: (g != "all", g))
        lines.append(f"\n{dataset}")
        for group in groups:
            # Splits show only the headline metric; the full set is in summary.json.
            metrics = (
                ("examples", "errors", *HEADLINES[dataset], "mean_seconds", *SPEED_METRICS)
                if group == "all" else ("examples", HEADLINES[dataset][0], "output_tokens_per_second")
            )
            for metric in metrics:
                row = f"  {group:<20} {metric:<24}"
                for _, summary in runs:
                    value = summary.get(dataset, {}).get(group, {}).get(metric)
                    row += f"{'-' if value is None else value:>{width + 2}}"
                lines.append(row)
        for _, summary in runs:
            extra = summary.get(dataset, {}).get("all", {})
            for key in ("recall_by_type", "field_accuracy"):
                if key in extra and len(runs) == 1:
                    lines.append(f"  {key}: {extra[key]}")
    return "\n".join(lines)


# ---------------------------------------------------------------- commands


def ollama_connection(app, url: str) -> int:
    """Add (once) a connection to the Ollama server at ``url`` in the eval database copy.

    Lets a run target another Ollama, such as the Modal proxy or Colab tunnel, without changing the app's own
    connections. Cowriter only accepts Ollama on this computer, so the URL must be a loopback one.
    """
    from backend.auth.providers.Ollama import normalize_ollama_server_url
    from backend.database import ProviderConnection, db
    from backend.auth.connections import ProviderConnectionError

    try:
        url = normalize_ollama_server_url(url)
    except ProviderConnectionError as error:
        raise SystemExit(f"--ollama-url: {error}")
    with app.app_context():
        existing = ProviderConnection.query.filter_by(provider="ollama", endpoint_url=url).first()
        if existing is not None:
            return existing.id
        template = ProviderConnection.query.filter_by(provider="ollama").first()
        if template is None:
            raise SystemExit("--ollama-url needs an Ollama connection in Cowriter to copy; connect Ollama once first.")
        connection = ProviderConnection(
            provider="ollama", account_id=f"eval:{url}", account_label=f"Ollama at {url} (eval)",
            endpoint_url=url, status="connected", auth_method_id=template.auth_method_id,
        )
        db.session.add(connection)
        db.session.commit()
        return connection.id


def resolve_connection(app, connection_id: int) -> str:
    from backend.database import ProviderConnection, db

    with app.app_context():
        connection = db.session.get(ProviderConnection, connection_id)
        if connection is None:
            raise SystemExit(f"No provider connection {connection_id}; see the connections command.")
        if connection.status != "connected":
            raise SystemExit(f"Connection {connection_id} ({connection.provider}) is {connection.status}.")
        return connection.provider


def check_prompt_version(meta: dict[str, Any], version: dict[str, Any], datasets: list[str]) -> None:
    """Refuse to resume a run whose datasets' prompts changed since it started (it would mix versions)."""
    recorded = (meta.get("prompt_version") or {}).get("components")
    if not recorded:
        return  # started before prompt versions were recorded
    changed = sorted({
        component for dataset in datasets
        if recorded.get(component := prompt_version.DATASET_COMPONENT[dataset]) != version["components"][component]
    })
    if changed:
        raise SystemExit(
            f"The {', '.join(changed)} prompt changed since this run started (version "
            f"{meta['prompt_version']['id']} -> {version['id']}); start a new run instead of resuming."
        )


def command_connections(args) -> int:
    app = load_app()
    from backend.database import ProviderConnection

    with app.app_context():
        for connection in ProviderConnection.query.order_by(ProviderConnection.id):
            print(f"{connection.id:>3}  {connection.provider:<10} {connection.status:<13} {connection.account_label}")
        if args.models is not None:
            provider, models = app.extensions["chat_service"].list_models(args.models)
            print(f"\nModels for connection {args.models} ({provider}):")
            for model in models:
                print(f"  {model}")
    return 0


def command_run(args, log: Callable[[str], None] = print) -> int:
    datasets = args.dataset or list(ds.DATASETS)
    run_dir = (Path(args.run_dir) if args.run_dir else RUNS_DIR / (
        datetime.now().strftime("%Y%m%d-%H%M%S") + "-" + slug(args.model)
    )).resolve()
    database = prepare_database(run_dir)
    app = load_app(database)
    if args.ollama_url:
        args.connection = ollama_connection(app, args.ollama_url)
    provider = resolve_connection(app, args.connection)
    judge = None
    if args.judge_connection is not None:
        if not args.judge_model:
            raise SystemExit("--judge-model is required with --judge-connection.")
        judge = (args.judge_connection, resolve_connection(app, args.judge_connection), args.judge_model)
    elif "file_qa" in datasets:
        log("No --judge-connection: file QA answers will be stored and token-scored but not judged.")

    version, prompt_texts = prompt_version.current()
    meta_path = run_dir / "meta.json"
    if meta_path.exists():
        check_prompt_version(json.loads(meta_path.read_text(encoding="utf-8")), version, datasets)
    else:
        (run_dir / "prompts.json").write_text(json.dumps(prompt_texts, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
        meta_path.write_text(json.dumps({
            "prompt_version": version,
            "connection": args.connection, "provider": provider, "model": args.model,
            "ollama_url": args.ollama_url,
            "judge": {"connection": judge[0], "provider": judge[1], "model": judge[2]} if judge else None,
            "datasets": datasets, "language": args.language, "limit": args.limit,
            "validated_only": args.validated_only, "git_commit": git_commit(),
            "ollama_version": ollama_version(args.ollama_url or connection_url(app, args.connection)),
            "started_at": datetime.now(timezone.utc).isoformat(timespec="seconds"),
        }, indent=2) + "\n", encoding="utf-8")

    examples = select_examples(datasets, language=args.language, limit=args.limit,
                               validated_only=args.validated_only, ids=set(args.id or []))
    done = {r["id"] for r in load_results(run_dir) if not r.get("error")}
    pending = [e for e in examples if e["id"] not in done]
    log(f"Run folder: {run_dir}\n{len(examples)} examples, {len(examples) - len(pending)} already done, {len(pending)} to run with {provider}/{args.model}")

    runner = EvalRunner(app, connection_id=args.connection, provider=provider, model=args.model, judge=judge)
    with (run_dir / "results.jsonl").open("a", encoding="utf-8") as results:
        for number, example in enumerate(pending, 1):
            started = time.monotonic()
            record = {
                "id": example["id"], "dataset": example["dataset"], "language": example["language"],
                "validation_status": example["validation_status"], "output": None, "score": None, "error": None,
            }
            calls: list[Usage] = []
            judge_calls: list[Usage] = []
            try:
                with listen(calls.append):
                    record["output"] = runner.run(example)
                with listen(judge_calls.append):
                    record["score"] = runner.score(example, record["output"])
            except KeyboardInterrupt:
                log("Stopped; rerun with the same --run-dir to continue.")
                break
            except Exception as error:  # provider errors, timeouts, unreadable replies
                record["error"] = f"{type(error).__name__}: {getattr(error, 'message', None) or error}"
            record["seconds"] = round(time.monotonic() - started, 2)
            record["usage"] = summarize_usage(calls)
            record["judge_usage"] = summarize_usage(judge_calls)
            results.write(json.dumps(record, ensure_ascii=False) + "\n")
            results.flush()
            status = "ERROR " + record["error"][:80] if record["error"] else (
                {True: "pass", False: "fail", None: "done"}[record["score"].get("passed")]
            )
            usage = record["usage"] or {}
            speed = f", {usage['completion_tokens']} out tok @ {usage['output_tokens_per_second']}/s" if usage.get("completion_tokens") else ""
            log(f"[{number}/{len(pending)}] {example['id']:<48} {status} ({record['seconds']}s{speed})")

    summary = summarize(load_results(run_dir))
    (run_dir / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    log("\n" + format_report([(run_dir.name, summary)]))
    return 0


def bench_run_args(args, model: str, run_dir: Path) -> list[str]:
    """The ``run`` arguments for one model of a bench (every bench option except the models)."""
    argv = ["run", "--model", model, "--run-dir", str(run_dir)]
    argv += ["--ollama-url", args.ollama_url] if args.ollama_url else ["--connection", str(args.connection)]
    for dataset in args.dataset or []:
        argv += ["--dataset", dataset]
    for example_id in args.id or []:
        argv += ["--id", example_id]
    for flag, value in (("--language", args.language), ("--limit", args.limit),
                        ("--judge-connection", args.judge_connection), ("--judge-model", args.judge_model)):
        if value is not None:
            argv += [flag, str(value)]
    if args.validated_only:
        argv.append("--validated-only")
    return argv


def command_bench(args) -> int:
    """Run several models one after another (each in its own process), then compare them."""
    bench_dir = (Path(args.run_dir) if args.run_dir else RUNS_DIR / (
        "bench-" + datetime.now().strftime("%Y%m%d-%H%M%S")
    )).resolve()
    run_dirs = [bench_dir / slug(model) for model in args.model]
    for model, run_dir in zip(args.model, run_dirs):
        print(f"\n=== {model} ===", flush=True)
        # A fresh process per model: the app is imported once per process against one database.
        code = subprocess.call([sys.executable, "-m", "backend.evals.runner", *bench_run_args(args, model, run_dir)], cwd=REPO_ROOT)
        if code != 0:
            print(f"{model}: run exited with {code}; continuing with the next model.", file=sys.stderr)
    finished = [str(d) for d in run_dirs if (d / "results.jsonl").exists()]
    if not finished:
        return 1
    print()
    return command_report(argparse.Namespace(runs=finished))


def command_report(args) -> int:
    runs = []
    for folder in args.runs:
        run_dir = Path(folder)
        results = load_results(run_dir)
        if not results:
            print(f"No results in {run_dir}", file=sys.stderr)
            return 1
        meta = json.loads((run_dir / "meta.json").read_text(encoding="utf-8")) if (run_dir / "meta.json").exists() else {}
        runs.append((meta.get("model") or run_dir.name, summarize(results)))
    print(format_report(runs))
    return 0


def command_retrieval(args) -> int:
    from backend.documents.vision import DEFAULT_OLLAMA_URL
    from backend.evals import retrieval

    run_dir = Path(args.run_dir) if args.run_dir else (
        RUNS_DIR / f"{datetime.now(timezone.utc).strftime('%Y%m%d-%H%M%S')}-retrieval"
    )
    summary = retrieval.run(
        extractions=args.extraction or list(retrieval.EXTRACTIONS),
        scopes=args.scope or list(retrieval.SCOPES),
        rankers=args.ranker or (list(retrieval.RANKERS) if args.embed_model else ["bm25"]),
        embed_models=args.embed_model,
        run_dir=run_dir,
        ollama_url=args.ollama_url or DEFAULT_OLLAMA_URL,
        language=args.language,
        ids=args.id,
        validated_only=args.validated_only,
        refresh=args.refresh,
    )
    print()
    print(retrieval.format_report(summary))
    print(f"\nResults in {run_dir}")
    return 0


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(prog="python -m backend.evals.runner", description="Run and score Cowriter evals.")
    commands = parser.add_subparsers(dest="command", required=True)

    connections = commands.add_parser("connections", help="list provider connections")
    connections.add_argument("--models", type=int, metavar="CONNECTION_ID", help="also list this connection's models")

    def add_run_options(command: argparse.ArgumentParser, *, bench: bool) -> None:
        target = command.add_mutually_exclusive_group(required=True)
        target.add_argument("--connection", type=int, help="provider connection id")
        target.add_argument("--ollama-url", help="use the Ollama server at this loopback URL (e.g. Modal proxy :11435 or Colab tunnel :11436)")
        if bench:
            command.add_argument("--model", action="append", required=True, help="repeatable: the models to compare")
        else:
            command.add_argument("--model", required=True)
        command.add_argument("--dataset", action="append", choices=ds.DATASETS, help="repeatable; default all")
        command.add_argument("--language", choices=sorted(ds.LANGUAGES))
        command.add_argument("--limit", type=int, help="at most this many examples per dataset (validated first)")
        command.add_argument("--validated-only", action="store_true", help="skip examples nobody has validated")
        command.add_argument("--id", action="append", help="run only these example ids (repeatable)")
        command.add_argument("--judge-connection", type=int, help="connection used to grade file QA answers")
        command.add_argument("--judge-model")
        command.add_argument("--run-dir", help=(
            "resume or name the bench folder; each model runs in <dir>/<model> (default: runs/bench-<time>)" if bench
            else "resume or name a run folder (default: runs/<time>-<model>)"
        ))

    add_run_options(commands.add_parser("run", help="run examples through a model and score them"), bench=False)
    add_run_options(commands.add_parser("bench", help="run several models in turn and compare them"), bench=True)

    report = commands.add_parser("report", help="print and compare run summaries")
    report.add_argument("runs", nargs="+", help="run folders")

    from backend.evals.retrieval import EXTRACTIONS, RANKERS, SCOPES

    retrieval = commands.add_parser(
        "retrieval", help="score document search on the file QA evidence (no chat model)"
    )
    retrieval.add_argument("--extraction", action="append", choices=EXTRACTIONS, help="repeatable; default all")
    retrieval.add_argument("--scope", action="append", choices=SCOPES, help="repeatable; default all")
    retrieval.add_argument(
        "--ranker", action="append", choices=RANKERS,
        help="repeatable; default bm25, plus semantic and hybrid with --embed-model",
    )
    retrieval.add_argument(
        "--embed-model", action="append",
        help="Ollama embedding model for the semantic and hybrid rankers (repeatable)",
    )
    retrieval.add_argument("--language", choices=sorted(ds.LANGUAGES))
    retrieval.add_argument("--id", action="append", help="only these example ids (repeatable)")
    retrieval.add_argument("--validated-only", action="store_true", help="skip examples nobody has validated")
    retrieval.add_argument("--ollama-url", help="Ollama server with the OCR model (default 127.0.0.1:11434)")
    retrieval.add_argument("--refresh", action="store_true", help="extract again instead of using the cache")
    retrieval.add_argument("--run-dir", help="where to write the results (default: runs/<time>-retrieval)")
    return parser


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    commands = {
        "connections": command_connections,
        "run": command_run,
        "bench": command_bench,
        "report": command_report,
        "retrieval": command_retrieval,
    }
    return commands[args.command](args)


if __name__ == "__main__":
    raise SystemExit(main())
