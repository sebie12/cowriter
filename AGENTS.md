# AGENTS.md

`CLAUDE.md` is the fuller guide to this repository; this is the short version.

## Repo Shape

- `desktop/` is the native app (Rust, GPUI Kit). Its HTTP client is `desktop/src/api/`; views are in `desktop/src/views/`, and the rules behind them in unit-tested modules beside them. `desktop/README.md` describes the layout and the decisions.
- `backend/` is the Flask API: LLM providers, chat streaming, MCP project tools, document indexing, and SQLite persistence. Keep AI/provider work behind this boundary instead of calling providers from the app.
- The React/Vite UI (`frontend/`) and Tauri shell (`src-tauri/`) were removed once the native app matched them; they remain in git history.

## Development Commands

- Install Python deps: `python -m venv backend/.venv` then `backend/.venv/bin/pip install -r backend/requirements.txt`.
- Apply migrations: `backend/.venv/bin/flask --app backend.app db upgrade`. After model changes: `backend/.venv/bin/flask --app backend.app db migrate -m "..."`, review the file, then upgrade.
- Start Flask: `backend/.venv/bin/python backend/app.py`. Start the app in another terminal: `cargo run --manifest-path desktop/Cargo.toml`. `python run.py` starts both.
- Backend tests (run from repo root): `backend/.venv/bin/python -m unittest discover -s backend/tests`; single module: `backend/.venv/bin/python -m unittest backend.tests.test_chat_route`.
- Desktop checks: `cargo test --manifest-path desktop/Cargo.toml --lib`, `cargo clippy --manifest-path desktop/Cargo.toml --all-targets` (warning-free), `cargo fmt --manifest-path desktop/Cargo.toml`.

## API And Runtime Gotchas

- The app's API base defaults to `http://127.0.0.1:5000`; override with `COWRITER_API_BASE_URL`.
- All backend routes use the `/api` prefix and imports use the `backend.` package prefix. The API contract is in `docs/frontend-backend-api.md`.
- `POST /api/chat` streams NDJSON events: `assistant_start` / `assistant_delta` / `assistant_end`, `tool_call`, `usage`, then `done` or `error`.
- SQLite lives at `instance/database.db` by default; override with `COWRITER_DATABASE_URI`. `test_migrations.py` fails if models and migrations drift.

## Provider Integration Boundary

- Provider objects under `backend/auth/providers/` only communicate with and validate external provider APIs. They must not import database models, query or mutate the database, use database sessions, or persist credentials.
- Flask API routes own all provider-connection persistence, including database records and credential/keyring storage.

## Current Limits

- There is no linter, formatter or CI for `backend/`; do not invent commands beyond the backend `unittest` suite and the desktop cargo commands.
- Supported providers are OpenAI, Google Gemini, and Ollama. Do not add Anthropic, LangChain, or LangGraph integrations unless explicitly requested.
