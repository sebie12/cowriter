# Cowriter desktop (GPUI)

The native replacement for the React/Vite UI (`frontend/`) and the Tauri shell (`src-tauri/`), built on
[GPUI Kit](https://gpui-kit.com) (`gpui-kit`: GPUI, gpui-base and gpui-component in one crate). It talks to the
same Flask backend over the same `/api` contract, so both UIs can run against one database while the port is under
way. The Flask server still has to be started separately.

```bash
backend/.venv/bin/python backend/app.py                    # Flask on 127.0.0.1:5000
cargo run --manifest-path desktop/Cargo.toml               # the app (COWRITER_API_BASE_URL overrides the server URL)
cargo test --manifest-path desktop/Cargo.toml --lib        # unit tests (API client, prefs, project folder listing, theme)
cargo clippy --manifest-path desktop/Cargo.toml --all-targets
cargo fmt --manifest-path desktop/Cargo.toml
```

`rust-toolchain.toml` pins Rust 1.100.1: GPUI needs a newer compiler than the machine default. rustup installs
the pinned toolchain on its own the first time. On Linux, GPUI needs Vulkan, Wayland or X11, and xkbcommon.

## Layout

- `src/api/`: the HTTP client, a port of `frontend/src/services/backend/`. `normalize.rs` mirrors the web app's
  `normalize*` functions (same lenient fallbacks, same hard failures), `client.rs` has every `CowriterApi` method
  (blocking `ureq`, run on GPUI's background executor) and the NDJSON chat stream, and `multipart.rs` builds the upload body.
- `src/prefs.rs`: the web app's localStorage keys, in `~/.config/cowriter/desktop-prefs.json`.
- `src/project_fs.rs`: the folder listing that the Tauri commands used to do.
- `src/theme.rs`: the `styles.css` tokens (dark and light, following the window appearance). The GPUI Kit component
  theme is generated from the same palette.
- `src/assets.rs`: icons converted from `components/ui/Icons.tsx` (served as `cowriter/icons/*.svg`), images, and the
  bundled fonts (SN Pro static weights, Atkinson Hyperlegible, Miniver).
- `src/math.rs`: TeX math to SVG (`latex-rust`), cached, with em sizes and the baseline.
- `src/app.rs`: the root view and app state (projects with the server-down retry, the chat model, the open project
  and tab, the sidebar), the shortcuts from `src/actions.rs`, and zoom. `src/chat_model.rs` holds the connection and
  model choice rules, `src/providers.rs` Settings' provider rules and wording (Ollama address check, model
  folding), `src/format.rs` the path and time formatting, all unit-tested.
- `src/views/`: the screens, each an `impl CowriterApp` block (landing, sidebar, workspace, settings). Tabs and dialogs not
  yet ported show a placeholder naming their phase.
- `src/ui/`: shared pieces (icons, status glyphs, tooltips, shortcut chips, the custom window frame). Sizes are
  written in CSS pixels through `ui::r`, which turns them into rems: zoom changes the window's rem size, so the
  whole UI scales.

## Port status

| Phase | Scope | State |
|---|---|---|
| 0 | Crate, theme, assets, window frame, API client, prefs, math spike | done |
| 1 | Landing, sidebar, workspace tabs, shortcuts, zoom, server-down retry | done |
| 2 | Settings and provider connections (API key, OAuth, Ollama) | done |
| 3 | Chat: streaming, markdown and math, sources, stats | next |
| 4 | Documents: list, upload, preview, semantic search | |
| 5 | Memories and Instructions | |
| 6 | New project modal and autofill, locate folder | |
| 7 | Work tab: rich-text draft editor and proofreading | |
| 8 | Motion, quill animation, light theme and keyboard polish | |
| 9 | Remove `frontend/` and `src-tauri/` (after sign-off) | |

## Decisions

- **GPUI Kit, not separate `gpui` + `gpui-component` crates.** `gpui-component` 0.13 is published as part of GPUI Kit,
  which pins a matching GPUI and re-exports it. It also brings AccessKit support, so screen readers get roles and
  names: the main accessibility gap feared for a GPUI port.
- **Math: `latex-rust` (spike, 2026-12-13).** It is a pure-Rust TeX-math layout engine with STIX Two Math and SVG
  output, and one required dependency (`skrifa`). On the 61 display formulas extracted from the project's sources it
  rendered 60, at about 0.4 ms each. The one failure was an OCR artifact, `\operatorname*{m i n}`, which will show as
  TeX source the way KaTeX's `throwOnError: false` does. The SVG output is correctly bounded; the crate's own PNG
  backend clips tall formulas, so it isn't used. Glyphs are black paths, so GPUI's `svg()` tints them with the text
  color. This replaces the planned typst + mitex pipeline, which would pull in a document compiler to typeset
  formulas. `src/math.rs` renders and caches formulas with their baseline for inline alignment.
- **Shortcuts use `ctrl-`/`cmd-` chosen at compile time.** GPUI's `secondary-` modifier only parses when the
  keymap is loaded with an OS, which `KeyBinding::new` doesn't pass. Zoom binds both `=` and `+` so it works on
  layouts where `+` has its own key.
- **HTTP: `ureq`, blocking and without TLS.** The client only talks to the loopback Flask server, and GPUI already
  has a background executor, so there is no async runtime and no TLS stack.
