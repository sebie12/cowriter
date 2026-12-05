"""Ollama on a Modal GPU, for eval models too large for this computer.

Not imported by the app or the tests; run it with the Modal CLI (no project dependency):

    uvx modal token new                                              # once: log in
    uvx modal run backend/evals/modal/ollama_app.py --models gemma4:31b,qwen3.6:27b   # download into the volume
    uvx modal deploy backend/evals/modal/ollama_app.py               # prints the server URL
    uvx modal app stop cowriter-ollama                               # stop it

The server runs the same Ollama version and context size as the local one, so local and Modal
results compare like for like. It only accepts requests carrying a Modal proxy auth token
(``Modal-Key``/``Modal-Secret`` headers): the local proxy in ``backend.evals.modal.proxy`` adds
them, so Cowriter talks to it as if it were a local Ollama.

Settings, read when deploying: COWRITER_MODAL_GPU (default L40S, 48 GB; "A100-80GB" or "H100"
for qwen3.5:122b), COWRITER_OLLAMA_CONTEXT (default 4096, Ollama's local default).
"""

import os
import subprocess
import time
import urllib.request

import modal


OLLAMA_VERSION = "0.32.15"  # keep equal to the local `ollama --version`
GPU = os.environ.get("COWRITER_MODAL_GPU", "L40S")
CONTEXT = os.environ.get("COWRITER_OLLAMA_CONTEXT", "4096")
MODELS_DIR = "/models"
PORT = 11434

app = modal.App("cowriter-ollama")
volume = modal.Volume.from_name("cowriter-ollama-models", create_if_missing=True)
image = (
    modal.Image.debian_slim(python_version="3.12")
    .apt_install("curl", "ca-certificates", "zstd")
    .run_commands(f"curl -fsSL https://ollama.com/install.sh | OLLAMA_VERSION={OLLAMA_VERSION} sh")
    .env({
        "OLLAMA_HOST": f"0.0.0.0:{PORT}",
        "OLLAMA_MODELS": MODELS_DIR,
        "OLLAMA_CONTEXT_LENGTH": CONTEXT,
        "OLLAMA_KEEP_ALIVE": "30m",
    })
)


def start_ollama() -> subprocess.Popen:
    process = subprocess.Popen(["ollama", "serve"])
    for _ in range(120):
        try:
            urllib.request.urlopen(f"http://127.0.0.1:{PORT}/api/version", timeout=1)
            return process
        except OSError:
            time.sleep(0.5)
    raise RuntimeError("ollama serve did not start")


@app.function(image=image, volumes={MODELS_DIR: volume}, timeout=2 * 60 * 60)
def pull(models: list[str]) -> None:
    """Download models into the shared volume (CPU only, so it costs little)."""
    start_ollama()
    for model in models:
        subprocess.run(["ollama", "pull", model], check=True)
        volume.commit()
    subprocess.run(["ollama", "list"], check=True)


@app.function(
    image=image,
    gpu=GPU,
    volumes={MODELS_DIR: volume},
    scaledown_window=10 * 60,  # stay warm between eval examples; billed while idle up to this
    timeout=24 * 60 * 60,
    max_containers=1,  # one GPU: the runner is sequential and models stay loaded
)
@modal.concurrent(max_inputs=8)
@modal.web_server(PORT, startup_timeout=5 * 60, requires_proxy_auth=True)
def serve() -> None:
    subprocess.Popen(["ollama", "serve"])


@app.local_entrypoint()
def main(models: str) -> None:
    pull.remote([name.strip() for name in models.split(",") if name.strip()])
