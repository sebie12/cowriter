"""Ollama on a Modal GPU, for eval models too large for this computer.

Not imported by the app or the tests; run it with the Modal CLI (no project dependency):

    uvx modal token new                                              # once: log in
    python -m backend.evals.modal.auth                               # once: create the access key
    uvx modal run backend/evals/modal/ollama_app.py --models gemma4:31b,qwen3.6:27b   # download into the volume
    uvx modal deploy backend/evals/modal/ollama_app.py               # prints the server URL
    uvx modal app stop cowriter-ollama                               # stop it

The server runs the same Ollama version and context size as the local one, so local and Modal
results compare like for like. Ollama listens inside the container only; the public port is a
small gate that requires ``Authorization: Bearer <COWRITER_MODAL_TOKEN>`` (a random key kept in
.env and in the Modal secret ``cowriter-ollama-auth``). The local proxy in
``backend.evals.modal.proxy`` adds it, so Cowriter talks to the server as if it were a local Ollama.
(Modal's own proxy auth tokens were rejected for this workspace, so the server checks its own key.)

Settings, read when deploying: COWRITER_MODAL_GPU (default L40S, 48 GB; "A100-80GB" or "H100"
for qwen3.5:122b), COWRITER_OLLAMA_CONTEXT (default 4096, Ollama's local default).
"""

import hmac
import http.client
import os
import subprocess
import threading
import time
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import modal


OLLAMA_VERSION = "0.40.21"  # keep equal to the local `ollama --version`
GPU = os.environ.get("COWRITER_MODAL_GPU", "L40S")
CONTEXT = os.environ.get("COWRITER_OLLAMA_CONTEXT", "4096")
MODELS_DIR = "/models"
PORT = 11434  # Ollama, inside the container only
GATE_PORT = 8000  # the public port: checks the key, then forwards to Ollama
AUTH_SECRET = "cowriter-ollama-auth"  # Modal secret holding COWRITER_MODAL_TOKEN (see backend.evals.modal.auth)
HOP_BY_HOP = {"connection", "keep-alive", "transfer-encoding", "te", "trailer", "upgrade", "host",
              "content-length", "authorization"}

app = modal.App("cowriter-ollama")
volume = modal.Volume.from_name("cowriter-ollama-models", create_if_missing=True)
image = (
    modal.Image.debian_slim(python_version="3.12")
    .apt_install("curl", "ca-certificates", "zstd")
    .run_commands(f"curl -fsSL https://ollama.com/install.sh | OLLAMA_VERSION={OLLAMA_VERSION} sh")
    .env({
        "OLLAMA_HOST": f"127.0.0.1:{PORT}",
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
    secrets=[modal.Secret.from_name(AUTH_SECRET)],
    max_containers=1,  # one GPU: the runner is sequential and models stay loaded
)
@modal.concurrent(max_inputs=8)
@modal.web_server(GATE_PORT, startup_timeout=5 * 60)
def serve() -> None:
    start_ollama()
    token = os.environ["COWRITER_MODAL_TOKEN"]
    server = ThreadingHTTPServer(("0.0.0.0", GATE_PORT), gate_handler(token))
    threading.Thread(target=server.serve_forever, daemon=True).start()


def gate_handler(token: str) -> type[BaseHTTPRequestHandler]:
    """Only requests with ``Authorization: Bearer <token>`` reach Ollama; responses stream back."""
    expected = f"Bearer {token}".encode()

    class Gate(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.0"  # the response ends when the connection closes: streams pass through

        def forward(self) -> None:
            if not hmac.compare_digest(self.headers.get("Authorization", "").encode(), expected):
                self.send_response(401)
                self.send_header("Content-Type", "text/plain")
                self.end_headers()
                self.wfile.write(b"cowriter-ollama: missing or wrong COWRITER_MODAL_TOKEN")
                return
            length = int(self.headers.get("Content-Length") or 0)
            body = self.rfile.read(length) if length else None
            headers = {k: v for k, v in self.headers.items() if k.lower() not in HOP_BY_HOP}
            connection = http.client.HTTPConnection("127.0.0.1", PORT, timeout=30 * 60)
            try:
                connection.request(self.command, self.path, body=body, headers=headers)
                response = connection.getresponse()
                self.send_response(response.status, response.reason)
                for key, value in response.getheaders():
                    if key.lower() not in HOP_BY_HOP:
                        self.send_header(key, value)
                self.end_headers()
                while chunk := response.read1(64 * 1024):
                    self.wfile.write(chunk)
                    self.wfile.flush()
            except (BrokenPipeError, ConnectionResetError):
                pass
            finally:
                connection.close()

        do_GET = do_POST = do_DELETE = do_HEAD = forward

        def log_message(self, format: str, *args) -> None:
            pass

    return Gate


@app.local_entrypoint()
def main(models: str) -> None:
    pull.remote([name.strip() for name in models.split(",") if name.strip()])
