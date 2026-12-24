"""A loopback SSH tunnel that lets Cowriter use the Ollama server running on Google Colab.

Cowriter only connects to Ollama on loopback addresses (127.0.0.1). This forwards a local port
(default 11436) to Ollama on the remote Colab VM via OpenSSH and ``colab ssh --proxy-mode``, so
Cowriter (or the eval runner) talks to Colab as if it were a local Ollama:

    python -m backend.evals.colab.tunnel [--session cowriter-ollama] [--port 11436] [--warm gemma4:12b]

then run evals with ``--ollama-url http://127.0.0.1:11436``. Requires an Ed25519 or ECDSA SSH key
(``ssh-keygen -t ed25519``) as required by ``colab ssh``.
"""

import argparse
import json
import os
import shlex
import shutil
import signal
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from backend.evals.colab.runtime import DEFAULT_KEEP_ALIVE, REMOTE_OLLAMA_PORT, colab_cli, colab_config


DEFAULT_PORT = 11436


def build_ssh_command(
    session: str,
    *,
    local_port: int = DEFAULT_PORT,
    remote_port: int = REMOTE_OLLAMA_PORT,
    ssh_key: str | None = None,
    cli: list[str] | None = None,
) -> list[str]:
    """Build the OpenSSH port-forwarding command bridged over ``colab ssh --proxy-mode``."""
    expanded_key = str(Path(ssh_key).expanduser()) if ssh_key else None
    proxy_argv = [*(cli or colab_cli()), "ssh", "--proxy-mode", "--force", "-s", session]
    if expanded_key:
        proxy_argv += ["-i", expanded_key]
    ssh = shutil.which("ssh") or "ssh"
    cmd = [
        ssh,
        "-N",
        "-T",
        "-o", "BatchMode=yes",
        "-o", "StrictHostKeyChecking=no",
        "-o", "UserKnownHostsFile=/dev/null",
        "-o", "ExitOnForwardFailure=yes",
        "-o", "ServerAliveInterval=30",
        "-o", "ServerAliveCountMax=3",
        "-o", f"ProxyCommand={shlex.join(proxy_argv)}",
        "-L", f"127.0.0.1:{local_port}:127.0.0.1:{remote_port}",
    ]
    if expanded_key:
        cmd += ["-i", expanded_key]
    cmd.append("root@colab")
    return cmd


def wait_for_ollama(port: int, process: subprocess.Popen, timeout: float = 90.0) -> str:
    """Wait until Ollama answers ``/api/version`` through the forwarded local port."""
    deadline = time.monotonic() + timeout
    url = f"http://127.0.0.1:{port}/api/version"
    while time.monotonic() < deadline:
        code = process.poll()
        if code is not None:
            raise RuntimeError(
                f"SSH tunnel exited with code {code}. Check that the Colab session is running "
                "(`python -m backend.evals.colab.runtime start`) and that you have an Ed25519 or "
                "ECDSA SSH key (`ssh-keygen -t ed25519`)."
            )
        try:
            with urllib.request.urlopen(url, timeout=1.5) as response:
                if response.status == 200:
                    body = json.loads(response.read().decode("utf-8", "replace") or "{}")
                    return body.get("version") or "unknown"
        except (OSError, ValueError):
            time.sleep(0.5)
    raise RuntimeError(
        f"Timed out after {int(timeout)}s waiting for Ollama on http://127.0.0.1:{port}. "
        "Ensure Ollama is running in the Colab session (`python -m backend.evals.colab.runtime start`)."
    )


def warm(port: int, model: str, timeout: float = 15 * 60) -> None:
    """Load ``model`` into Colab GPU memory (an empty generate only loads it)."""
    started = time.monotonic()
    print(f"Warming {model} on Colab...", flush=True)
    payload = json.dumps({"model": model, "keep_alive": DEFAULT_KEEP_ALIVE}).encode("utf-8")
    request = urllib.request.Request(
        f"http://127.0.0.1:{port}/api/generate",
        data=payload,
        headers={"Content-Type": "application/json"},
    )
    try:
        with urllib.request.urlopen(request, timeout=timeout) as response:
            response.read()
    except urllib.error.HTTPError as error:
        body = error.read().decode("utf-8", "replace")[:300]
        raise SystemExit(f"Warm-up failed ({error.code}): {body}")
    except OSError as error:
        raise SystemExit(f"Warm-up failed: {error}")
    print(f"{model} loaded in {time.monotonic() - started:.0f}s.", flush=True)


def stop_process(process: subprocess.Popen | None) -> None:
    if process is None or process.poll() is not None:
        return
    try:
        os.killpg(process.pid, signal.SIGTERM)
    except (OSError, ProcessLookupError):
        process.terminate()
    try:
        process.wait(timeout=5)
    except subprocess.TimeoutExpired:
        try:
            os.killpg(process.pid, signal.SIGKILL)
        except (OSError, ProcessLookupError):
            process.kill()
        process.wait()


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        prog="python -m backend.evals.colab.tunnel",
        description=__doc__.split("\n\n")[0],
    )
    parser.add_argument("--session", help="Colab session name (default: COWRITER_COLAB_SESSION or cowriter-ollama)")
    parser.add_argument("--port", type=int, default=DEFAULT_PORT, help=f"local loopback port (default: {DEFAULT_PORT})")
    parser.add_argument("--identity", help="SSH key path (default: COWRITER_COLAB_SSH_KEY or ~/.ssh/id_ed25519)")
    parser.add_argument("--warm", action="append", default=[], metavar="MODEL",
                        help="load this model once the tunnel is ready (repeatable)")
    parser.add_argument("--timeout", type=float, default=90.0, help="seconds to wait for the tunnel (default: 90)")
    args = parser.parse_args(argv)

    cfg = colab_config()
    session = args.session or cfg["session"]
    ssh_key = args.identity or cfg["ssh_key"]

    cmd = build_ssh_command(session, local_port=args.port, ssh_key=ssh_key)
    print(f"Opening SSH tunnel to Colab session {session!r} on http://127.0.0.1:{args.port}...", flush=True)
    process = subprocess.Popen(cmd, start_new_session=True)

    def handle_signal(signum, _frame):
        stop_process(process)
        raise SystemExit(0)

    signal.signal(signal.SIGTERM, handle_signal)
    try:
        version = wait_for_ollama(args.port, process, timeout=args.timeout)
        print(f"Connected to Colab Ollama {version} via http://127.0.0.1:{args.port}.", flush=True)
        for model in args.warm:
            warm(args.port, model)
        print(f"Tunneling http://127.0.0.1:{args.port} -> Colab session {session!r}  (Ctrl+C to stop)", flush=True)
        return process.wait()
    except KeyboardInterrupt:
        return 0
    except RuntimeError as error:
        print(str(error), file=sys.stderr, flush=True)
        return 1
    finally:
        stop_process(process)


if __name__ == "__main__":
    raise SystemExit(main())
