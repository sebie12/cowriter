# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

Cowriter is a desktop app for AI-assisted research and writing: React/Vite UI (`frontend/`), Tauri v2 shell (`src-tauri/`), and a Flask backend (`backend/`) that owns LLM providers, persistence, and MCP tool orchestration. A native GPUI app (`desktop/`, see `desktop/README.md` for its phases and decisions) is replacing `frontend/` and `src-tauri/` screen by screen; until it matches them, both UIs stay working against the same backend.

## Development rules

### Git workflow
- `dev` is the integration branch and runs alongside `main`. Never commit to or merge into `main` directly. Merges and pull requests to `main` are handled by the user.
- Every change gets its own branch created from `dev` (e.g. `feat/...`, `fix/...`, `refactor/...`), scoped to that one piece of work.
- When the work is done, merge the branch into `dev`.
- Commit messages should summarize what changed overall, not just name the files touched.

### Dependencies
- Ask the user before adding any new dependency (npm, Python, or Cargo).

## Commands

Not an npm workspace — root `package.json` only wraps the Tauri CLI; React deps/scripts live in `frontend/package.json`.

```bash
# Install
npm install && npm install --prefix frontend
python -m venv backend/.venv && backend/.venv/bin/pip install -r backend/requirements.txt
ollama pull hf.co/PaddlePaddle/PaddleOCR-VL-1.5-GGUF   # OCR model for tables/formulas/scans in uploaded PDFs (needs a GPU)
ollama pull qwen3-embedding:0.6b                       # embedding model for searching documents by meaning (picked per project in the Documents tab)

# Database (SQLite via Flask-Migrate; run from repo root)
backend/.venv/bin/flask --app backend.app db upgrade
backend/.venv/bin/flask --app backend.app db migrate -m "describe the change"   # after model changes; review the generated file

# Run
backend/.venv/bin/python backend/app.py   # Flask on 127.0.0.1:5000 (Tauri does NOT start it)
npm run dev                               # Tauri desktop app; starts Vite on 127.0.0.1:5173
python run.py                             # Flask + Vite together (browser only, no Tauri window)
# On Linux, WEBKIT_DISABLE_DMABUF_RENDERER=1 npm run tauri dev may be needed

# Build / typecheck
npm run build --prefix frontend           # tsc + vite build (the only frontend check)
npm run build                             # full Tauri production build

# Native GPUI app (desktop/; pinned Rust 1.100.1 via desktop/rust-toolchain.toml)
cargo run --manifest-path desktop/Cargo.toml                        # needs Flask running; COWRITER_API_BASE_URL overrides the URL
cargo test --manifest-path desktop/Cargo.toml --lib                 # unit tests
cargo clippy --manifest-path desktop/Cargo.toml --all-targets       # lint (keep it warning-free)
cargo fmt --manifest-path desktop/Cargo.toml                        # desktop/rustfmt.toml: 120 columns

# Backend tests (unittest; run from repo root so `backend.*` imports resolve)
backend/.venv/bin/python -m unittest discover -s backend/tests
backend/.venv/bin/python -m unittest backend.tests.test_chat_route
backend/.venv/bin/python -m unittest backend.tests.test_chat_route.ChatRouteTests.test_passes_provider_independent_request_to_service
```

```bash
# Evals (backend/evals/, dev tooling only; not registered in app.py)
backend/.venv/bin/python -m backend.evals.prepare_projects   # eval-sample-projects/{Latex/*.tar.gz,PDF/<lang>-*.pdf} -> projects/ + text/ (gitignored)
backend/.venv/bin/python -m backend.evals.datasets check     # validate data/generated/*.jsonl (quotes/evidence must be verbatim)
backend/.venv/bin/python -m backend.evals.validator          # review UI on 127.0.0.1:5050; verdicts go to data/validations/
backend/.venv/bin/python -m backend.evals.runner connections [--models ID]
backend/.venv/bin/python -m backend.evals.runner run --connection ID --model NAME [--dataset D] [--language pt] [--limit N] [--validated-only] [--judge-connection ID --judge-model NAME] [--run-dir DIR]
backend/.venv/bin/python -m backend.evals.runner report RUN_DIR [RUN_DIR ...]   # compare runs side by side
backend/.venv/bin/python -m backend.evals.runner retrieval [--extraction layout-ocr|text-layer] [--scope pooled|project] [--language pt] [--embed-model qwen3-embedding:0.6b ...]   # document search only, no chat model
backend/.venv/bin/python -m backend.evals.runner bench (--connection ID | --ollama-url URL) --model A --model B [run options]   # one run per model, then a report
backend/.venv/bin/python -m backend.evals.dashboard         # benchmark UI on 127.0.0.1:5051: pick models, local, Modal or Colab, queue runs, compare and export results

# Models too big for this machine: Ollama on a Modal GPU (Modal CLI via uvx, not a project dependency)
uvx modal run backend/evals/modal/ollama_app.py --models gemma4:31b,qwen3.6:27b   # pull into the Modal volume
uvx modal deploy backend/evals/modal/ollama_app.py                                # prints the server URL
backend/.venv/bin/python -m backend.evals.modal.auth          # once: create the server's access key (.env COWRITER_MODAL_TOKEN + Modal secret)
backend/.venv/bin/python -m backend.evals.modal.proxy [URL] --warm gemma4:31b   # key (and URL) from .env: COWRITER_MODAL_TOKEN, MODAL_OLLAMA_URL
# ...then run/bench with --ollama-url http://127.0.0.1:11435; `uvx modal app stop cowriter-ollama` when done

# Models too big for this machine: Ollama on a Google Colab GPU (google-colab-cli via `colab` on PATH or `uvx --from google-colab-cli colab`, not a project dependency)
backend/.venv/bin/python -m backend.evals.colab.runtime start                     # provision GPU (default L4) + install/start Ollama 0.40.21
backend/.venv/bin/python -m backend.evals.colab.runtime pull --models gemma4:12b  # pull models into the Colab session
backend/.venv/bin/python -m backend.evals.colab.tunnel --warm gemma4:12b          # SSH port forward 127.0.0.1:11436 -> Colab Ollama
# ...then run/bench with --ollama-url http://127.0.0.1:11436; `python -m backend.evals.colab.runtime stop` when done
```
The Modal server's public port is a gate that requires `Authorization: Bearer $COWRITER_MODAL_TOKEN` (Modal's own proxy auth tokens were rejected for this workspace), so the local proxy (`evals/modal/proxy.py`, loopback only) adds it; Cowriter's Ollama provider only accepts loopback URLs. The Modal app pins the local Ollama version and a 4096-token context (`COWRITER_OLLAMA_CONTEXT`) so results compare with local runs; GPU via `COWRITER_MODAL_GPU` (default L40S). The Colab runtime (`evals/colab/runtime.py`, `evals/colab/tunnel.py`) pins the same Ollama version and context size and forwards `127.0.0.1:11436` over `colab ssh --proxy-mode` (needs an Ed25519/ECDSA SSH key); configure via `COWRITER_COLAB_GPU` (default `L4`), `COWRITER_COLAB_SESSION` (default `cowriter-ollama`), `COWRITER_COLAB_HIGH_MEM`, `COWRITER_COLAB_DRIVE_CACHE=1` (opt-in Google Drive model cache), `COWRITER_COLAB_MODELS_DIR`, and `COWRITER_COLAB_SSH_KEY`. `--ollama-url` adds a connection to the run's DB copy only.
- Each run records a prompt version (`evals/prompt_version.py`: hashes of the proofreading, autofill and chat prompts rendered from the real templates, schemas and tool definitions) in `meta.json`, plus the texts in `prompts.json`; resuming a run whose prompts changed is refused. The dashboard's History tab groups runs by it (older runs are inferred when no prompt source changed since their commit) and diffs versions; version names live in `runs/prompt_labels.json`.
The runner copies the app DB into `backend/evals/runs/<run>/eval.db` (projects wiped, connections kept; gitignored) and imports `backend.app` against it, so it must run in its own process. Proofreading/autofill call their services; tool-loop and file-QA cases go through `POST /api/chat` with a throwaway project per example. Runs are resumable (same `--run-dir` skips finished examples and retries errors). File QA is only pass/fail-scored with a judge model. Scoring lives in `evals/scoring.py`.
- Providers report each call's tokens and timings through `llm/usage.py` (`report_usage`; the chat collects a request's calls with `collect`, a context variable, and the eval runner listens process-wide via `listen`). Ollama gives server-side input/generation/load times but leaves thinking out of its token counts, so thinking time is derived from `total_duration`; OpenAI streams request `stream_options.include_usage`.
- `python -m backend.evals.demo_project [--replace] [--no-embed]` seeds the app DB with a "Demo: sources in chat" project: four fixture papers indexed from the extraction cache and a chat whose document tool calls really ran against them, to see every source card type.
- `runner retrieval` (`evals/retrieval.py`) scores document search without a chat model: each fixture's source file is extracted like an upload (cached per method in `runs/retrieval-cache/`; the first `layout-ocr` pass OCRs ~400 PDF pages, ~25 min, and needs the OCR model in Ollama), chunked and indexed, and every answerable `file_qa` question is searched with its own wording. It reports recall@1/5/10 and MRR@10 of the evidence quotes (matched on folded word 4-grams), plus `in_text` (did the evidence survive extraction), pooled over all fixtures and per document, sliced by language, source type and `tags` (`table`, `cross-language`: English questions about pt/es papers). Rankers: `bm25`, and with `--embed-model` (Ollama models, vectors cached in `runs/retrieval-cache/embeddings/`) `semantic` and `hybrid` (reciprocal rank fusion).
Validated answers override generated ones in `datasets.load_dataset`, rejected examples are dropped, and unvalidated ones are still used.

No linter, formatter, frontend tests, or CI are configured for `frontend/` or `backend/` — don't invent commands (`desktop/` has the cargo commands above). `test_migrations.py` runs `flask db upgrade` + `db check` against a temp DB, so it fails if models and migrations drift.

## Runtime gotchas

- Vite uses `strictPort: true` on 5173; a busy port fails startup.
- `src-tauri/tauri.conf.json` runs commands from repo root, so its npm prefixes are `frontend`, not `../frontend`.
- Frontend API base defaults to `http://127.0.0.1:5000`; override with `VITE_API_BASE_URL`. Backend secrets (e.g. `GOOGLE_OAUTH_CLIENT_ID/SECRET`, `GOOGLE_CLOUD_PROJECT`) must never go in `VITE_*` vars.
- DB path defaults to `<repo>/instance/database.db`; override with `COWRITER_DATABASE_URI`. Extra CORS origins via `COWRITER_ALLOWED_ORIGINS`.
- SQLite foreign keys are enforced (`PRAGMA foreign_keys=ON` in `database/extensions.py`, for every connection, tests included): `ON DELETE CASCADE` works, and test rows must point at rows that exist (e.g. a real `ProviderConnection` for `Project.embedding_connection_id`).
- All backend imports use the `backend.` package prefix; `app.py` and `mcp_server.py` patch `sys.path` so they also work as scripts. All routes are under `/api`.
- `npm run dev` is long-running; `Running target/debug/cowriter` means launch succeeded.

## Architecture

### Frontend
- `main.tsx` injects a `CowriterApi` instance into `App` (`App.tsx` holds top-level app state). `services/backend/types.ts` defines the interface; `cowriterApi.ts` implements it, validates responses, and maps snake_case wire fields to frontend types; `http.ts` is the only module that calls `fetch` or knows the base URL. Components contain no transport code.
- The project sidebar (`components/Sidebar.tsx`, strings in `components/sidebar/sidebarText.ts`): the open project as a switcher menu (recent projects, all projects, new project, and "Locate folder" when its folder is missing, `path_missing`), the tabs with live status (sources being read or failed, a chat reply running; App loads the documents for this), and the chat model with whether it runs locally. Tooltips (`ui/Tooltip.tsx`) also show on keyboard focus; `ui/Popover.tsx` holds the switcher and help. `Ctrl/Cmd+\` toggles the sidebar, `Ctrl/Cmd+1…5` open tabs `Ctrl/Cmd+N` starts a new project and `Ctrl/Cmd+,` opens Settings (both also from the start screen, `components/Landing.tsx`); collapsing is remembered for wide windows and automatic below 900px (`hooks/useSidebarCollapse.ts`).
- An open project has five tabs (`Workspace.tsx`, listed in `components/projectViews.ts`): **Work** (`components/work/`: TipTap prose draft autosaved via `PUT /api/projects/:id/draft`, AI proofreading with ProseMirror decorations), **Documents** (`components/documents/`: the project's sources, uploaded via multipart `POST /api/projects/:id/documents`; drag-and-drop works because `dragDropEnabled` is off in `tauri.conf.json`. Each source is listed by its citation, e.g. "Flores et al. (2021)" (`sourceFormat.ts`: citation, status, failure help), and opens `SourcePreview.tsx`: its extracted text by page, a search inside it, editable details, and "Open original" (Flask opens the file with the system app). Deleting waits 8 s for undo in `useDocuments`. Chat source cards open the cited page here through `SourceLinksContext` (`SourceLinks.tsx`, provided by `Workspace.tsx`)), **Chat** (`components/chat/ChatTab.tsx`; replies render as markdown with GFM tables and KaTeX math in `components/MarkdownContent.tsx`, whose `prepareMath` maps the delimiters our sources use (`\(…\)`, table cells' escaped `\\(…\\)`, standalone `\[…\]`, `$$…$$`; single `$` is never math) to remark-math; tool calls aren't drawn in the conversation: while one runs, a phrase from `conversation/toolActivity.ts` (tool name → phrase, edit there) shows instead, and finished `find_in_documents`/`search_documents`/`read_document` results fold under the reply that follows them as a "Sources" strip of cards (`conversation/SourcesStrip.tsx`, `SourceCards.tsx`: table, formula, passage or reading, labelled filename and pages); a toggle opens `chat/ChatStatsPanel.tsx`, the chat's tokens per model, the tools each model used, and every tool call's details (`hooks/useConversationStats.ts`: `GET /api/projects/:id/conversation/stats` plus live `usage` events)). The chat model is chosen in Settings, in its "AI model" section (`settings/AiSettings.tsx`; sections are listed in `settings/SettingsSidebar.tsx`, so new settings get their own entry there: where it runs, a card per provider with what that means for privacy, then that provider's models; models whose capabilities leave out `tools` are folded away, since chat and proofreading need tools), not in the composer, **Memories** (`components/memories/`: the model's per-project memories), and **Instructions** (`components/instructions/`: title, writing context, and, under "Advanced settings", the project's chat prompt sections via `PUT /api/projects/:id`. Unsaved edits live in `instructionDrafts.ts`, outside the tab, so they survive switching tabs and projects, show as a dot on the sidebar's Instructions tab, and closing the window asks first. Fields have no `maxLength`: `ui/CharacterCount.tsx` shows the count near the limit and going over blocks saving; limits mirror the backend in `projects/projectLimits.ts`. Saving an override that no longer names a tool its default names asks first (`toolPhrases.ts`). "Copy from another project" puts another project's writing settings and chat sections (not its title) into the unsaved edits, and "Restore all defaults" resets every custom section there, after a confirm. Each section shows a plain summary of its default (`sectionSummaries.ts`, keep in step with `CHAT_PROMPT_SECTIONS` in `backend/prompts/System.py`) and its raw text behind "Edit raw text").
- Local project files (listing; the Rust side also still exposes LaTeX read/write, currently unused by the UI) do **not** go through Flask: `services/projectFilesystem.ts` calls Rust `#[tauri::command]`s in `src-tauri/src/main.rs`, and only works inside the Tauri runtime.
- UI frame is adapted from the MIT-licensed DeepSeek Harness UI (presentation only, no Harness runtime) — see `THIRD_PARTY_NOTICES.md`.
- `docs/frontend-backend-api.md` documents the API contract.

### Backend
- `app.py` wires Flask, SQLAlchemy, Flask-Migrate, Flask-Admin, registers blueprints from `blueprints/`, and builds a single `ChatService` stored in `app.extensions["chat_service"]` with injected lookups (connection, project, conversation resolver, tool-call service). Route tests swap in fakes via that extension key rather than using the real DB.
- Layers: `blueprints/` (HTTP parsing/validation, persistence ownership) → `services/` (chat, conversation, project, tool-call logic) → `database/models.py`. `database/catalog.py` seeds the provider catalog on startup.
- `llm/contracts.py` defines the provider-agnostic `ChatRequest`, `LLMProvider` protocol (`chat`, `stream_chat`, `complete_chat` with tools, `list_models`), `ToolDefinition`, `ModelTurn`, and `LLMError` (carries an HTTP status).
- Providers live in `auth/providers/` (`Openai.py`, `Ollama.py`, `Gemini.py`); each file has an `*Provider` (LLM calls) and an `*Connector` (connection/auth validation). Credentials are stored in the OS keyring via `auth/credentials.CredentialStore`; Google OAuth flow is in `auth/oauth.py`.
- **Chat flow** (`POST /api/chat` → `ChatService.stream_chat`): resolves provider + connection + keyring credentials. If the request has a project, it runs a non-streamed tool loop with in-process `LocalTool`s (`update_project_settings` from `services/project_settings.py`, which edits the title and writing settings in the DB), plus, when the project has a filesystem `path`, the MCP tools from `backend/mcp_server.py` spawned over stdio (`MCPClient`, `COWRITER_PROJECT_PATH` env). The loop (`complete_chat`, max `MAX_TOOL_ROUNDS = 5`) persists each call as a `ToolCall` row (pending → running → completed/failed) on the project's conversation. Otherwise it streams directly from the provider. Async MCP work is bridged to Flask's sync generator via a private event loop.
- The chat route (`blueprints/chat.py`) saves the user message and each finished assistant segment through `ChatHistoryService` (`app.extensions["chat_history"]`; route tests run without it). In the tool loop, `ChatService` builds the model's history from that saved chat (`history_loader` → `ChatHistoryService.timeline`, formatted by `ChatService.history_messages`) rather than the client's text-only `history`, so earlier tool calls stay visible to the model; small models stop calling tools without them. `DELETE /api/projects/:id/conversation` clears a project's chat, deleting its messages and tool calls.
- Response is NDJSON (`application/x-ndjson`): `assistant_start` / `assistant_delta` / `assistant_end`, `tool_call` (serialized record, with the `provider`/`model` that asked for it), `usage` (one per provider call; `ChatService._with_usage` emits it from `llm/usage.collect`, and the chat route saves it as a `ModelCall` row), then `done` or `error`. The sync bridge (`_iterate_async_events`) produces each tool loop event only when Flask asks for it: provider calls block the event loop, so running ahead held every event back until the loop ended.
- **Proofreading** (`POST /api/projects/:id/proofread` → `services/proofread_service.py`) reuses `ChatService.resolve_provider` and the MCP tools (without persisting ToolCall rows), and puts the project's main essay (`services/essay_context.py`: a LaTeX file, or a `.docx`/`.pdf` when the project has no `.tex`) in the user message so the draft is checked for contradictions with it. The model returns JSON quotes, and the backend computes the offsets. **Documents** (`/api/projects/:id/documents` → `services/document_store.py`) stores uploads under `instance/documents/<project_id>/<uuid><ext>` (override with `COWRITER_DOCUMENTS_DIR`) with their extracted text beside them as `<uuid>.extracted.md`, dedupes by SHA-256 per project, and is capped at 50 MB by `MAX_CONTENT_LENGTH`. Title, authors, year and language are read from the file at indexing time without a model (`documents/metadata.py`); `details_source` turns `user` once edited in the Documents tab, and re-indexing keeps them. **New-project autofill** (`POST /api/projects/suggest-settings` → `services/project_suggestions.py`) asks the model for a title and the five writing settings from the chosen folder's essay and/or a user brief, never additional instructions, and saves nothing. These services live in `app.extensions` (`proofread_service`, `document_store`, `project_suggestions`), so tests can swap in fakes.
- **Document indexing** (`backend/documents/`, `app.extensions["document_indexer"]`): after upload a background thread extracts each document's text, chunks it (`DocumentChunk`; display `$$…$$` formulas are never cut, in chunks or in search snippets) and marks it `ready`; unfinished documents are re-queued at startup (only in the reloader's serving process). PDFs: PP-DocLayoutV3 finds page regions on the CPU in a separate process (`layout_worker.py`, so Paddle never loads into Flask); text regions use the PDF text layer (pypdfium2), and only tables, display formulas and scanned regions go to PaddleOCR-VL in the user's local Ollama (`COWRITER_OCR_MODEL`), about 3–4 s/page. Without the layout worker or OCR model it falls back to the text layer and records it in `Document.extraction`. Chat searches with `LocalTool`s from `services/document_tools.py` (`list_documents`, `find_in_documents`: BM25 in `documents/search.py`, `read_document`: budgeted like `read_file`); they and the "sources" prompt section are only offered when the project has documents (`LocalTool.available`). `search_documents` (semantic, `documents/embeddings.py`) and the "semantic_search" section are only offered when the project also has an embedding model (`Project.embedding_connection_id`/`embedding_model`, set in the Documents tab via `PUT /api/projects/:id/documents/embedding`); a worker thread (`app.extensions["embedding_indexer"]`) embeds chunks into `ChunkEmbedding` through the provider's `embed` (Ollama, OpenAI; providers implement the `EmbeddingProvider` protocol), and search is an exact numpy cosine scan. Paddle imports `setuptools` at runtime without declaring it, so it is in `requirements.txt`. The layout model is downloaded (~130 MB) to `~/.paddlex` the first time it runs.
- MCP tools (`tools/files.py`: read-only `read_file`, `list_files`) are sandboxed to the project root — reject absolute paths and anything resolving outside it.
- `read_file` converts `.tex` and `.docx` files to plain prose with pypandoc (`pypandoc_binary` bundles pandoc), extracts `.pdf` text layers with pypdf (scanned or encrypted PDFs are a tool error), and paginates (`offset`/`next_offset`). The tool loops set its `max_chars` from the model's context window (`provider.context_window`, chars ≈ tokens × 4) via `ChatService.budget_tool_arguments`; the model never sees or controls `max_chars`.

## Provider integration boundary

- Provider objects under `backend/auth/providers/` only talk to and validate external provider APIs. They must not import DB models, query/mutate the DB, use sessions, or persist credentials.
- Flask API routes own all provider-connection persistence (DB records and keyring storage). Providers return normalized connection info for the route to persist.

## Scope limits

Keep AI/provider calls behind the Flask boundary, never from React. Don't add Anthropic, LangChain, LangGraph, RAG, or embeddings integrations unless explicitly requested.
