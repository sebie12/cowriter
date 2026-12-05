"""A loopback proxy that lets Cowriter use the Ollama server running on Modal.

Cowriter only connects to Ollama on this computer, and the Modal server only answers requests
carrying a proxy auth token. This listens on 127.0.0.1, adds the token, and streams responses
back unchanged, so Cowriter (or the eval runner) treats Modal as a local Ollama:

    # .env at the repo root (gitignored): MODAL_PROXY_KEY, MODAL_PROXY_SECRET, optionally MODAL_OLLAMA_URL
    python -m backend.evals.modal.proxy [https://<workspace>--cowriter-ollama-serve.modal.run] --warm gemma4:31b

then run evals with ``--ollama-url http://127.0.0.1:11435``. ``--warm`` starts the GPU container
and loads the model before you begin, since a cold start can outlast the provider's 120 s timeout.
"""

import argparse
import http.client
import json
import os
import sys
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import urlsplit


DEFAULT_PORT = 11435
ENV_FILE = Path(__file__).resolve().parents[3] / ".env"
HOP_BY_HOP = {"connection", "keep-alive", "transfer-encoding", "te", "trailer", "upgrade",
              "proxy-authorization", "proxy-authenticate", "host", "content-length"}


def load_env(path: Path = ENV_FILE) -> dict[str, str]:
    """Read KEY=value lines (comments, blanks and surrounding quotes allowed) from a .env file."""
    values: dict[str, str] = {}
    if not path.is_file():
        return values
    for line in path.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        key, value = line.removeprefix("export ").split("=", 1)
        value = value.strip()
        if len(value) >= 2 and value[0] == value[-1] and value[0] in "\"'":
            value = value[1:-1]
        values[key.strip()] = value
    return values


def setting(name: str, env_file: dict[str, str]) -> str | None:
    """The shell environment wins over .env; empty values count as unset."""
    return os.environ.get(name) or env_file.get(name) or None


class Upstream:
    def __init__(self, url: str, key: str, secret: str, timeout: float = 15 * 60, reload_env: bool = False):
        parts = urlsplit(url.rstrip("/"))
        if parts.scheme not in {"http", "https"} or not parts.hostname:
            raise ValueError(f"Not a server URL: {url}")
        self.scheme, self.host, self.port = parts.scheme, parts.hostname, parts.port
        self.key, self.secret = key, secret
        self.timeout = timeout
        self.reload_env = reload_env

    def refresh(self) -> None:
        """Pick up a token changed in .env without restarting the proxy (the shell still wins)."""
        if not self.reload_env:
            return
        env_file = load_env()
        self.key = setting("MODAL_PROXY_KEY", env_file) or self.key
        self.secret = setting("MODAL_PROXY_SECRET", env_file) or self.secret

    @property
    def headers(self) -> dict[str, str]:
        return {"Modal-Key": self.key, "Modal-Secret": self.secret}

    def connect(self) -> http.client.HTTPConnection:
        cls = http.client.HTTPSConnection if self.scheme == "https" else http.client.HTTPConnection
        return cls(self.host, self.port, timeout=self.timeout)

    def request(self, method: str, path: str, body: bytes | None = None,
                headers: dict[str, str] | None = None) -> tuple[http.client.HTTPConnection, http.client.HTTPResponse]:
        self.refresh()
        connection = self.connect()
        connection.request(method, path, body=body, headers={**(headers or {}), **self.headers})
        return connection, connection.getresponse()


def make_handler(upstream: Upstream) -> type[BaseHTTPRequestHandler]:
    class Handler(BaseHTTPRequestHandler):
        # HTTP/1.0: the response ends when the connection closes, so streamed NDJSON needs no
        # re-chunking and arrives chunk by chunk.
        protocol_version = "HTTP/1.0"

        def forward(self) -> None:
            length = int(self.headers.get("Content-Length") or 0)
            body = self.rfile.read(length) if length else None
            headers = {k: v for k, v in self.headers.items() if k.lower() not in HOP_BY_HOP}
            try:
                connection, response = upstream.request(self.command, self.path, body, headers)
            except OSError as error:
                self.send_error(502, f"Modal server unreachable: {error}")
                return
            try:
                self.send_response(response.status, response.reason)
                for key, value in response.getheaders():
                    if key.lower() not in HOP_BY_HOP:
                        self.send_header(key, value)
                self.end_headers()
                while chunk := response.read1(64 * 1024):
                    self.wfile.write(chunk)
                    self.wfile.flush()
            except (BrokenPipeError, ConnectionResetError):
                pass  # the client gave up (e.g. its timeout); nothing left to send
            finally:
                connection.close()

        do_GET = do_POST = do_DELETE = do_HEAD = forward

        def log_message(self, format: str, *args) -> None:
            sys.stderr.write(f"{self.log_date_time_string()} {format % args}\n")

    return Handler


def warm(upstream: Upstream, model: str) -> None:
    """Start the container and load ``model`` into GPU memory (an empty generate only loads it)."""
    started = time.monotonic()
    print(f"Warming {model} (starts the GPU container if it is cold)...", flush=True)
    connection, response = upstream.request(
        "POST", "/api/generate", json.dumps({"model": model, "keep_alive": "30m"}).encode(),
        {"Content-Type": "application/json"},
    )
    body = response.read().decode("utf-8", "replace")
    connection.close()
    if response.status != 200:
        raise SystemExit(f"Warm-up failed ({response.status}): {body[:300]}")
    print(f"{model} loaded in {time.monotonic() - started:.0f}s.", flush=True)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(prog="python -m backend.evals.modal.proxy", description=__doc__.split("\n\n")[0])
    parser.add_argument("url", nargs="?", help="the Modal server URL printed by `modal deploy` (default: MODAL_OLLAMA_URL)")
    parser.add_argument("--port", type=int, default=DEFAULT_PORT)
    parser.add_argument("--warm", action="append", default=[], metavar="MODEL", help="load this model first (repeatable)")
    args = parser.parse_args(argv)

    env_file = load_env()
    key, secret = setting("MODAL_PROXY_KEY", env_file), setting("MODAL_PROXY_SECRET", env_file)
    if not key or not secret:
        parser.error(f"set MODAL_PROXY_KEY and MODAL_PROXY_SECRET (a Modal proxy auth token) in {ENV_FILE}")
    args.url = args.url or setting("MODAL_OLLAMA_URL", env_file)
    if not args.url:
        parser.error(f"pass the Modal server URL or set MODAL_OLLAMA_URL in {ENV_FILE}")
    upstream = Upstream(args.url, key, secret, reload_env=True)
    for model in args.warm:
        warm(upstream, model)

    server = ThreadingHTTPServer(("127.0.0.1", args.port), make_handler(upstream))
    print(f"Proxying http://127.0.0.1:{args.port} -> {args.url}  (Ctrl+C to stop)", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
