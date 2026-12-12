"""Local web page to run benchmarks and compare their results (development only, not part of the app).

    backend/.venv/bin/python -m backend.evals.dashboard        # http://127.0.0.1:5051

Pick models, choose whether they run on this computer's Ollama, on the Modal GPU server, or on a
Google Colab GPU runtime, and start them; each model becomes one ``runner run`` subprocess (queued
per target, so local, Modal, and Colab runs can go at the same time). Missing models are pulled
first. Results from ``backend/evals/runs/`` show in a table and export as CSV or JSON.
"""

import argparse
import csv
import difflib
import io
import json
import os
import signal
import socket
import sqlite3
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request
from collections import deque
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime
from pathlib import Path
from typing import Any, Callable

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from flask import Flask, Response, abort, jsonify, request, send_from_directory

from backend.evals import datasets as ds
from backend.evals import prompt_version, runner
from backend.evals.colab.runtime import colab_config as load_colab_config
from backend.evals.colab.tunnel import DEFAULT_PORT as COLAB_PORT
from backend.evals.modal.proxy import DEFAULT_PORT as PROXY_PORT, TOKEN_NAME, load_env, setting
from backend.evals.prepare_projects import REPO_ROOT


STATIC_DIR = Path(__file__).resolve().parent / "static"
MODAL_APP_FILE = "backend/evals/modal/ollama_app.py"
MODAL_APP_NAME = "cowriter-ollama"
MODAL_VOLUME = "cowriter-ollama-models"
LOCAL_OLLAMA = "http://127.0.0.1:11434"
PROXY_URL = f"http://127.0.0.1:{PROXY_PORT}"
COLAB_URL = f"http://127.0.0.1:{COLAB_PORT}"
TARGETS = {"local": LOCAL_OLLAMA, "modal": PROXY_URL, "colab": COLAB_URL}
SUGGESTED_MODELS = {
    "local": ["qwen3.5:2b", "qwen3.5:4b", "granite4.2:3b", "gemma4:e2b"],
    "modal": ["qwen3.5:9b", "qwen3.5:27b", "qwen3.6:35b", "gemma4:12b", "gemma4:26b", "gemma4:31b",
              "granite4.2:8b", "granite4.2:30b"],
    "colab": ["qwen3.5:9b", "qwen3.5:27b", "gemma4:12b", "gemma4:26b", "gemma4:31b",
              "granite4.2:8b", "granite4.2:30b"],
}
# The one number per dataset shown in the runs table.
HEADLINE = {"proofreading": "f1", "autofill": "pass_rate", "tool_loop": "pass_rate", "file_qa": "correct"}
LOG_LINES = 400
PROXY_LOG = runner.RUNS_DIR / "modal-proxy.log"
COLAB_TUNNEL_LOG = runner.RUNS_DIR / "colab-tunnel.log"


# ---------------------------------------------------------------- helpers


def http_json(url: str, *, body: dict | None = None, timeout: float = 3.0) -> Any:
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(url, data=data, headers={"Content-Type": "application/json"} if data else {})
    with urllib.request.urlopen(req, timeout=timeout) as response:
        return json.loads(response.read() or b"null")


def reachable(url: str) -> bool:
    try:
        http_json(url + "/api/version", timeout=1.5)
        return True
    except (OSError, ValueError):
        return False


def modal_cli() -> list[str]:
    return ["uvx", "modal"]


def model_key(name: str) -> str:
    """Ollama treats ``qwen3.5`` and ``qwen3.5:latest`` as the same model."""
    return name if ":" in name else f"{name}:latest"


def flatten(prefix: str, value: Any, out: dict[str, Any]) -> None:
    if isinstance(value, dict):
        for key, inner in value.items():
            flatten(f"{prefix}.{key}" if prefix else key, inner, out)
    else:
        out[prefix] = value


# ---------------------------------------------------------------- jobs


class Job:
    """One queued unit of work: a model run, a Modal pull/deploy/stop. Runs a subprocess or a function."""

    _ids = 0

    def __init__(self, kind: str, target: str, label: str, steps: list[Callable[["Job"], None]],
                 run_dir: Path | None = None, model: str | None = None):
        Job._ids += 1
        self.id = Job._ids
        self.kind, self.target, self.label, self.steps = kind, target, label, steps
        self.run_dir, self.model = run_dir, model
        self.status = "queued"
        self.error: str | None = None
        self.log: deque[str] = deque(maxlen=LOG_LINES)
        self.process: subprocess.Popen | None = None
        self.cancelled = False
        self.created = time.time()
        self.started: float | None = None
        self.finished: float | None = None
        self.progress: tuple[int, int] | None = None

    def write(self, line: str) -> None:
        line = line.rstrip("\n")
        if not line:
            return
        self.log.append(line)
        if line.startswith("[") and "/" in line.split("]")[0]:
            try:
                done, total = line[1:line.index("]")].split("/")
                self.progress = (int(done), int(total))
            except ValueError:
                pass

    def run_process(self, argv: list[str]) -> None:
        if self.cancelled:
            raise InterruptedError
        self.write("$ " + " ".join(argv))
        self.process = subprocess.Popen(
            argv, cwd=REPO_ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, bufsize=1,
            env={**os.environ, "PYTHONUNBUFFERED": "1"}, start_new_session=True,
        )
        assert self.process.stdout is not None
        for line in self.process.stdout:
            # Pull progress bars redraw with carriage returns; keep only the latest state.
            self.write(line.split("\r")[-1])
        code = self.process.wait()
        self.process = None
        if self.cancelled:
            raise InterruptedError
        if code != 0:
            raise RuntimeError(f"exited with code {code}")

    def cancel(self) -> None:
        self.cancelled = True
        process = self.process
        if process is not None and process.poll() is None:
            # SIGINT: the runner stops between examples and still writes its summary.
            try:
                os.killpg(process.pid, signal.SIGINT)
            except ProcessLookupError:
                pass

    def to_dict(self, full_log: bool = False) -> dict[str, Any]:
        log = list(self.log)
        return {
            "id": self.id, "kind": self.kind, "target": self.target, "label": self.label,
            "model": self.model, "run": self.run_dir.name if self.run_dir else None,
            "status": self.status, "error": self.error, "progress": self.progress,
            "created": self.created, "started": self.started, "finished": self.finished,
            "log": log if full_log else log[-12:],
        }


class JobQueue:
    """One worker per target, so a local run and a Modal run can progress side by side."""

    def __init__(self) -> None:
        self.jobs: list[Job] = []
        self.lock = threading.Lock()
        self.wakeups = {target: threading.Condition(self.lock) for target in TARGETS}
        for target in TARGETS:
            threading.Thread(target=self._work, args=(target,), daemon=True).start()

    def add(self, job: Job) -> Job:
        with self.lock:
            self.jobs.append(job)
            self.wakeups[job.target].notify()
        return job

    def get(self, job_id: int) -> Job | None:
        return next((job for job in self.jobs if job.id == job_id), None)

    def active_runs(self) -> set[str]:
        return {job.run_dir.name for job in self.jobs if job.run_dir and job.status in {"queued", "running"}}

    def _work(self, target: str) -> None:
        while True:
            with self.lock:
                job = next((j for j in self.jobs if j.target == target and j.status == "queued"), None)
                if job is None:
                    self.wakeups[target].wait()
                    continue
                job.status, job.started = "running", time.time()
            try:
                for step in job.steps:
                    if job.cancelled:
                        raise InterruptedError
                    step(job)
                job.status = "done"
            except InterruptedError:
                job.status = "cancelled"
                job.write("Cancelled.")
            except Exception as error:  # surfaced in the UI; the worker keeps going
                job.status, job.error = "failed", f"{type(error).__name__}: {error}"
                job.write(f"Failed: {job.error}")
            finally:
                job.finished = time.time()


# ---------------------------------------------------------------- Modal and Ollama


class Backends:
    def __init__(self) -> None:
        self.proxy: subprocess.Popen | None = None
        self.proxy_lock = threading.Lock()
        self.colab_tunnel: subprocess.Popen | None = None
        self.colab_tunnel_lock = threading.Lock()
        self._modal_models: tuple[float, list[str]] | None = None

    # Modal settings come from .env (see backend.evals.modal.proxy).
    def modal_url(self) -> str | None:
        return setting("MODAL_OLLAMA_URL", load_env())

    def modal_token_set(self) -> bool:
        env = load_env()
        return bool(setting(TOKEN_NAME, env))

    def local_models(self) -> list[str]:
        try:
            tags = http_json(LOCAL_OLLAMA + "/api/tags")
        except (OSError, ValueError):
            return []
        return sorted(model["name"] for model in tags.get("models", []))

    def modal_models(self, refresh: bool = False) -> list[str]:
        """Models in the Modal volume, read with the CLI so no GPU container starts."""
        if self._modal_models and not refresh and time.time() - self._modal_models[0] < 300:
            return self._modal_models[1]

        def ls(path: str) -> list[dict]:
            done = subprocess.run([*modal_cli(), "volume", "ls", MODAL_VOLUME, path, "--json"],
                                  cwd=REPO_ROOT, capture_output=True, text=True, timeout=60)
            if done.returncode != 0:
                return []
            try:
                return json.loads(done.stdout)
            except ValueError:
                return []

        def name(entry: dict) -> str:
            path = entry.get("Filename") or entry.get("filename") or entry.get("path") or ""
            return path.rstrip("/").rsplit("/", 1)[-1]

        root = "manifests/registry.ollama.ai/library"
        families = [name(entry) for entry in ls(root)]
        with ThreadPoolExecutor(max_workers=8) as pool:
            tag_lists = list(pool.map(lambda family: ls(f"{root}/{family}"), families))
        models = sorted(f"{family}:{name(tag)}" for family, tags in zip(families, tag_lists) for tag in tags)
        self._modal_models = (time.time(), models)
        return models

    def forget_modal_models(self) -> None:
        self._modal_models = None

    def _cli_json(self, *args: str) -> list[dict]:
        done = subprocess.run([*modal_cli(), *args, "--json"], cwd=REPO_ROOT, capture_output=True, text=True, timeout=60)
        if done.returncode != 0:
            raise RuntimeError(f"modal {' '.join(args)} failed: {done.stderr.strip()[-300:]}")
        return json.loads(done.stdout)

    def restart_server(self, job: Job) -> None:
        """Stop the running server container so the next request starts one that sees newly pulled
        models (a container only sees the volume as it was when it started)."""
        deployed = {app["app_id"] for app in self._cli_json("app", "list")
                    if app.get("description") == MODAL_APP_NAME and app.get("state") == "deployed"}
        containers = [c["container_id"] for c in self._cli_json("container", "list") if c.get("app_id") in deployed]
        for container in containers:
            job.write(f"Restarting the server container {container} so it sees the new model...")
            done = subprocess.run([*modal_cli(), "container", "stop", "--yes", container], cwd=REPO_ROOT,
                                  capture_output=True, text=True, timeout=120)
            if done.returncode != 0:
                raise RuntimeError(f"Could not restart the server container: {(done.stderr or done.stdout).strip()[-300:]}")
        # Requests still reach a stopping container for a few seconds; wait until it is gone.
        for _ in range(30):
            if not containers or not any(c["container_id"] in containers for c in self._cli_json("container", "list")):
                return
            time.sleep(2)
        job.write("The old server container is still shutting down; the next request may not see the new model.")

    def proxy_running(self) -> bool:
        """Whether something listens on the proxy port (no request reaches Modal)."""
        try:
            with socket.create_connection(("127.0.0.1", PROXY_PORT), timeout=1):
                return True
        except OSError:
            return False

    def check_token(self, job: Job) -> None:
        """Fail fast on a rejected token: Modal checks it before starting a container, so a bad
        token answers 401 at once, while a good one just starts the container (the warm-up follows)."""
        try:
            http_json(PROXY_URL + "/api/version", timeout=10)
        except urllib.error.HTTPError as error:
            body = error.read().decode(errors="replace")
            if error.code == 401:
                raise RuntimeError(
                    "The Modal server rejected COWRITER_MODAL_TOKEN (" + body.strip() + "). The key in .env "
                    "differs from the server's: press Deploy, or run python -m backend.evals.modal.auth --sync "
                    "and stop the server so it restarts with the key."
                )
            raise RuntimeError(f"The Modal server answered {error.code}: {body[:300]}")
        except (TimeoutError, socket.timeout):
            pass  # authorized; the GPU container is starting
        except urllib.error.URLError as error:
            if not isinstance(error.reason, (TimeoutError, socket.timeout)):
                raise RuntimeError(f"Could not reach the Modal server through the proxy: {error.reason}")

    def ensure_proxy(self, job: Job) -> None:
        with self.proxy_lock:
            if self.proxy_running():
                return
            if not self.modal_url():
                raise RuntimeError("MODAL_OLLAMA_URL is not set in .env; deploy the Modal server first.")
            if not self.modal_token_set():
                raise RuntimeError("No COWRITER_MODAL_TOKEN in .env; press Deploy to create it.")
            job.write(f"Starting the Modal proxy on {PROXY_URL}...")
            PROXY_LOG.parent.mkdir(parents=True, exist_ok=True)
            with PROXY_LOG.open("a", encoding="utf-8") as log:
                self.proxy = subprocess.Popen(
                    [sys.executable, "-m", "backend.evals.modal.proxy", "--port", str(PROXY_PORT)],
                    cwd=REPO_ROOT, stdout=log, stderr=log, start_new_session=True,
                )
            for _ in range(40):
                if self.proxy_running():
                    return
                if self.proxy.poll() is not None:
                    tail = PROXY_LOG.read_text(encoding="utf-8").strip().splitlines()[-5:]
                    raise RuntimeError("The Modal proxy exited at start:\n" + "\n".join(tail))
                time.sleep(0.25)
            raise RuntimeError(f"The Modal proxy did not start; see {PROXY_LOG}.")

    def warm(self, job: Job, model: str) -> None:
        """Start the GPU container and load the model, so the first example doesn't time out."""
        job.write(f"Loading {model} on Modal (a cold GPU container can take a few minutes)...")
        started = time.monotonic()
        try:
            http_json(PROXY_URL + "/api/generate", body={"model": model, "keep_alive": "30m"}, timeout=15 * 60)
        except urllib.error.HTTPError as error:
            body = error.read().decode(errors="replace")[:300]
            if error.code == 401:
                raise RuntimeError(f"The Modal server rejected COWRITER_MODAL_TOKEN ({body}); press Deploy to sync it.")
            raise RuntimeError(f"Modal could not load {model}: {body}")
        job.write(f"{model} loaded in {time.monotonic() - started:.0f}s.")

    def stop_proxy(self) -> None:
        with self.proxy_lock:
            if self.proxy is not None and self.proxy.poll() is None:
                self.proxy.terminate()
            self.proxy = None

    # Google Colab runtime and SSH tunnel (see backend.evals.colab).
    def colab_config(self) -> dict[str, Any]:
        return load_colab_config()

    def colab_tunnel_running(self) -> bool:
        """Whether something listens on the Colab tunnel port (local check only)."""
        try:
            with socket.create_connection(("127.0.0.1", COLAB_PORT), timeout=1):
                return True
        except OSError:
            return False

    def colab_models(self) -> list[str]:
        if not self.colab_tunnel_running():
            return []
        try:
            tags = http_json(COLAB_URL + "/api/tags")
        except (OSError, ValueError):
            return []
        return sorted(model["name"] for model in tags.get("models", []))

    def ensure_colab_tunnel(self, job: Job) -> None:
        with self.colab_tunnel_lock:
            if self.colab_tunnel_running() and reachable(COLAB_URL):
                return
            if self.colab_tunnel is not None and self.colab_tunnel.poll() is None:
                try:
                    os.killpg(self.colab_tunnel.pid, signal.SIGTERM)
                except (OSError, ProcessLookupError):
                    self.colab_tunnel.terminate()
                self.colab_tunnel = None
            job.write(f"Opening the Colab SSH tunnel on {COLAB_URL}...")
            COLAB_TUNNEL_LOG.parent.mkdir(parents=True, exist_ok=True)
            with COLAB_TUNNEL_LOG.open("a", encoding="utf-8") as log:
                self.colab_tunnel = subprocess.Popen(
                    [sys.executable, "-m", "backend.evals.colab.tunnel", "--port", str(COLAB_PORT)],
                    cwd=REPO_ROOT, stdout=log, stderr=log, start_new_session=True,
                )
            for _ in range(180):
                if self.colab_tunnel_running() and reachable(COLAB_URL):
                    return
                if self.colab_tunnel.poll() is not None:
                    tail = COLAB_TUNNEL_LOG.read_text(encoding="utf-8", errors="replace").strip().splitlines()[-8:]
                    raise RuntimeError("The Colab SSH tunnel exited at start:\n" + "\n".join(tail))
                time.sleep(0.5)
            raise RuntimeError(f"The Colab SSH tunnel did not become ready; see {COLAB_TUNNEL_LOG}.")

    def warm_colab(self, job: Job, model: str) -> None:
        """Load the model into Colab GPU memory so the first example does not time out."""
        job.write(f"Loading {model} on Colab...")
        started = time.monotonic()
        try:
            http_json(COLAB_URL + "/api/generate", body={"model": model, "keep_alive": "30m"}, timeout=15 * 60)
        except urllib.error.HTTPError as error:
            body = error.read().decode(errors="replace")[:300]
            raise RuntimeError(f"Colab could not load {model}: {body}")
        job.write(f"{model} loaded in {time.monotonic() - started:.0f}s.")

    def stop_colab_tunnel(self) -> None:
        with self.colab_tunnel_lock:
            if self.colab_tunnel is not None and self.colab_tunnel.poll() is None:
                try:
                    os.killpg(self.colab_tunnel.pid, signal.SIGTERM)
                except (OSError, ProcessLookupError):
                    self.colab_tunnel.terminate()
            self.colab_tunnel = None


# ---------------------------------------------------------------- runs on disk


def run_dirs(runs_dir: Path) -> list[Path]:
    if not runs_dir.is_dir():
        return []
    # A bench folder holds one run per model; list those runs individually.
    found = []
    for folder in runs_dir.iterdir():
        if (folder / "meta.json").exists():
            found.append(folder)
        elif folder.is_dir():
            found += [inner for inner in folder.iterdir() if (inner / "meta.json").exists()]
    return sorted(found, key=lambda path: path.stat().st_mtime, reverse=True)


def run_name(run_dir: Path, runs_dir: Path) -> str:
    return run_dir.relative_to(runs_dir).as_posix()


def target_of(meta: dict[str, Any]) -> str:
    url = (meta.get("ollama_url") or "").rstrip("/")
    if url.endswith(f":{PROXY_PORT}"):
        return "modal"
    if url.endswith(f":{COLAB_PORT}"):
        return "colab"
    return "local" if meta.get("provider") == "ollama" else meta.get("provider") or "?"


def run_overview(run_dir: Path, name: str, active: bool, prompts: "PromptVersions | None" = None) -> dict[str, Any]:
    meta = json.loads((run_dir / "meta.json").read_text(encoding="utf-8"))
    results = runner.load_results(run_dir)
    summary = runner.summarize(results) if results else {}
    headline = {}
    for dataset, metric in HEADLINE.items():
        overall = (summary.get(dataset) or {}).get("all")
        if overall is None:
            continue
        value = overall.get(metric)
        if dataset == "file_qa" and not overall.get("judged"):
            metric, value = "token_f1", overall.get("token_f1")
        headline[dataset] = {"metric": metric, "value": value, "examples": overall.get("examples"),
                             "errors": overall.get("errors")}
    overall_usage = [item.get("usage") for item in results if item.get("usage")]
    usage = runner._usage_metrics(overall_usage) if overall_usage else {}
    return {
        "name": name, "model": meta.get("model"), "provider": meta.get("provider"), "target": target_of(meta),
        "started_at": meta.get("started_at"), "datasets": meta.get("datasets"), "language": meta.get("language"),
        "limit": meta.get("limit"), "validated_only": meta.get("validated_only"),
        "judge": (meta.get("judge") or {}).get("model"), "git_commit": meta.get("git_commit"),
        "examples": len(results), "errors": sum(bool(r.get("error")) for r in results),
        "passed": sum((r.get("score") or {}).get("passed") is True for r in results),
        "scored": sum((r.get("score") or {}).get("passed") is not None for r in results),
        "mean_seconds": runner._ratio(sum(r.get("seconds", 0) for r in results), len(results)),
        "output_tokens_per_second": usage.get("output_tokens_per_second"),
        "thinking_seconds_per_example": usage.get("thinking_seconds_per_example"),
        "headline": headline, "active": active,
        "prompt_version": prompts.version_of(meta) if prompts else meta.get("prompt_version"),
    }


def example_rows(results: list[dict[str, Any]]) -> list[dict[str, Any]]:
    rows = []
    for result in results:
        score, usage = result.get("score") or {}, result.get("usage") or {}
        passed = score.get("passed")
        rows.append({
            "id": result["id"], "dataset": result.get("dataset"), "language": result.get("language"),
            "validation_status": result.get("validation_status"),
            "result": "error" if result.get("error") else {True: "pass", False: "fail", None: "unscored"}[passed],
            "detail": result.get("error") or detail_of(result.get("dataset"), score),
            "seconds": result.get("seconds"), "prompt_tokens": usage.get("prompt_tokens"),
            "completion_tokens": usage.get("completion_tokens"), "thinking_tokens": usage.get("thinking_tokens"),
            "output_tokens_per_second": usage.get("output_tokens_per_second"),
        })
    return rows


def detail_of(dataset: str | None, score: dict[str, Any]) -> str:
    if not score:
        return ""
    if dataset == "proofreading":
        return f"TP {score['true_positives']} · FP {score['false_positives']} · FN {score['false_negatives']}"
    if dataset == "autofill":
        wrong = [key for key, ok in score.get("fields", {}).items() if not ok]
        return "wrong: " + ", ".join(wrong) if wrong else ("no title" if not score.get("title_present") else "all fields right")
    if dataset == "tool_loop":
        parts = []
        if score.get("model_error"):
            parts.append(score["model_error"])
        if score.get("missing_calls"):
            parts.append("missing " + ", ".join(score["missing_calls"]))
        if score.get("unexpected_calls"):
            parts.append("unexpected " + ", ".join(map(str, score["unexpected_calls"])))
        if not score.get("no_tool_ok", True):
            parts.append("called a tool when none was needed")
        parts += score.get("state_errors") or []
        return "; ".join(parts) or f"{score.get('calls_made', 0)} calls"
    if dataset == "file_qa":
        verdict = score.get("verdict")
        return (f"{verdict}: {score.get('judge_reason') or ''}" if verdict else f"token F1 {score.get('token_f1')}").strip()
    return ""


def to_csv(rows: list[dict[str, Any]]) -> str:
    columns: list[str] = []
    for row in rows:
        columns += [key for key in row if key not in columns]
    buffer = io.StringIO()
    writer = csv.DictWriter(buffer, fieldnames=columns)
    writer.writeheader()
    writer.writerows(rows)
    return buffer.getvalue()


def comparison_rows(runs: list[tuple[str, dict[str, Any], dict[str, Any]]]) -> list[dict[str, Any]]:
    """One row per run × dataset × group, every metric flattened into a column (spreadsheet-friendly)."""
    rows = []
    for name, meta, summary in runs:
        for dataset, groups in summary.items():
            for group, metrics in groups.items():
                row = {"run": name, "model": meta.get("model"), "target": target_of(meta),
                       "dataset": dataset, "group": group}
                flatten("", metrics, row)
                rows.append(row)
    return rows


# ---------------------------------------------------------------- prompt versions


PROMPT_SOURCES = ("backend/prompts", "backend/services", "backend/tools", "backend/llm/contracts.py")


class PromptVersions:
    """Prompt versions of runs: recorded by the runner, or inferred for runs from before that.

    The current version is rendered in a subprocess so edits to the prompts show up without
    restarting the dashboard. A run without a recorded version gets the current one only when
    no prompt source file changed between its commit and the working tree.
    """

    def __init__(self, runs_dir: Path) -> None:
        self.runs_dir = runs_dir
        self.labels_path = runs_dir / "prompt_labels.json"
        self._current: tuple[float, tuple[dict[str, Any], dict[str, str]]] | None = None
        self._unchanged_since: dict[str, bool] = {}
        self.lock = threading.Lock()

    def _sources_mtime(self) -> float:
        latest = 0.0
        for source in PROMPT_SOURCES:
            path = REPO_ROOT / source
            files = path.rglob("*.py") if path.is_dir() else [path]
            latest = max([latest, *(f.stat().st_mtime for f in files if f.exists())])
        return latest

    def current(self) -> tuple[dict[str, Any], dict[str, str]]:
        with self.lock:
            mtime = self._sources_mtime()
            if self._current is None or self._current[0] != mtime:
                done = subprocess.run(
                    [sys.executable, "-c", "import json; from backend.evals import prompt_version as p; "
                     "v, t = p.current(); print(json.dumps({'version': v, 'texts': t}))"],
                    cwd=REPO_ROOT, capture_output=True, text=True, timeout=120,
                )
                if done.returncode != 0:
                    raise RuntimeError("Could not render the current prompts: " + done.stderr.strip()[-400:])
                body = json.loads(done.stdout.strip().splitlines()[-1])
                self._current = (mtime, (body["version"], body["texts"]))
                self._unchanged_since.clear()
            return self._current[1]

    def _unchanged(self, commit: str) -> bool:
        if commit not in self._unchanged_since:
            done = subprocess.run(["git", "diff", "--quiet", commit, "--", *PROMPT_SOURCES], cwd=REPO_ROOT,
                                  capture_output=True)
            self._unchanged_since[commit] = done.returncode == 0
        return self._unchanged_since[commit]

    def version_of(self, meta: dict[str, Any]) -> dict[str, Any] | None:
        recorded = meta.get("prompt_version")
        if recorded:
            return {**recorded, "source": "recorded"}
        commit = meta.get("git_commit")
        if commit:
            try:
                version, _ = self.current()
                if self._unchanged(commit):
                    return {**version, "source": "inferred"}
            except (RuntimeError, OSError, subprocess.SubprocessError, ValueError):
                return None
        return None

    def texts_of(self, version_id: str, run_dirs: list[Path]) -> dict[str, str] | None:
        for run_dir in run_dirs:
            prompts = run_dir / "prompts.json"
            if not prompts.exists():
                continue
            meta = json.loads((run_dir / "meta.json").read_text(encoding="utf-8"))
            if (meta.get("prompt_version") or {}).get("id") == version_id:
                return json.loads(prompts.read_text(encoding="utf-8"))
        version, texts = self.current()
        return texts if version["id"] == version_id else None

    def labels(self) -> dict[str, str]:
        if not self.labels_path.exists():
            return {}
        return json.loads(self.labels_path.read_text(encoding="utf-8"))

    def set_label(self, version_id: str, label: str) -> None:
        labels = self.labels()
        if label.strip():
            labels[version_id] = label.strip()[:120]
        else:
            labels.pop(version_id, None)
        self.runs_dir.mkdir(parents=True, exist_ok=True)
        temporary = self.labels_path.with_suffix(".tmp")
        temporary.write_text(json.dumps(labels, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
        temporary.replace(self.labels_path)


def prompt_diff(old: dict[str, str] | None, new: dict[str, str] | None) -> dict[str, str | None]:
    """A unified diff per component; None when either side's text isn't available."""
    diffs: dict[str, str | None] = {}
    for component in prompt_version.COMPONENTS:
        if old is None or new is None:
            diffs[component] = None
            continue
        lines = difflib.unified_diff(old.get(component, "").splitlines(), new.get(component, "").splitlines(),
                                     "before", "after", lineterm="", n=2)
        diffs[component] = "\n".join(lines)
    return diffs


def history(overviews: list[dict[str, Any]], labels: dict[str, str], current: dict[str, Any] | None) -> dict[str, Any]:
    """Runs grouped by prompt version, oldest version first, with what changed from the one before."""
    groups: dict[str, dict[str, Any]] = {}
    unknown = []
    for run in overviews:
        version = run.get("prompt_version")
        if not version:
            unknown.append(run)
            continue
        group = groups.setdefault(version["id"], {
            "id": version["id"], "components": version["components"], "label": labels.get(version["id"]),
            "inferred": True, "runs": [],
        })
        group["inferred"] = group["inferred"] and version.get("source") == "inferred"
        group["runs"].append(run)
    ordered = sorted(groups.values(), key=lambda g: min(r.get("started_at") or "" for r in g["runs"]))
    previous = None
    for group in ordered:
        group["runs"].sort(key=lambda r: r.get("started_at") or "", reverse=True)
        group["first_run"] = group["runs"][-1].get("started_at")
        group["last_run"] = group["runs"][0].get("started_at")
        group["previous"] = previous["id"] if previous else None
        group["changed"] = [c for c in prompt_version.COMPONENTS
                            if previous and previous["components"].get(c) != group["components"].get(c)]
        group["current"] = bool(current and current["id"] == group["id"])
        previous = group
    return {"current": current, "versions": ordered, "unknown": unknown,
            "dataset_components": prompt_version.DATASET_COMPONENT}


# ---------------------------------------------------------------- app


def app_connections() -> list[dict[str, Any]]:
    """The app's provider connections, for choosing a file-QA judge (read-only)."""
    path = runner.source_database()
    if not path.exists():
        return []
    with sqlite3.connect(f"file:{path}?mode=ro", uri=True) as connection:
        rows = connection.execute(
            "SELECT id, provider, account_label, status FROM provider_connections ORDER BY id").fetchall()
    return [{"id": r[0], "provider": r[1], "label": r[2], "status": r[3]} for r in rows]


def create_app(runs_dir: Path = runner.RUNS_DIR, queue: JobQueue | None = None,
               backends: Backends | None = None) -> Flask:
    app = Flask(__name__, static_folder=None)
    app.json.sort_keys = False  # keep the runner's metric order (examples, errors, pass rate first)
    queue = queue or JobQueue()
    backends = backends or Backends()
    prompts = PromptVersions(runs_dir)

    def overviews() -> list[dict[str, Any]]:
        active = queue.active_runs()
        found = []
        for path in run_dirs(runs_dir):
            try:
                found.append(run_overview(path, run_name(path, runs_dir), path.name in active, prompts))
            except (OSError, ValueError, KeyError) as error:
                found.append({"name": run_name(path, runs_dir), "error": str(error)})
        return found

    def find_run(name: str) -> Path:
        path = (runs_dir / name).resolve()
        if runs_dir.resolve() not in path.parents or not (path / "meta.json").exists():
            abort(404)
        return path

    def download(content: str, filename: str, mimetype: str) -> Response:
        return Response(content, mimetype=mimetype,
                        headers={"Content-Disposition": f'attachment; filename="{filename}"'})

    @app.get("/")
    def index():
        return send_from_directory(STATIC_DIR, "dashboard.html")

    @app.get("/api/status")
    def status():
        colab_cfg = backends.colab_config()
        colab_tunnel = backends.colab_tunnel_running()
        return jsonify({
            "local": {"ollama": reachable(LOCAL_OLLAMA), "url": LOCAL_OLLAMA},
            "modal": {"url": backends.modal_url(), "token": backends.modal_token_set(),
                      "proxy": backends.proxy_running(), "proxy_url": PROXY_URL},
            "colab": {"session": colab_cfg["session"], "gpu": colab_cfg["gpu"],
                      "drive_cache": colab_cfg["drive_cache"], "tunnel": colab_tunnel,
                      "ollama": colab_tunnel and reachable(COLAB_URL), "tunnel_url": COLAB_URL},
        })

    @app.get("/api/options")
    def options():
        return jsonify({
            "datasets": [{"name": name, "description": ds.DESCRIPTIONS.get(name, "")} for name in ds.DATASETS],
            "languages": sorted(ds.LANGUAGES), "suggested": SUGGESTED_MODELS, "connections": app_connections(),
        })

    @app.get("/api/models")
    def models():
        target = request.args.get("target", "local")
        if target == "local":
            return jsonify({"installed": backends.local_models()})
        if target == "modal":
            return jsonify({"installed": backends.modal_models(refresh=request.args.get("refresh") == "1")})
        if target == "colab":
            return jsonify({"installed": backends.colab_models()})
        abort(400)

    @app.get("/api/jobs")
    def jobs():
        return jsonify([job.to_dict() for job in reversed(queue.jobs)])

    @app.get("/api/jobs/<int:job_id>")
    def job(job_id: int):
        found = queue.get(job_id)
        if found is None:
            abort(404)
        return jsonify(found.to_dict(full_log=True))

    @app.post("/api/jobs/<int:job_id>/cancel")
    def cancel(job_id: int):
        found = queue.get(job_id)
        if found is None:
            abort(404)
        if found.status in {"queued", "running"}:
            found.cancel()
            if found.status == "queued":
                found.status = "cancelled"
        return jsonify(found.to_dict())

    @app.post("/api/jobs")
    def create_jobs():
        body = request.get_json(silent=True) or {}
        kind = body.get("kind")
        if kind == "run":
            try:
                jobs = run_jobs(body)
            except ValueError as error:
                return jsonify({"error": str(error)}), 400
            created = [queue.add(job) for job in jobs]
        elif kind == "pull":
            pull_target = body.get("target") or "modal"
            if pull_target not in {"modal", "colab"}:
                return jsonify({"error": "Choose modal or colab to pull models."}), 400
            models = [m.strip() for m in body.get("models") or [] if m.strip()]
            if not models:
                return jsonify({"error": "Choose at least one model."}), 400
            if pull_target == "colab":
                created = [queue.add(Job("pull", "colab", "Pull to Colab: " + ", ".join(models), [pull_colab_step(models)]))]
            else:
                created = [queue.add(Job("pull", "modal", "Pull to Modal: " + ", ".join(models), [pull_step(models)]))]
        elif kind == "deploy":
            created = [queue.add(Job("deploy", "modal", "Deploy the Modal server", [deploy_step]))]
        elif kind == "stop_modal":
            created = [queue.add(Job("stop", "modal", "Stop the Modal server", [stop_step]))]
        elif kind == "start_colab":
            created = [queue.add(Job("start", "colab", "Start the Colab runtime", [start_colab_step]))]
        elif kind == "stop_colab":
            created = [queue.add(Job("stop", "colab", "Stop the Colab runtime", [stop_colab_step]))]
        else:
            return jsonify({"error": f"Unknown job kind {kind!r}."}), 400
        return jsonify([job.to_dict() for job in created]), 201

    def run_jobs(body: dict[str, Any]) -> list[Job]:
        target = body.get("target")
        if target not in TARGETS:
            raise ValueError("Choose where to run: local, modal, or colab.")
        models = [m.strip() for m in body.get("models") or [] if m.strip()]
        if not models:
            raise ValueError("Choose at least one model.")
        datasets = [d for d in body.get("datasets") or [] if d in ds.DATASETS] or list(ds.DATASETS)
        options: list[str] = ["--ollama-url", TARGETS[target]]
        for dataset in datasets:
            options += ["--dataset", dataset]
        if body.get("language") in ds.LANGUAGES:
            options += ["--language", body["language"]]
        if body.get("limit"):
            options += ["--limit", str(int(body["limit"]))]
        if body.get("validated_only"):
            options.append("--validated-only")
        if body.get("judge_connection") and body.get("judge_model"):
            options += ["--judge-connection", str(int(body["judge_connection"])), "--judge-model", body["judge_model"]]
        stamp = datetime.now().strftime("%Y%m%d-%H%M%S")
        jobs = []
        for model in models:
            run_dir = (runs_dir / f"{stamp}-{runner.slug(model)}-{target}").resolve()
            steps = [ensure_model_step(target, model)]
            if target == "modal":
                steps.append(lambda job, model=model: backends.warm(job, model))
            elif target == "colab":
                steps.append(lambda job, model=model: backends.warm_colab(job, model))
            argv = [sys.executable, "-m", "backend.evals.runner", "run", "--model", model,
                    "--run-dir", str(run_dir), *options]
            steps.append(lambda job, argv=argv: job.run_process(argv))
            jobs.append(Job("run", target, f"{model} on {target}", steps, run_dir=run_dir, model=model))
        return jobs

    def ensure_model_step(target: str, model: str) -> Callable[[Job], None]:
        def step(job: Job) -> None:
            if target == "local":
                if model_key(model) not in {model_key(m) for m in backends.local_models()}:
                    job.write(f"{model} is not installed locally; pulling it.")
                    job.run_process(["ollama", "pull", model])
                return
            if target == "colab":
                if not (backends.colab_tunnel_running() and reachable(COLAB_URL)):
                    start_colab_step(job)
                if model_key(model) not in {model_key(m) for m in backends.colab_models()}:
                    job.write(f"{model} is not in the Colab session; pulling it first.")
                    pull_colab_step([model])(job)
                return
            backends.ensure_proxy(job)
            backends.check_token(job)
            if model_key(model) not in {model_key(m) for m in backends.modal_models(refresh=True)}:
                job.write(f"{model} is not in the Modal volume; downloading it there first (CPU only).")
                pull_step([model])(job)
        return step

    def pull_step(models: list[str]) -> Callable[[Job], None]:
        def step(job: Job) -> None:
            job.run_process([*modal_cli(), "run", MODAL_APP_FILE, "--models", ",".join(models)])
            backends.forget_modal_models()
            backends.restart_server(job)
        return step

    def deploy_step(job: Job) -> None:
        if not backends.modal_token_set():
            job.write("Creating the server's access key (COWRITER_MODAL_TOKEN in .env and the Modal secret)...")
        job.run_process([sys.executable, "-m", "backend.evals.modal.auth", "--sync"] if backends.modal_token_set()
                        else [sys.executable, "-m", "backend.evals.modal.auth"])
        job.run_process([*modal_cli(), "deploy", MODAL_APP_FILE])
        url = next((word for line in job.log for word in line.split() if word.startswith("https://")
                    and word.endswith(".modal.run")), None)
        if url:
            save_env_value("MODAL_OLLAMA_URL", url)
            job.write(f"Saved MODAL_OLLAMA_URL={url} to .env.")

    def stop_step(job: Job) -> None:
        backends.stop_proxy()
        job.run_process([*modal_cli(), "app", "stop", MODAL_APP_NAME])
        job.write("Stopped. Deploy again to run on Modal.")

    def start_colab_step(job: Job) -> None:
        job.run_process([sys.executable, "-m", "backend.evals.colab.runtime", "start"])
        backends.ensure_colab_tunnel(job)

    def pull_colab_step(models: list[str]) -> Callable[[Job], None]:
        def step(job: Job) -> None:
            if not (backends.colab_tunnel_running() and reachable(COLAB_URL)):
                start_colab_step(job)
            job.run_process([sys.executable, "-m", "backend.evals.colab.runtime", "pull", "--models", ",".join(models)])
        return step

    def stop_colab_step(job: Job) -> None:
        backends.stop_colab_tunnel()
        job.run_process([sys.executable, "-m", "backend.evals.colab.runtime", "stop"])
        job.write("Stopped the Colab session. Start again to run on Colab.")

    @app.get("/api/runs")
    def runs():
        return jsonify(overviews())

    @app.get("/api/history")
    def run_history():
        try:
            current, _ = prompts.current()
        except (RuntimeError, OSError, subprocess.SubprocessError, ValueError):
            current = None
        return jsonify(history([r for r in overviews() if "error" not in r], prompts.labels(), current))

    @app.put("/api/prompt-versions/<version_id>")
    def label_version(version_id: str):
        body = request.get_json(silent=True) or {}
        if not isinstance(body.get("label"), str):
            return jsonify({"error": "label must be a string."}), 400
        prompts.set_label(version_id, body["label"])
        return jsonify({"id": version_id, "label": prompts.labels().get(version_id)})

    @app.get("/api/prompt-versions/<version_id>/diff")
    def version_diff(version_id: str):
        against = request.args.get("against")
        if not against:
            return jsonify({"error": "against is required."}), 400
        dirs = run_dirs(runs_dir)
        return jsonify(prompt_diff(prompts.texts_of(against, dirs), prompts.texts_of(version_id, dirs)))

    @app.get("/api/prompt-versions/<version_id>/texts")
    def version_texts(version_id: str):
        texts = prompts.texts_of(version_id, run_dirs(runs_dir))
        if texts is None:
            abort(404)
        return jsonify(texts)

    @app.get("/api/runs/<path:name>/results")
    def run_results(name: str):
        path = find_run(name)
        results = runner.load_results(path)
        meta = json.loads((path / "meta.json").read_text(encoding="utf-8"))
        return jsonify({"meta": meta, "target": target_of(meta), "summary": runner.summarize(results) if results else {},
                        "rows": example_rows(results)})

    @app.get("/api/runs/<path:name>/export")
    def export_run(name: str):
        path = find_run(name)
        results = runner.load_results(path)
        base = name.replace("/", "_")
        if request.args.get("format") == "json":
            meta = json.loads((path / "meta.json").read_text(encoding="utf-8"))
            payload = {"meta": meta, "summary": runner.summarize(results) if results else {}, "results": results}
            return download(json.dumps(payload, ensure_ascii=False, indent=2), f"{base}.json", "application/json")
        return download(to_csv(example_rows(results)), f"{base}-examples.csv", "text/csv")

    @app.get("/api/export")
    def export_comparison():
        names = [n for n in request.args.get("runs", "").split(",") if n]
        if not names:
            abort(400, "Choose runs to export.")
        runs = []
        for name in names:
            path = find_run(name)
            meta = json.loads((path / "meta.json").read_text(encoding="utf-8"))
            results = runner.load_results(path)
            runs.append((name, meta, runner.summarize(results) if results else {}))
        stamp = datetime.now().strftime("%Y%m%d-%H%M%S")
        if request.args.get("format") == "json":
            payload = [{"run": n, "meta": m, "summary": s} for n, m, s in runs]
            return download(json.dumps(payload, ensure_ascii=False, indent=2), f"benchmark-{stamp}.json", "application/json")
        return download(to_csv(comparison_rows(runs)), f"benchmark-{stamp}.csv", "text/csv")

    return app


def save_env_value(key: str, value: str, path: Path | None = None) -> None:
    from backend.evals.modal.proxy import ENV_FILE

    path = path or ENV_FILE
    lines = path.read_text(encoding="utf-8").splitlines() if path.exists() else []
    for index, line in enumerate(lines):
        if line.strip().removeprefix("export ").split("=", 1)[0].strip() == key:
            lines[index] = f"{key}={value}"
            break
    else:
        lines.append(f"{key}={value}")
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--port", type=int, default=5051)
    args = parser.parse_args()
    print(f"Benchmark dashboard on http://127.0.0.1:{args.port}")
    create_app().run(host="127.0.0.1", port=args.port, debug=False, threaded=True)


if __name__ == "__main__":
    main()
