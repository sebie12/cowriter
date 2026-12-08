# Cowriter frontend backend API

## Scope

The active Cowriter frontend is a standalone React/Vite application. It does not boot the DeepSeek Harness client module system and does not import Cordis, generated RPC clients, Harness session objects, or Harness runtime packages.

The runtime path is:

```text
React components
  -> CowriterApi interface
  -> HTTP Cowriter API adapter
  -> existing Flask backend
```

`frontend/src/services/backend/types.ts` is the UI-facing interface. `frontend/src/services/backend/cowriterApi.ts` implements it, validates backend responses, and translates snake_case wire fields into frontend types. `frontend/src/services/backend/http.ts` is the only module that knows the API base URL or calls `fetch`.

The visible application frame is a standalone Cowriter adaptation of the MIT-licensed DeepSeek Harness presentation layer. It ports the frame/sidebar geometry, workspace session rows, conversation skeleton and message layout, empty-session hero, composer, hierarchical model selector, settings shell, icons, and theme tokens from the Harness `ui-layout`, `ui-sidebar`, `ui-workspace`, `ui-conversation`, `ui-model-selection`, `ui-settings-general`, `ui-primitives`, and `ui-theme` packages. The port retains Cowriter's logo, SN Pro interface font, and Atkinson Hyperlegible conversation font. Harness Cordis services, slots, stores, RPC types, sessions, tools, and coding-agent controls are not part of the port.

The default base URL is `http://127.0.0.1:5000`. `VITE_API_BASE_URL` overrides it.

## Required API

These are the backend routes called by the retained frontend. All application routes use the `/api` prefix.

Project selection records its last-opened time with `POST /api/projects/:projectId/open` (no request body). Tool-call history is available at `GET /api/conversations/:conversationId/tool-calls`. Provider connections are created or reconnected only through `POST /api/providers/:providerId/connect`; direct `POST /api/provider-connections/` is not supported. There is one connection per provider: when connecting creates a new one (a new API key has a new fingerprint, so a new `account_id`), the provider's other connections are removed with their keyring credentials, and projects that used them for document search move to the new one. `DELETE /api/provider-connections/:connectionId` (Settings → Disconnect) removes a connection and its keyring credentials; projects that searched documents with it lose their embedding model (`ON DELETE SET NULL`). 404 when it doesn't exist.

### Stream a chat response

```text
POST /api/chat
```

Purpose: submit the latest writing prompt and stream the assistant message into the conversation.

Used by: composer, conversation stream state, Stop response action, error state.

Request:

```json
{
  "project_id": 12,
  "connection_id": 4,
  "provider": "openai",
  "model": "gpt-4.1",
  "message": "Help me tighten this introduction.",
  "system_prompt": null,
  "history": [
    { "role": "user", "content": "Earlier prompt" },
    { "role": "assistant", "content": "Earlier response" }
  ]
}
```

`project_id`, `title`, and `description` are optional. When `project_id` is set, the backend saves the chat to the project's conversation: the user message once the response starts, and each assistant segment when it ends (or, if the response errors or is stopped, whatever text it had so far). Requests rejected before streaming save nothing. In the tool loop (every request with a `project_id`), the backend ignores the client's `history` and rebuilds earlier turns from the saved conversation instead, including earlier tool calls with their results shortened to 1,200 characters; the oldest turns are dropped once the history passes half of the model's context window. When `system_prompt` is omitted, the backend builds a default chat prompt from `title` and `description`.

Response: `application/x-ndjson`. Each event is one JSON object followed by a newline. Assistant text arrives as keyed message segments; one response may contain several segments when tools are used.

```json
{"type":"assistant_start","id":"assistant-3f1c...","created_at":"2026-09-19T10:00:00Z"}
{"type":"assistant_delta","id":"assistant-3f1c...","content":"First text chunk"}
{"type":"assistant_delta","id":"assistant-3f1c...","content":" and another chunk"}
{"type":"assistant_end","id":"assistant-3f1c...","finished_at":"2026-09-19T10:00:01Z"}
{"type":"done"}
```

During tool-enabled turns, each state change of a tool call is emitted as a `tool_call` event carrying the persisted record, as it happens (the tool loop waits for each event to be sent before its next provider call). Status moves `pending` → `running` → `completed` or `failed`, and the frontend replaces the previous state by `id`. `provider` and `model` name the model that asked for the call (`null` on calls recorded before they were tracked). Tool calls are not drawn in the conversation: while one runs, the chat shows a phrase for it (`components/conversation/toolActivity.ts`), and their details are listed in the chat statistics panel. Completed `find_in_documents` and `search_documents` calls (`output_data.results[]`: `filename`, `pages`, `kind`, `text`, optional `note`) and `read_document` calls (`filename`, `page`, `content`, `truncated`) are shown as source cards, folded under the reply that follows them: each result's markdown `text` is rendered with its tables and TeX math, so these output fields are part of the contract.

```json
{"type":"tool_call","tool_call":{"id":7,"conversation_id":3,"provider_call_id":"call_abc","tool_name":"read_file","input_data":{"path":"main.tex"},"output_data":null,"status":"running","error":null,"provider":"ollama","model":"qwen3.5:4b","created_at":"2026-09-19T10:00:00Z","completed_at":null}}
```

After each provider call (every tool round, the hidden `save_memory` follow-up, or a plain streamed reply) a `usage` event reports its tokens; the chat route saves it for the project's chat statistics. Token counts are `null` when the provider doesn't report them (Gemini doesn't yet).

```json
{"type":"usage","provider":"ollama","model":"qwen3.5:4b","prompt_tokens":3756,"completion_tokens":68}
```

An error after streaming starts is:

```json
{"type":"error","error":"Provider error message"}
```

An error before streaming starts is a non-2xx JSON response:

```json
{"error":"Validation or provider error"}
```

Streaming: required, using NDJSON over the Fetch response body. SSE and WebSocket support are not required.

When the selected project has a filesystem path, the backend starts the bundled MCP server for that project, sends its `read_file` and `list_files` definitions to the model, and runs up to five tool rounds. Each tool call is persisted to the project's conversation and reported through `tool_call` events. In tool-enabled turns, model text is not streamed token by token: each model turn's text is sent as one complete `assistant_start`/`assistant_delta`/`assistant_end` segment. Paths accepted by the MCP tools are relative to the selected project root and cannot escape it. Every request with a `project_id` also gets the in-process `update_project_settings` tool, which changes the project's title and/or writing settings (only the fields it is given) and returns `{ "name", "description", "settings" }`; rejected values come back to the model as a tool error. Because of it, project chats always use the non-streamed tool loop, even without a filesystem path. When this tool call completes, the frontend applies the returned title and description to the open project. Project chats also get `save_memory` (`{ "topic", "content" }`), which saves a fact about the project, replacing the memory with the same topic (ignoring case), and returns `{ "id", "topic", "content" }`. When the client doesn't send its own `system_prompt`, the default prompt lists the project's memories that aren't hidden (newest first, up to about 4,000 characters) and tells the model to check them before using tools. Small models often write `save_memory` as plain text once they are mid-answer, so after a turn that used the project's file tools without calling `save_memory`, the backend sends one hidden follow-up message that offers only `save_memory` (the model calls it or replies `DONE`). Any `save_memory` calls arrive as `tool_call` events after `assistant_end`; the follow-up's text is never shown, and a provider error in it is ignored. `read_file` returns `.tex` and `.docx` files as plain text (converted with pandoc) and returns long files in pages (`content`, `offset`, `next_offset`, `total_chars`, `truncated`). The backend limits each page to the context the selected model has left, and if no context is left the call is recorded as `failed` without reading the file.

Required: yes.

Cancellation: the frontend aborts the HTTP request. A separate cancel endpoint is not required. Prompt provider work should stop when the backend detects client disconnect if the provider supports cancellation.

Replaces:

- Harness `session.prompt`.
- The text-output subset of Harness `session/event` streaming.
- The text-output subset of the Harness agent/session prompt pipeline.
- Harness `session.cancel` is replaced on the client by aborting this request.

### List projects

```text
GET /api/projects
```

Purpose: load the sidebar project list on startup.

Response: an array of project objects.

```json
[
  {
    "id": 12,
    "name": "Thesis",
    "description": "Use an academic tone.\nUse a formal writing style.\n...",
    "settings": {
      "tone": "Academic",
      "writing_style": "Formal",
      "academic_level": "Masters",
      "language": "English",
      "essay_type": "Argumentative",
      "additional_instructions": null
    },
    "prompt_overrides": {},
    "path": "/home/user/thesis",
    "path_missing": false,
    "conversations": [
      { "id": 3, "project_id": 12, "messages": [], "tool_calls": [], "created_at": "...", "updated_at": "..." }
    ],
    "created_at": "...",
    "updated_at": "...",
    "opened_at": "..."
  }
]
```

`settings` holds the structured writing settings and `description` is the prose prompt rendered from them; both, and `path`, may be `null`. `path_missing` is `true` when the project has a `path` but that folder no longer exists (moved or deleted outside the app). `prompt_overrides` maps chat prompt section keys to the project's replacement text (`{}` when the project uses the default prompt). The frontend merges each conversation's `messages` and `tool_calls` into its chat view, ordered by `created_at`.

### Delete a project's chat

```text
DELETE /api/projects/:id/conversation
```

Deletes the project's chat: its conversations, messages, tool calls, and recorded token use. The next chat message starts a new conversation. Response: `204`, or `404` for an unknown project.

### Chat statistics

```text
GET /api/projects/:id/conversation/stats
```

Token use per model and tool use of the project's chat, for the statistics panel (the frontend counts `usage` events on top while a reply streams, then loads this again).

```json
{
  "total_tokens": 76287, "prompt_tokens": 74548, "completion_tokens": 1739,
  "models": [
    { "provider": "ollama", "model": "nemotron-3.5-bolt", "calls": 6, "prompt_tokens": 52959, "completion_tokens": 872, "total_tokens": 53831, "tools": { "find_in_documents": 1, "read_document": 1 } }
  ],
  "tools": { "find_in_documents": 4, "read_document": 1 },
  "untracked_replies": 0
}
```

`models` is ordered by tokens; tool calls recorded before models were tracked are grouped under `"model": null`. `untracked_replies` counts replies saved before token use was recorded. Response: `200`, or `404` for an unknown project.

### Create a project

```text
POST /api/projects
```

Request: `{ "name": "Thesis", "description": { ... } | null, "path": "/abs/path" | null }`. `description` fields must use the allowed values in `SETTING_OPTIONS` (`backend/services/project_settings.py`); they are stored as `settings` and rendered into `description`. `name` is at most 200 characters and `additional_instructions` at most 1,000. `academic_level` is `Undergraduate`, `Masters`, `Doctoral` or `Other` (which leaves the level out of the prompt), and `language` is `English`, `Portuguese` or `Spanish`.

Response: `201` with the created project object. `400` on validation errors, `409` if the name or path already exists.

### Update a project

```text
PUT /api/projects/:projectId
```

Partial update. The request may hold any of `name`, `description` (a settings object like in create, or `null` to clear the settings) `prompt_overrides` (an object keyed by chat prompt section, or `null` to restore the whole default prompt) and `path` (a new folder for the project, e.g. after it was moved: it must exist and not belong to another project). `prompt_overrides` replaces the stored overrides. Sections that are blank or equal to the default are dropped, so they follow later changes to the default prompt. Each section is at most 8,000 characters. Everything is validated before anything changes. Response: `200` with the project object; `400` for validation errors or unknown fields, `404` for an unknown project, `409` if another project has the name.

### Chat prompt sections

```text
GET /api/chat/prompt-sections
```

The editable sections of the chat system prompt, in prompt order: `[{ "key", "label", "description", "default", "tools" }]`. The keys are `assistant`, `project`, `sources`, `semantic_search`, `settings` and `rules`. `tools` lists the chat tools the default text names (e.g. `find_in_documents` for `sources`), so the Instructions tab can warn when an override no longer mentions them. `sources` is only included when the project has documents, and `semantic_search` when it also has an embedding model. When a chat request has no `system_prompt`, the backend builds the prompt from the project's overrides, using the default for any section that isn't overridden. The title, writing context and memories are always inserted between the sections and can't be overridden. The `project` section is only included in project chats.

### Mark a project opened

```text
POST /api/projects/:projectId/open
```

No request body. Updates `opened_at` and returns the project, or `404`.

### Save a project draft

```text
PUT /api/projects/:projectId/draft
```

Request: `{ "draft": { "type": "doc", ... } | null }`, the TipTap/ProseMirror JSON of the Work tab draft. The frontend debounces saves (800 ms) and flushes them when the user switches projects. Project objects include the saved `draft` (or `null`).

Response: `200` with `{ "draft", "updated_at" }`. `400` if `draft` is missing or not a `doc` node, `413` if the body is larger than 2 MB, `404` for an unknown project.

### Project documents

```text
GET    /api/projects/:projectId/documents
POST   /api/projects/:projectId/documents
POST   /api/projects/:projectId/documents/:documentId/reindex
DELETE /api/projects/:projectId/documents/:documentId
PUT    /api/projects/:projectId/documents/:documentId/details
GET    /api/projects/:projectId/documents/:documentId/pages
GET    /api/projects/:projectId/documents/:documentId/search?q=
POST   /api/projects/:projectId/documents/:documentId/open
GET    /api/projects/:projectId/documents/embedding
PUT    /api/projects/:projectId/documents/embedding
```

Source files the user uploads to a project (papers, notes). After upload, a background indexer extracts each document's text and splits it into chunks that the chat model searches with the `list_documents`, `find_in_documents` and `read_document` tools, plus `search_documents` when the project has an embedding model (see "Document indexing" and "Semantic search" below).

A document is `{ "id", "project_id", "filename", "extension", "content_type", "size_bytes", "sha256", "index_status", "index_error", "extraction", "pages_done", "page_count", "indexed_at", "created_at", "title", "authors", "year", "language", "details_source" }`. `filename` is the client's file name reduced to a display base name. `extension` is lower-case and has no dot. Indexing fields:
- `index_status`: `pending` (queued), `extracting`, `ready` (searchable) or `failed`.
- `index_error`: why indexing failed, readable by the user; `null` otherwise.
- `pages_done` / `page_count`: progress while extracting, then the page count (1 for formats without pages).
- `extraction`: how the text was obtained: `layout-ocr` (PDF layout plus the OCR model for tables, formulas and scanned regions), `layout` or `text-layer` (PDF read without the OCR model; tables and formulas may be flattened), `pandoc` (Word, LaTeX) or `raw` (Markdown, text, malformed LaTeX).

- Source details: `title`, `authors` (list of names), `year` and `language` (`en`, `pt`, `es`, … or `null`). They are read from the file when it is indexed, without a model (`documents/metadata.py`): PDF info fields and the first page's heading and byline, LaTeX `\title`/`\author`/`\date`, Word `docProps/core.xml`, and the language from stopword counts. `details_source` is `file` when they were read, `user` once the user has edited them (re-indexing then leaves them alone), or `null` before reading. Ready documents without details are filled from their stored text at startup.

The client polls the list while any document is `pending` or `extracting`.

`POST` takes `multipart/form-data` with the file in the `file` field and returns `201` with the document, already queued for indexing. Allowed types are `.pdf`, `.docx`, `.tex`, `.txt` and `.md`. PDF and DOCX files must also start with their file signature (`%PDF-`, or the `PK` zip header). Errors:
- `400` for a missing or empty file, an unsupported extension, or a signature mismatch.
- `409` with `{ "error", "document" }` when the project already has a file with the same SHA-256. The upload is discarded.
- `413` when the request is larger than 50 MB (Flask `MAX_CONTENT_LENGTH`).

`POST .../reindex` queues the document's extraction again (e.g. after a failure, or after pulling the OCR model) and returns `202` with the document, now `pending`. `409` while it is `extracting`, `404` if it belongs to another project.

`DELETE` returns `204`, or `404` if the document belongs to another project. It also deletes the document's chunks and extracted text. The Documents tab waits 8 seconds before sending it so the user can undo.

`PUT .../details` takes any of `{ "title", "authors", "year", "language" }` (title up to 300 characters, up to 30 authors of up to 120, year from 1000 to next year, language a 2–3 letter code, `null` clears a field), marks the details as the user's and returns the document. `400` for invalid values.

`GET .../pages` returns the extracted text split at its pages: `{ "document_id", "pages": [{ "number", "text" }] }` (Markdown, with tables and TeX math). `409` while the document isn't `ready`.

`GET .../search?q=` searches one document with the same keyword search the chat uses: `{ "results": [ { "document_id", "filename", "pages", "kind", "offset", "text" } ], "exact" }` (`pages` is `"4"` or `"4-5"`), at most 20. `400` for an empty query, `409` while the document isn't `ready`.

`POST .../open` opens the stored file in the system's default app (`services/file_opener.py`: `xdg-open`, `open` or `os.startfile`) and returns `204`, or `409` with `{ "error" }` when it can't. Tests replace the opener through `app.extensions["file_opener"]`.

Files are stored at `<documents dir>/<project_id>/<uuid><ext>`, with the extracted Markdown text beside them as `<uuid>.extracted.md`. The documents dir defaults to `<repo>/instance/documents/` and can be overridden with `COWRITER_DOCUMENTS_DIR`. The client's file name is never used on disk. Deleting a document removes its file, and deleting a project removes its documents and its folder.

#### Document indexing

`backend/documents/`: one worker thread (`indexer.py`) takes queued documents; documents that weren't finished are queued again when the server starts.
- PDFs (`extract.py`): a layout model (PaddleOCR's PP-DocLayoutV3, on the CPU, in a separate worker process, `layout_worker.py`) finds each page's regions in reading order. Text regions take their words from the PDF's own text layer (pypdfium2). Tables, display formulas and regions without a text layer (scans) are cropped and read by PaddleOCR-VL in the user's local Ollama (`vision.py`): tables come back as Markdown tables, formulas as LaTeX. Without the layout worker each page's whole text layer is used; without the OCR model, tables and formulas keep their text-layer words.
- The OCR model is `hf.co/PaddlePaddle/PaddleOCR-VL-1.5-GGUF` (override with `COWRITER_OCR_MODEL`), served by the first Ollama connection or `http://127.0.0.1:11434`. Install it with `ollama pull hf.co/PaddlePaddle/PaddleOCR-VL-1.5-GGUF`.
- Word and LaTeX go through pandoc to Markdown (tables stay tables); Markdown and text are used as they are.
- Chunks (`chunking.py`, `DocumentChunk`): text windows of about 400 tokens with overlap, ending on paragraph or sentence boundaries; every table is its own chunk with its caption, split by rows (header repeated) when large.
- Search (`search.py`): BM25 over the project's ready chunks, folding case and accents and keeping numbers whole (`12,280` also matches `12280`); quoted text must appear verbatim. TeX math is indexed as it reads (`\(0.45 \pm 0.01\)` as `0.45 ± 0.01`). A table read by the OCR model also indexes the PDF text layer of its region (`DocumentChunk.search_text`, never shown), in case the model glued or misread words.
- Page headers, footers and margin notes are kept the first time each appears (page numbers ignored), since they often hold the journal, volume and year.

#### Semantic search

`GET .../documents/embedding` returns the project's embedding model and progress: `{ "state", "connection_id", "model", "embedded", "total", "error" }`. `state` is `off` (no model), `embedding` (vectors are being made), `ready` or `failed` (`error` says why, e.g. the model isn't installed). `embedded` of `total` counts the chunks of ready documents that have a vector. The client polls it while `embedding`.

`PUT .../documents/embedding` with `{ "connection_id", "model" }` picks the model and queues embedding; saving the same model again retries after a failure. `{ "connection_id": null }` turns semantic search off. Either way, vectors from other models are deleted. Returns the status. Errors: `400` for a bad payload or a connection whose provider can't embed (Gemini), `404` for an unknown connection or project.

`backend/documents/embeddings.py`: after a document's chunks are saved, a worker thread embeds the project's missing chunks in batches with the provider's `embed` (Ollama `/api/embed`, OpenAI embeddings), using the instructions each known model was trained with for questions and passages (`prompts_for`: Qwen3-Embedding, EmbeddingGemma, nomic, e5, …). Vectors are stored L2-normalised as float32 bytes in `chunk_embeddings`, keyed by `<connection id>:<model>`, and searched exactly with numpy (a cosine scan over the project's matrix, cached until its vectors change). Projects with a model are queued again when the server starts. `search_documents` falls back to keyword search, saying so, when the model is unreachable. The retrieval eval (`runner retrieval --embed-model`) found `qwen3-embedding:0.6b` best of the local models tried, mostly because it finds passages for questions asked in another language than the document.

### Project memories

```text
GET    /api/projects/:projectId/memories
POST   /api/projects/:projectId/memories
PUT    /api/projects/:projectId/memories/:memoryId
DELETE /api/projects/:projectId/memories/:memoryId
```

A memory is `{ "id", "project_id", "topic", "content", "hidden", "created_at", "updated_at" }`. `topic` is at most 100 characters and `content` at most 1,000. Topics are unique within a project, ignoring case. `hidden` memories are kept and listed, but they are left out of the chat model's prompt. `POST` takes `{ "topic", "content", "hidden"? }` and returns `201`. `PUT` takes any of `topic`, `content` and `hidden` and returns the updated memory. When the model saves over a hidden memory's topic, the memory stays hidden. `DELETE` returns `204`. Errors: `400` for validation, `404` when the memory belongs to another project, and `409` when the topic is already used. Clearing the chat keeps memories. Memories are deleted along with their project.

### Proofread a draft

```text
POST /api/projects/:projectId/proofread
```

Request: `{ "connection_id": 1, "provider": "ollama", "model": "qwen3:8b", "text": "<plain text of the draft>" }`.

The selected model reviews `text` using:
- the project's writing instructions
- the project's files, via the read-only MCP tools, when the project has a folder. These tool calls are not recorded in the chat history.
- the project's essay, when the project has a folder. The backend picks the `.tex` file that contains `\begin{document}` (or the largest `.tex` file), inlines its `\input`/`\include` chapters (skipping preambles and anything outside the folder), converts it to plain text with pandoc, and caps it at 24,000 characters. The essay is placed in the user message, followed by an instruction to check the draft sentence by sentence and report contradictions as `claim` issues.

The model's reply is constrained to JSON matching a schema (Ollama `format`, OpenAI JSON mode). Constraints can't be combined with tool calls, so when the project has a folder the tool rounds run unconstrained. If the last answer isn't valid JSON, one more turn without tools asks for it again under the constraint. Replies that still can't be parsed are logged as a warning on the server. The backend finds each quoted passage in `text` and computes the character offsets itself. Issues whose quote can't be found are dropped.

Response:

```json
{
  "essay_file": "main.tex",
  "essay_truncated": false,
  "topic": { "on_topic": false, "explanation": "The essay is about carbon taxes; the draft is a recipe." },
  "issues": [
    {
      "id": "issue-…",
      "type": "spelling | grammar | claim | style",
      "start": 0,
      "end": 3,
      "quote": "teh",
      "explanation": "Misspelling of “the”.",
      "suggestion": "the"
    }
  ]
}
```

`essay_file` is the project-relative essay the draft was compared with (`null` when there is no folder or no `.tex` file), and `essay_truncated` says whether it was cut. With an essay, the model also judges whether the draft is about the essay's topic at all: `topic.on_topic` is `false` only when the draft has nothing to do with it (a new angle or section of the same subject counts as on topic). The schema then asks for `topic` before `issues`. `topic` is `null` without an essay, or when the model gives no readable verdict (the review doesn't fail over it); the Feedback panel shows an "Off topic" note when it is `false`. For Ollama, the request sets `num_ctx` to fit the prompt (about 3 characters per token plus 2,048 tokens for the answer, between 4,096 and 32,768). `suggestion` is replacement text for `quote`, or `null`. Errors: `400` for validation, `413` for drafts over 60,000 characters, provider errors with their own status, and `502` when the model's reply is not valid JSON.

The frontend builds `text` by joining text blocks with a blank line (`"\n\n"`), the same way as ProseMirror `textBetween`, and maps the offsets back to editor positions. The editor is read-only while a review runs.

### Suggest a new project's settings

```text
POST /api/projects/suggest-settings
```

Used by the **Fill with AI** button in the New project dialog. Nothing is saved; the dialog shows the suggestions and the user still creates the project.

Request: `{ "connection_id": 1, "provider": "ollama", "model": "qwen3:8b", "brief": "<optional description>" | null, "path": "<chosen folder>" | null }`. At least one of `brief` (at most 1,000 characters) and `path` is needed. With a `path`, the folder's essay is found and converted the same way as for proofreading.

The model's reply is constrained to a JSON schema with `title` and the five writing settings. Additional instructions are never suggested.

Response:

```json
{
  "title": "Remote Work and Urban Housing",
  "tone": "Analytical",
  "writing_style": "Clear",
  "academic_level": "Undergraduate",
  "language": "English",
  "essay_type": "Expository",
  "essay_file": "main.tex"
}
```

A field is `null` when the model gave no valid value for it (a title over 200 characters, or a value outside the allowed options). `essay_file` is the folder-relative essay used, or `null`. Errors: `400` for validation or when neither `brief` nor `path` is given, `422` when the folder has no essay and there is no `brief`, provider errors with their own status, and `502` when nothing usable can be read from the reply.

### List supported providers

```text
GET /api/providers/
```

Purpose: populate provider settings and determine which providers support chat.

Used by: Settings ("Where it runs" cards), active connection filtering.

Request: no payload.

Response:

```json
[
  {
    "id": "openai",
    "name": "OpenAI",
    "description": "Connect to OpenAI using an API key.",
    "chat_supported": true,
    "auth_methods": ["api_key"]
  },
  {
    "id": "ollama",
    "name": "Ollama",
    "description": "Connect to an Ollama server running on this computer.",
    "chat_supported": true,
    "auth_methods": ["local"]
  }
]
```

Streaming: no.

Required: yes.

Replaces:

- Harness `llm.providers`.
- The provider-list portion of the Harness LLM adapter registry.
- The provider schema portion of Harness model settings.

### List provider connections

```text
GET /api/provider-connections/
```

Purpose: populate configured accounts/endpoints and select the connection used for chat.

Used by: provider settings, active provider selection, initial chat configuration.

Request: no payload.

Response:

```json
[
  {
    "id": 4,
    "provider": "openai",
    "auth_method": "api_key",
    "auth_method_id": 2,
    "account_id": "openai-api-key-fingerprint",
    "account_label": "OpenAI API key",
    "endpoint_url": null,
    "status": "connected",
    "expires_at": null,
    "created_at": "2026-08-26T12:00:00Z",
    "updated_at": "2026-08-26T12:00:00Z"
  }
]
```

The frontend consumes `id`, `provider`, `auth_method`, `account_label`, `endpoint_url`, `status`, `created_at`, and `updated_at`. Extra fields may be present.

Streaming: no.

Required: yes.

Replaces:

- Harness `credentials.describe` for provider connection status.
- Harness settings-backed provider configuration reads.
- The configured-route portion of Harness model selection.

### List models for a connection

```text
GET /api/provider-connections/:connectionId/models
```

Purpose: populate the chat model choice in Settings (and the proofreading model menu) for the active provider connection. Ollama leaves out embedding-only models.

Used by: workspace model selector and persisted per-connection model preference.

Request: path parameter only. `connectionId` is a positive integer returned by the connection list.

Response:

```json
{
  "connection_id": 4,
  "provider": "openai",
  "models": [
    { "id": "gpt-4.1", "name": "gpt-4.1", "capabilities": null, "parameter_size": null }
  ]
}
```

The frontend requires each model to have a non-empty string `id`. `name` is optional. `capabilities` lists what the provider says the model can do (Ollama's `/api/show`, e.g. `["completion", "tools", "vision"]`) and `parameter_size` its size (e.g. `"4.2B"`); both are `null` when the provider doesn't report them (cloud providers). The chat and proofreading hand the model tools, so a model whose capabilities leave out `tools` can't be used for them: the frontend defaults to the first model that can use tools (never just the first in the list) and marks the others "can't use tools".

Streaming: no.

Required: yes for chat. A connected provider with no returned models cannot send a message.

Replaces:

- Harness `llm.models`.
- Harness `session.models`.
- The model-list portion of the Harness model-selection service.

### List embedding models for a connection

```text
GET /api/provider-connections/:connectionId/embedding-models
```

Same response shape as the model list, with only the models that can embed text: for Ollama the installed models whose capabilities include `embedding`, for OpenAI the `*embedding*` models. `400` for providers that can't embed. Used by the Documents tab's "Search by meaning" picker.

### Connect a provider

```text
POST /api/providers/:providerId/connect
```

Purpose: configure and validate a provider connection from settings.

Used by: API-key, local-server, and OAuth connection flows.

Request:

```json
{
  "auth_method": "api_key",
  "api_key": "secret when required",
  "account_label": "Optional display label",
  "server_url": "Optional local provider URL"
}
```

Immediate success response:

```json
{
  "id": 4,
  "provider": "openai",
  "auth_method": "api_key",
  "account_label": "OpenAI API key",
  "endpoint_url": null,
  "status": "connected",
  "created_at": "2026-08-26T12:00:00Z",
  "updated_at": "2026-08-26T12:00:00Z"
}
```

OAuth-start response:

```json
{
  "provider": "gemini",
  "status": "connecting",
  "attempt_id": "opaque-attempt-id",
  "authorization_url": "https://provider.example/authorize"
}
```

Streaming: no.

Required: yes for the retained provider-configuration UI. It can be omitted only in a deployment that removes that UI and provisions all connections externally.

Replaces:

- Harness `credentials.set` for provider secrets.
- Harness settings update/mutate operations used by model-provider settings.
- Harness provider-specific onboarding writes and model discovery validation.

Security capability: secret persistence and provider API validation belong to the Flask route and provider layer. The frontend does not persist API keys.

### Poll OAuth connection status

```text
GET /api/providers/:providerId/oauth/status/:attemptId
```

Purpose: finish an OAuth provider connection after the authorization page opens.

Used by: OAuth connection panel. The frontend polls every two seconds for up to five minutes.

Request: path parameters only.

Response while pending:

```json
{
  "provider": "gemini",
  "status": "connecting"
}
```

Response after success:

```json
{
  "provider": "gemini",
  "status": "connected"
}
```

Response after failure:

```json
{
  "provider": "gemini",
  "status": "error",
  "error": "Authorization failed"
}
```

Streaming: no.

Required: optional. It is required only when a provider from `GET /api/providers/` advertises `oauth` in `auth_methods`.

Replaces:

- Harness credential-reference update events for an interactive provider authorization flow.
- Harness credential status refresh after provider onboarding.

### OAuth callback capability

```text
GET /api/providers/:providerId/oauth/callback
```

Purpose: receive the external provider redirect, exchange the authorization code, and update the attempt read by the status endpoint.

Used by: the external browser, not directly by React. Its URL is normally embedded in the authorization request initiated by the connect endpoint.

Request: provider-defined query fields, including the opaque OAuth `state` and authorization `code`.

Response: an HTML success/failure page suitable for the external browser. The connection result must also become visible through the OAuth status and provider-connection endpoints.

Streaming: no.

Required: optional. It is part of the OAuth capability only.

Replaces: the callback/credential completion portion of Harness provider onboarding.

## Client-Local Features

The following retained features do not require backend endpoints:

- Listing files inside a project directory uses Tauri commands (`frontend/src/services/projectFilesystem.ts` → `src-tauri/src/main.rs`), not Flask, and is only available in the desktop app.
- Active provider connection and per-connection model preference use `localStorage` key `cowriter.chat-preferences.v1`. The Work tab's review uses the same selection.
- Proofreading highlights, filters, Apply and Dismiss are client state. Applying a suggestion edits the draft, and any edit to a highlighted passage removes its issue.
- Message copy uses the browser clipboard API.
- Stop response uses `AbortController` on the active `/api/chat` request.
- Conversation zoom, bottom-follow, jump-to-latest, streaming status, and error/stopped presentation are client behavior.

Projects and tool calls are persisted by the backend, but chat messages are not: `/api/chat` does not append user or assistant messages to the conversation, so messages exchanged after a project is created are lost on reload. No speculative message-append endpoints were added to the frontend contract.

## Harness API Replacement Inventory

### Replaced by the Cowriter API

| Harness frontend dependency | Cowriter replacement |
| --- | --- |
| `session.prompt` | `POST /api/chat` |
| `session.cancel` | Abort the active `/api/chat` request |
| `session/event` assistant text frames | NDJSON `assistant_start`, `assistant_delta`, `assistant_end`, `tool_call`, `usage`, `done`, and `error` events |
| `session.models`, `llm.models` | `GET /api/provider-connections/:connectionId/models` |
| `llm.providers` and LLM adapter registry | `GET /api/providers/` |
| Provider route/configuration state | `GET /api/provider-connections/` |
| Provider credential/settings writes | `POST /api/providers/:providerId/connect` |
| Credential refresh during OAuth | OAuth status and callback capability |

### Replaced by ordinary React composition

| Harness mechanism | Cowriter replacement |
| --- | --- |
| `window.__DSH_BOOT__` | Static Vite entrypoint in `frontend/src/main.tsx` |
| `ClientModuleSystem` and dynamic client bundles | Normal ESM imports |
| Cordis Loader and browser plugin activation | React component tree |
| `ctx.slots.register` and slot renderer | Explicit typed component props |
| `ctx.sessions` observable object layer | React project/message state |
| Harness stream folding/session projection | One keyed assistant message updated from typed stream events |
| `ctx.connection`, API proxy, gateway, and generated RPC carrier | Injected `CowriterApi` interface |
| Harness reconnecting WebSocket streams | One Fetch request per chat response and ordinary HTTP provider reads |

## Intentionally Removed Harness Capabilities

These coding-agent or runtime-management features are not used by the Cowriter frontend and need no replacement endpoint.

### Coding execution and repository context

- Shell, bash, PowerShell, persistent terminal, subprocess, and process-tree execution.
- Filesystem write/edit, grep/glob, diff, repository file references, and native open-path behavior. The backend does provide project-scoped read-only MCP tools for reading and listing files.
- Workspace directory picking, directory listing/creation, and coding workspace roots.
- Repository instructions, skills, coding deliverables, produced files, and session file mentions.
- Sandbox, E2B, Landlock, local execution policy, and permission presets for tool execution.
- LSP and coding-specific syntax/tool result surfaces.

Original APIs removed: `host.pickDirectory`, `host.listDirectory`, `host.createDirectory`, `host.openPath`, `fileReferences.list`, `sessionReferenceResolver.candidates`, `skill.list`, and the Harness tool-call/event rendering contracts (Cowriter renders its own `tool_call` stream events).

### Agent orchestration

- Agent loop, system-prompt pipeline, plan mode, goal execution, retries, compaction internals, and max-token turn nodes.
- Subagents, addressed subagent transcripts, parent/child lineage, delegation, and interruption.
- Background jobs, workflows, workflow workers, and durable workflow-run nodes.
- User approvals, agent questions, plan review, and RPC response correlation.
- Dynamic Cordis package definition/execution and runtime self-modification.
- Agent presets and per-session agent composition.

Original APIs removed: all `subagent.*`, `goal.*`, `agentPreset.*`, `respond`, `commands.*`, and `dynamicCordisRunner.*` operations, plus approval/question/job/projection stream frames.

### Harness session and workspace management

- Host-backed session listing, searching, creation, history paging, rename, fork, queueing, steering, and archive.
- Host-backed workspace listing, creation, rename, deletion, ordering, and session ordering.
- Host session status, reconnect projections, archived-session changes, and workspace events.

Original APIs removed: `session.list`, `session.search`, `session.create`, `session.history`, `session.rename`, `session.fork`, `session.attachment`, `session.updateQueue`, all `workspace.*` operations, and all host/session WebSocket streams.

The Cowriter project sidebar remains client-local. Durable project/conversation history is therefore a known unsupported feature, not an implied backend endpoint.

### Harness settings and plugin management

- Plugin inventory and plugin-specific settings cards.
- Opening or replacing local Harness settings documents.
- Bash, Web search, agent-loop, and agent-preset settings.
- Dynamic model-provider schema editing and arbitrary model discovery drafts.
- Harness theme/locale settings synchronization events.

Original APIs removed: `settings.describe`, `settings.openDocument`, `settings.update`, `settings.replace`, `settings.mutate`, `credentials.describe`, `credentials.unset`, `llm.discoverModels`, and `pluginInventory.list`.

Cowriter retains its existing provider settings and visual branding. Provider secrets are configured only through the Cowriter provider connect route.

### Feedback and telemetry

- Per-message like/dislike records and versioned notes.
- Harness session telemetry, OpenTelemetry projection, token meter, and session statistics.
- Host description and Harness build/plugin metadata.

Original APIs removed: all `messageFeedback.*` operations and `host.describe`.

## Frontend Features Requiring Future Backend Support

The following Harness experiences were not preserved because the existing Cowriter backend does not expose the corresponding writing-oriented data:

- Durable conversation history, including message append/update (projects themselves are persisted).
- Conversation search, rename, delete, fork, and archive.
- History pagination for long conversations.
- Image or document attachments in chat messages.
- Server-provided citations, structured writing artifacts, reasoning sections, token usage, or finish reasons.
- Message feedback persistence.
- Server-side cancellation confirmation. Client cancellation is available now through request abort.

Endpoints for these features are deliberately omitted until the frontend retains a feature that calls them and the backend has a concrete data contract.

## Removed Runtime Modules

The active frontend no longer requires these Harness layers:

- `packages/client/web` boot and seed code.
- `packages/client/modules` dynamic module system.
- `packages/client/connection` and its reconnecting RPC/WebSocket carriers.
- `packages/api/gateway` and `packages/api/remotes` generated RPC services.
- `packages/client/runtime` sessions, workspaces, projections, stream folding, and stores.
- `packages/client/ui-slots` and `packages/client/ui-renderer`.
- Cordis and Cordis Loader.
- Coding feature UI packages for tools, workspace directories, commands, references, skills, subagents, jobs, goals, permissions, plans, workflows, trajectories, deliverables, and agent presets.
- Host API proxy, Web runtime glue, worker runtime, session projection cache, plugin inventory, and agent-preset registry.

`deepseek-harness/` remains source/reference material in the repository, but no file under `frontend/src` imports it. The retained frontend therefore has no runtime coupling to Harness. The upstream license notice is preserved in `THIRD_PARTY_NOTICES.md`.
