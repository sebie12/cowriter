"""Create (or rotate) the key that the Modal Ollama server requires.

    python -m backend.evals.modal.auth            # create it if .env has none, and store it in Modal
    python -m backend.evals.modal.auth --rotate   # replace it

The key is written to .env as COWRITER_MODAL_TOKEN (read by the local proxy) and to the Modal
secret ``cowriter-ollama-auth`` (read by the server; redeploy or let the container restart to pick
up a rotated key). It never appears on a command line: Modal reads it from a private temp file.
"""

import argparse
import json
import os
import secrets
import subprocess
import sys
import tempfile
from pathlib import Path

from backend.evals.modal.proxy import ENV_FILE, TOKEN_NAME, load_env

SECRET_NAME = "cowriter-ollama-auth"
REPO_ROOT = Path(__file__).resolve().parents[3]


def save_env_value(key: str, value: str, path: Path = ENV_FILE) -> None:
    lines = path.read_text(encoding="utf-8").splitlines() if path.exists() else []
    for index, line in enumerate(lines):
        if line.strip().removeprefix("export ").split("=", 1)[0].strip() == key:
            lines[index] = f"{key}={value}"
            break
    else:
        lines.append(f"{key}={value}")
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")
    os.chmod(path, 0o600)


def store_in_modal(token: str) -> None:
    with tempfile.TemporaryDirectory() as directory:
        values = Path(directory, "secret.json")
        values.touch(mode=0o600)
        values.write_text(json.dumps({TOKEN_NAME: token}), encoding="utf-8")
        subprocess.run(["uvx", "modal", "secret", "create", SECRET_NAME, "--from-json", str(values), "--force"],
                       cwd=REPO_ROOT, check=True)


def ensure_token(rotate: bool = False) -> str:
    """The key from .env, creating it (and the Modal secret) when missing or when rotating."""
    token = None if rotate else load_env().get(TOKEN_NAME)
    if token:
        return token
    token = secrets.token_urlsafe(32)
    store_in_modal(token)
    save_env_value(TOKEN_NAME, token)
    return token


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(prog="python -m backend.evals.modal.auth", description=__doc__.split("\n\n")[0])
    parser.add_argument("--rotate", action="store_true", help="replace the existing key")
    parser.add_argument("--sync", action="store_true", help="copy the key in .env to Modal again")
    args = parser.parse_args(argv)
    if args.sync:
        token = load_env().get(TOKEN_NAME)
        if not token:
            parser.error(f"no {TOKEN_NAME} in {ENV_FILE}")
        store_in_modal(token)
    else:
        ensure_token(rotate=args.rotate)
    print(f"{TOKEN_NAME} is in {ENV_FILE} and in the Modal secret {SECRET_NAME}.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
