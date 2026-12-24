"""Ollama on a Google Colab GPU via ``google-colab-cli``, for eval models too large for this computer.

Not imported by the app or the tests; invokes ``colab`` from PATH when installed, or falls back to
``uvx --from google-colab-cli colab`` (no project dependency):

    python -m backend.evals.colab.runtime start                     # provision GPU + install/start Ollama
    python -m backend.evals.colab.runtime pull --models gemma4:12b  # download models into the session
    python -m backend.evals.colab.tunnel --warm gemma4:12b          # forward 127.0.0.1:11436 -> Colab Ollama
    python -m backend.evals.colab.runtime stop                      # terminate the Colab session

The server pins the same Ollama version and context size as the local one (and Modal), so local,
Modal, and Colab results compare like for like.

Settings (shell environment wins over ``.env`` at the repo root):
  COWRITER_COLAB_SESSION      session name (default ``cowriter-ollama``)
  COWRITER_COLAB_GPU          GPU accelerator for ``colab new`` (default ``L4``; e.g. T4, L4, A100, H100)
  COWRITER_COLAB_HIGH_MEM     truthy (1/true/yes) to pass ``--high-mem`` to ``colab new``
  COWRITER_COLAB_DRIVE_CACHE  truthy to mount Google Drive and cache pulled models there
  COWRITER_COLAB_MODELS_DIR   override remote ``OLLAMA_MODELS`` path
  COWRITER_COLAB_SSH_KEY      optional SSH key path for ``colab ssh`` / OpenSSH (Ed25519 or ECDSA)
  COWRITER_OLLAMA_CONTEXT     default ``4096`` (matches local Ollama and Modal)
"""

import argparse
import json
import shutil
import subprocess
import sys
from pathlib import Path
from typing import Any

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from backend.evals.modal.proxy import load_env, setting


OLLAMA_VERSION = "0.40.21"  # keep equal to the local `ollama --version` and modal/ollama_app.py
REMOTE_OLLAMA_PORT = 11434
DEFAULT_SESSION = "cowriter-ollama"
DEFAULT_GPU = "L4"
DEFAULT_CONTEXT = "4096"
DEFAULT_KEEP_ALIVE = "30m"
EPHEMERAL_MODELS_DIR = "/content/ollama-models"
DRIVE_MODELS_DIR = "/content/drive/MyDrive/cowriter-ollama-models"
COLAB_PACKAGE = "google-colab-cli"
REPO_ROOT = Path(__file__).resolve().parents[3]
TRUTHY = {"1", "true", "yes", "on"}


def _is_truthy(value: str | None) -> bool:
    return (value or "").strip().lower() in TRUTHY


def colab_cli() -> list[str]:
    """Argv prefix for the Google Colab CLI: local ``colab`` binary if on PATH, else ``uvx``."""
    binary = shutil.which("colab")
    if binary:
        return [binary]
    uvx = shutil.which("uvx") or "uvx"
    return [uvx, "--from", COLAB_PACKAGE, "colab"]


def colab_config(env_file: dict[str, str] | None = None) -> dict[str, Any]:
    """Read Colab runtime settings from shell environment and ``.env`` (shell wins)."""
    env = load_env() if env_file is None else env_file
    drive_cache = _is_truthy(setting("COWRITER_COLAB_DRIVE_CACHE", env))
    models_dir = setting("COWRITER_COLAB_MODELS_DIR", env) or (
        DRIVE_MODELS_DIR if drive_cache else EPHEMERAL_MODELS_DIR
    )
    return {
        "session": setting("COWRITER_COLAB_SESSION", env) or DEFAULT_SESSION,
        "gpu": setting("COWRITER_COLAB_GPU", env) or DEFAULT_GPU,
        "high_mem": _is_truthy(setting("COWRITER_COLAB_HIGH_MEM", env)),
        "drive_cache": drive_cache,
        "models_dir": models_dir,
        "context": setting("COWRITER_OLLAMA_CONTEXT", env) or DEFAULT_CONTEXT,
        "ssh_key": setting("COWRITER_COLAB_SSH_KEY", env),
    }


def bootstrap_script(*, models_dir: str = EPHEMERAL_MODELS_DIR, context: str = DEFAULT_CONTEXT,
                     ollama_version: str = OLLAMA_VERSION) -> str:
    """Python snippet run via ``colab exec`` to install and start Ollama on the remote VM."""
    return f"""\
import os, shutil, subprocess, time, urllib.request

OLLAMA_VERSION = {json.dumps(ollama_version)}
MODELS_DIR = {json.dumps(models_dir)}
CONTEXT = {json.dumps(context)}
PORT = {REMOTE_OLLAMA_PORT}
KEEP_ALIVE = {json.dumps(DEFAULT_KEEP_ALIVE)}
LOG_PATH = "/tmp/cowriter-ollama.log"

gpu = subprocess.run(
    ["nvidia-smi", "--query-gpu=name,memory.total", "--format=csv,noheader"],
    capture_output=True, text=True,
)
if gpu.returncode == 0 and gpu.stdout.strip():
    print("Colab GPU:", gpu.stdout.strip(), flush=True)
else:
    print("Warning: nvidia-smi did not report a GPU.", flush=True)

missing_pkgs = [pkg for cmd, pkg in (("zstd", "zstd"), ("lspci", "pciutils")) if not shutil.which(cmd)]
if missing_pkgs:
    print("Installing system packages:", ", ".join(missing_pkgs), flush=True)
    subprocess.run(["apt-get", "update", "-qq"], check=True)
    subprocess.run(["apt-get", "install", "-y", "-qq", *missing_pkgs], check=True)

installed_ok = False
if shutil.which("ollama"):
    ver = subprocess.run(["ollama", "--version"], capture_output=True, text=True)
    installed_ok = OLLAMA_VERSION in (ver.stdout + ver.stderr)

if not installed_ok:
    print(f"Installing Ollama {{OLLAMA_VERSION}}...", flush=True)
    subprocess.run(
        f"curl -fsSL https://ollama.com/install.sh | OLLAMA_VERSION={{OLLAMA_VERSION}} sh",
        shell=True, check=True,
    )

os.makedirs(MODELS_DIR, exist_ok=True)


def ollama_ready():
    try:
        with urllib.request.urlopen(f"http://127.0.0.1:{{PORT}}/api/version", timeout=2) as response:
            return response.read().decode("utf-8", "replace").strip()
    except OSError:
        return None


version = ollama_ready()
if version:
    print(f"Ollama already running: {{version}}", flush=True)
else:
    env = {{
        **os.environ,
        "OLLAMA_HOST": f"127.0.0.1:{{PORT}}",
        "OLLAMA_MODELS": MODELS_DIR,
        "OLLAMA_CONTEXT_LENGTH": CONTEXT,
        "OLLAMA_KEEP_ALIVE": KEEP_ALIVE,
    }}
    with open(LOG_PATH, "ab") as log:
        subprocess.Popen(
            ["ollama", "serve"],
            env=env,
            stdin=subprocess.DEVNULL,
            stdout=log,
            stderr=subprocess.STDOUT,
            start_new_session=True,
        )
    for _ in range(120):
        version = ollama_ready()
        if version:
            print(f"Ollama started: {{version}} (models: {{MODELS_DIR}}, context: {{CONTEXT}})", flush=True)
            break
        time.sleep(0.5)
    else:
        tail = ""
        if os.path.exists(LOG_PATH):
            with open(LOG_PATH, "r", encoding="utf-8", errors="replace") as log:
                tail = "\\n".join(log.read().splitlines()[-20:])
        raise RuntimeError(f"ollama serve did not start on port {{PORT}}.\\n{{tail}}")
"""


def pull_script(models: list[str]) -> str:
    """Python snippet run via ``colab exec`` to pull Ollama models inside the Colab VM."""
    return f"""\
import os, subprocess, urllib.request

MODELS = {json.dumps(models)}
PORT = {REMOTE_OLLAMA_PORT}

try:
    urllib.request.urlopen(f"http://127.0.0.1:{{PORT}}/api/version", timeout=3).close()
except OSError as error:
    raise RuntimeError(f"Ollama is not running on 127.0.0.1:{{PORT}}; run `start` first ({{error}})")

env = {{**os.environ, "OLLAMA_HOST": f"127.0.0.1:{{PORT}}"}}
for model in MODELS:
    print(f"Pulling {{model}}...", flush=True)
    subprocess.run(["ollama", "pull", model], env=env, check=True)
subprocess.run(["ollama", "list"], env=env, check=True)
"""


def session_exists(session: str, *, cli: list[str] | None = None) -> bool:
    """Whether the named Colab session is currently active according to ``colab status``."""
    done = subprocess.run(
        [*(cli or colab_cli()), "status", "-s", session],
        cwd=REPO_ROOT, capture_output=True, text=True, timeout=60,
    )
    return done.returncode == 0


def exec_python(session: str, code: str, *, cli: list[str] | None = None) -> None:
    subprocess.run(
        [*(cli or colab_cli()), "exec", "-s", session, "--timeout", "0"],
        input=code, text=True, cwd=REPO_ROOT, check=True,
    )


def start_runtime(*, session: str, gpu: str, high_mem: bool = False, drive_cache: bool = False,
                  models_dir: str | None = None, context: str = DEFAULT_CONTEXT,
                  cli: list[str] | None = None) -> None:
    """Ensure the Colab GPU session exists, optionally mount Drive, and start Ollama inside it."""
    prefix = cli or colab_cli()
    if session_exists(session, cli=prefix):
        print(f"Reusing active Colab session {session!r}.", flush=True)
    else:
        cmd = [*prefix, "new", "-s", session, "--gpu", gpu]
        if high_mem:
            cmd.append("--high-mem")
        print(f"Provisioning Colab session {session!r} (GPU: {gpu})...", flush=True)
        subprocess.run(cmd, cwd=REPO_ROOT, check=True)

    if drive_cache:
        print(f"Mounting Google Drive on Colab session {session!r}...", flush=True)
        subprocess.run([*prefix, "drivemount", "-s", session], cwd=REPO_ROOT, check=True)

    target_models_dir = models_dir or (DRIVE_MODELS_DIR if drive_cache else EPHEMERAL_MODELS_DIR)
    print(f"Setting up Ollama {OLLAMA_VERSION} in {session!r} (models: {target_models_dir})...", flush=True)
    exec_python(session, bootstrap_script(models_dir=target_models_dir, context=context), cli=prefix)


def pull_models(models: list[str], *, session: str, cli: list[str] | None = None) -> None:
    clean = [m.strip() for m in models if m.strip()]
    if not clean:
        raise ValueError("Provide at least one model to pull.")
    exec_python(session, pull_script(clean), cli=cli)


def stop_runtime(*, session: str, cli: list[str] | None = None) -> None:
    subprocess.run([*(cli or colab_cli()), "stop", "-s", session], cwd=REPO_ROOT, check=True)


def parse_models_arg(raw_values: list[str]) -> list[str]:
    models: list[str] = []
    for raw in raw_values:
        for item in raw.split(","):
            name = item.strip()
            if name and name not in models:
                models.append(name)
    return models


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="python -m backend.evals.colab.runtime",
        description="Provision and manage an Ollama server on a Google Colab GPU via google-colab-cli.",
    )
    commands = parser.add_subparsers(dest="command", required=True)

    start = commands.add_parser("start", help="provision the Colab GPU session and start Ollama")
    start.add_argument("--session", help="Colab session name (default: COWRITER_COLAB_SESSION or cowriter-ollama)")
    start.add_argument("--gpu", help="GPU type for `colab new` (default: COWRITER_COLAB_GPU or L4)")
    start.add_argument("--high-mem", action="store_true", default=None, help="pass --high-mem to `colab new`")
    start.add_argument("--drive-cache", action="store_true", default=None,
                       help="mount Google Drive and store Ollama models there")
    start.add_argument("--models-dir", help="override remote OLLAMA_MODELS directory")

    pull = commands.add_parser("pull", help="pull Ollama models into the active Colab session")
    pull.add_argument("--session", help="Colab session name (default: COWRITER_COLAB_SESSION or cowriter-ollama)")
    pull.add_argument("--models", action="append", default=[], metavar="M1,M2",
                      help="comma-separated model names (repeatable)")
    pull.add_argument("extra_models", nargs="*", metavar="MODEL", help="additional model names")

    status = commands.add_parser("status", help="print status of the Colab session")
    status.add_argument("--session", help="Colab session name (default: COWRITER_COLAB_SESSION or cowriter-ollama)")

    stop = commands.add_parser("stop", help="terminate the Colab session to stop using compute units")
    stop.add_argument("--session", help="Colab session name (default: COWRITER_COLAB_SESSION or cowriter-ollama)")

    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    cfg = colab_config()
    session = args.session or cfg["session"]

    if args.command == "start":
        drive_cache = cfg["drive_cache"] if args.drive_cache is None else args.drive_cache
        high_mem = cfg["high_mem"] if args.high_mem is None else args.high_mem
        models_dir = args.models_dir or (DRIVE_MODELS_DIR if drive_cache else cfg["models_dir"])
        start_runtime(
            session=session,
            gpu=args.gpu or cfg["gpu"],
            high_mem=high_mem,
            drive_cache=drive_cache,
            models_dir=models_dir,
            context=cfg["context"],
        )
        return 0

    if args.command == "pull":
        models = parse_models_arg([*args.models, *args.extra_models])
        if not models:
            parser.error("provide at least one model via --models or positional arguments")
        pull_models(models, session=session)
        return 0

    if args.command == "status":
        done = subprocess.run([*colab_cli(), "status", "-s", session], cwd=REPO_ROOT)
        return done.returncode

    if args.command == "stop":
        stop_runtime(session=session)
        return 0

    return 1


if __name__ == "__main__":
    raise SystemExit(main())
