# Cowriter

Cowriter is a desktop app for AI-assisted research and writing. You write a draft, add the papers and documents you are working from, and ask the AI about them: it answers from your sources and shows the passages it used, and it proofreads the draft. With [Ollama](https://ollama.com) everything runs on your own computer; OpenAI and Google Gemini can be connected as cloud services.

![The Work tab: a draft with proofreading feedback](docs/screenshots/work.png)

## What it does

- **Work:** a rich-text editor for the draft, saved as you type. **Review draft** proofreads it for spelling, grammar and style, and flags claims that are false, unsupported, or contradict your essay. Each issue is highlighted in the text, with a suggestion you can apply or dismiss.
- **Documents:** add PDFs, Word files and LaTeX sources. Each is read in the background: text from the PDF's text layer, and tables, formulas and scanned pages through a local OCR model. Sources are listed by citation ("Flores et al. (2021)") and open in a preview with their pages, a search, and editable details. Search by meaning can be switched on with an embedding model.
- **Chat:** ask about your sources and your draft. Replies render markdown, tables and TeX math. The passages the AI read fold under each reply as source cards that open the cited page. A statistics panel shows the tokens and tools each model used.
- **Memories and Instructions:** facts the AI saved about the project, and the project's writing context (audience, tone, citation style…) and prompt sections. Projects can be linked to a folder, so the AI can read your essay.
- **Appearance:** light, dark or the system's theme, or a custom theme from any terminal colour scheme in Ghostty's format.

| Chat with source cards | Documents and source preview |
|---|---|
| ![Chat](docs/screenshots/chat.png) | ![Documents](docs/screenshots/documents.png) |
| **Start screen** | **Settings: choosing the AI model** |
| ![Start screen](docs/screenshots/start.png) | ![Settings](docs/screenshots/settings.png) |

![The Work tab in the light theme](docs/screenshots/work-light.png)

## Status

Cowriter's interface is a native app written in Rust with [GPUI](https://gpui-kit.com). It replaced an earlier React and Tauri interface, screen by screen, and now has all of its features (see [`desktop/README.md`](desktop/README.md) for the phases and design decisions). The React and Tauri code has been removed and remains in git history.

Still to come:

- Packaged installers. For now the app is built from source.
- Reading the "reduce motion" setting on Windows. Linux (GNOME) and macOS are covered, and `COWRITER_REDUCE_MOTION=1` works everywhere.
- Screen-reader support is limited to what GPUI's accessibility layer provides. Keyboard navigation works throughout.

## How it is built

- `desktop/`: the app (Rust, GPUI Kit). It talks to the backend over HTTP on `127.0.0.1` and never calls an AI provider itself.
- `backend/`: a Flask API that owns the AI providers (Ollama, OpenAI, Google Gemini), the chat and its tools, document reading and search, and the SQLite database. Credentials are kept in the system keyring.
- `docs/frontend-backend-api.md`: the API contract between them.

## Requirements

- Python 3.10+
- Rust, via [rustup](https://rustup.rs). `desktop/rust-toolchain.toml` pins the version, and rustup installs it on first build.
- On Linux: Vulkan drivers and the Wayland or X11, xkbcommon, fontconfig and freetype development packages (on Debian/Ubuntu: `libvulkan1 libwayland-dev libxkbcommon-x11-dev libxcb1-dev libfontconfig-dev libfreetype-dev`).
- [Ollama](https://ollama.com), for local models. Optional if you only use cloud providers.

## Setup

```bash
python -m venv backend/.venv
backend/.venv/bin/pip install -r backend/requirements.txt
backend/.venv/bin/flask --app backend.app db upgrade      # create or update the database

# Local models (optional)
ollama pull gemma4:e2b                                    # a small chat model that can use tools
ollama pull hf.co/PaddlePaddle/PaddleOCR-VL-1.5-GGUF      # OCR for tables, formulas and scans in PDFs (needs a GPU)
ollama pull qwen3-embedding:0.6b                          # search by meaning
```

On Windows, use `backend\.venv\Scripts\python` and `backend\.venv\Scripts\pip` instead.

## Run

```bash
python run.py
```

This starts the backend and the app (a release build, compiled the first time) together; closing the window stops both. To run them separately, for development:

```bash
backend/.venv/bin/python backend/app.py                # Flask on 127.0.0.1:5000
cargo run --manifest-path desktop/Cargo.toml           # the app
```

Then choose where the AI runs in Settings (`Ctrl/Cmd+,`): Ollama on this computer, or connect a cloud provider.

### Configuration

| Variable | Default | What it does |
|---|---|---|
| `COWRITER_API_BASE_URL` | `http://127.0.0.1:5000` | The backend the app talks to |
| `COWRITER_DATABASE_URI` | `instance/database.db` | The SQLite database |
| `COWRITER_DOCUMENTS_DIR` | `instance/documents` | Where uploaded documents are stored |
| `COWRITER_OCR_MODEL` | PaddleOCR-VL | The Ollama model used for OCR |
| `COWRITER_APPEARANCE` | | `light` or `dark`, overriding the Appearance setting |
| `COWRITER_REDUCE_MOTION` | the system's | `1` turns animations off |

For Google Gemini through OAuth, register a Google OAuth web client with the redirect URI `http://127.0.0.1:5000/api/providers/google_gemini/oauth/callback`, and set `GOOGLE_OAUTH_CLIENT_ID`, `GOOGLE_OAUTH_CLIENT_SECRET`, `GOOGLE_CLOUD_PROJECT` and optionally `GOOGLE_CLOUD_LOCATION` (default `us-central1`) in the backend's environment.

Custom themes go in `cowriter/themes/` in the system's config directory (`~/.config` on Linux, `~/Library/Application Support` on macOS, `%APPDATA%` on Windows), or use **Add theme file…** in Settings → Appearance.

## Development

```bash
backend/.venv/bin/python -m unittest discover -s backend/tests      # backend tests (run from the repo root)
cargo test --manifest-path desktop/Cargo.toml --lib                 # app unit tests
cargo clippy --manifest-path desktop/Cargo.toml --all-targets       # lint, kept warning-free
cargo fmt --manifest-path desktop/Cargo.toml

# After changing a database model: generate a migration, review it, apply it
backend/.venv/bin/flask --app backend.app db migrate -m "describe the change"
backend/.venv/bin/flask --app backend.app db upgrade
```

`backend/evals/` holds the evaluation tooling for comparing models on proofreading, chat and document search; `CLAUDE.md` lists its commands.

## Credits

The interface design is adapted from the MIT-licensed DeepSeek Harness UI. The app is built on GPUI Kit (Apache 2.0) and bundles the SN Pro, Atkinson Hyperlegible and Miniver fonts (SIL Open Font License). See [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md).
