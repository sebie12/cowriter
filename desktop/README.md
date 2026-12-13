# Cowriter desktop (GPUI)

Cowriter's app, built on [GPUI Kit](https://gpui-kit.com) (`gpui-kit`: GPUI, gpui-base and gpui-component in one
crate). It talks to the Flask backend over the `/api` contract in `docs/frontend-backend-api.md`; the Flask server
has to be started separately (`python run.py` at the repo root starts both).

It replaced the React/Vite UI (`frontend/`) and the Tauri shell (`src-tauri/`), which were removed in phase 9 and
remain in git history. The notes below still name the TS files each module was ported from.

```bash
backend/.venv/bin/python backend/app.py                    # Flask on 127.0.0.1:5000
(cd desktop && cargo run)                                  # the app (COWRITER_API_BASE_URL overrides the server URL)
(cd desktop && cargo test --lib)                           # unit tests (API client, prefs, folder listing, theme, chat rules, math delimiters, source names and statuses)
(cd desktop && cargo clippy --all-targets)
(cd desktop && cargo fmt)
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
- `src/motion.rs`: the CSS easing curves `styles.css` uses, `pop_in`/`slide_in` for popovers and panels, and the
  system's reduce-motion setting (GNOME `enable-animations`, macOS `reduceMotion`; `COWRITER_REDUCE_MOTION=1`
  overrides it), handed to GPUI so its animations show still frames.
- `src/custom_theme.rs`: custom themes, terminal colour schemes in Ghostty's format (`background = #282a36`,
  `palette = 4=#bd93f9`) kept in `cowriter/themes/` in the system's config directory (`~/.config` on Linux,
  `~/Library/Application Support` on macOS, `%APPDATA%` on Windows), one file per theme. The app palette is derived
  from them: blends of background and foreground for surfaces, borders and text, ANSI blue for the accent, and
  the ANSI colours for statuses and proofreading issues, each checked for contrast. Unit-tested.
- `src/math.rs`: TeX math to SVG (`latex-rust`), cached, with em sizes and the baseline; drawn with `svg()`.
- `src/app.rs`: the root view and app state (projects with the server-down retry, the chat model, the open project
  and tab, the sidebar), the shortcuts from `src/actions.rs`, and zoom. `src/chat_model.rs` holds the connection and
  model choice rules, `src/providers.rs` Settings' provider rules and wording (Ollama address check, model
  folding), `src/format.rs` the path and time formatting, all unit-tested.
- `src/prepare_math.rs`: `prepareMath` from `MarkdownContent.tsx`, without regexes: `\(…\)`, `\\(…\\)`, `\[…\]` on its
  own lines and bare-TeX table cells become `$$` math; code is left alone; single `$` is never math.
- `src/conversation.rs`: the chat's rules without UI: grouping document tool calls under replies (`Conversation.tsx`),
  source cards from tool results (`SourceCards.tsx`), tool activity phrases (`toolActivity.ts`), and the statistics
  rows and number formats (`ChatStatsPanel.tsx`), all unit-tested.
- `src/sources.rs`: the Documents tab's rules without UI: citations and row headings, reading status and queue
  position, failure help, sizes and time left (`sourceFormat.ts`), and the list's filter and sort, all unit-tested.
- `src/instructions.rs`: the Instructions and Memories tabs' rules without UI: the writing settings' choices and
  hints, field limits and character counts, section summaries and tool phrases, which tools an edited section stops
  naming, and what a project's unsaved edits change and how they are saved, all unit-tested.
- `src/draft/`: the Work tab's draft without UI. `model.rs` holds it as a flat list of blocks (paragraph, heading,
  rule, or an unknown node kept as is), each with the containers it sits in (quote, lists, list item) and its text
  with mark spans; `json.rs` reads and writes the ProseMirror JSON Tiptap saves, so drafts round-trip with the web
  app. `editor.rs` is the editing state: selection, StarterKit's commands, keymap and input rules, undo grouped like
  Tiptap's history, and the review's highlights mapped through every edit and dropped once their text changes.
  `text.rs` builds the text the review reads (`extractDraftText`) and maps its UTF-16 offsets back to positions.
  All unit-tested.
- `src/views/`: the screens, each an `impl CowriterApp` block (landing, sidebar, workspace, settings, chat, documents,
  memories, instructions, project_modal, work). `views/markdown.rs` renders markdown (parsed with
  `markdown`, GFM plus `$$` math) as GPUI elements; `views/chat.rs` is the Chat tab, whose reply streams in on a
  background thread that queues events for the UI to apply every frame. `views/documents.rs` is the Documents tab;
  its list is loaded for the open project whatever the tab, so the sidebar and chat's source cards can use it.
  `views/instructions.rs` keeps each project's unsaved edits outside the fields (`InstructionsState::drafts`), so
  they survive switching tabs and projects, mark the sidebar tab, and make closing the window ask first; it also
  draws the app's confirm dialogs, and its writing context fields serve both that tab and the New project dialog
  (`views/project_modal.rs`: title, project folder, "Fill with AI" from the folder's essay and/or a description,
  writing context; its error and buttons stay below the scrolling form). `views/controls.rs` holds the controls the
  tabs share. `views/work/` is the Work tab: `editor.rs` draws the draft with a custom element per text block
  (shaped `WrappedLine`s, selection, caret, highlights) and takes typing through GPUI's input handler, so IME works;
  `mod.rs` holds the toolbar, model menu, review and feedback panel, and saves the draft 800 ms after the last edit,
  and right away on leaving the project or closing the window.
- `src/ui/`: shared pieces (icons, status glyphs, tooltips, shortcut chips, the custom window frame, and
  keyboard focus: `FocusRing::focus_ring` makes a clickable element a Tab stop with a ring shown on keyboard
  focus, and `step_focus` moves between the items of a menu or the start screen's project list). Sizes are
  written in CSS pixels through `ui::r`, which turns them into rems: zoom changes the window's rem size, so the
  whole UI scales.

## Port status

| Phase | Scope | State |
|---|---|---|
| 0 | Crate, theme, assets, window frame, API client, prefs, math spike | done |
| 1 | Landing, sidebar, workspace tabs, shortcuts, zoom, server-down retry | done |
| 2 | Settings and provider connections (API key, OAuth, Ollama) | done |
| 3 | Chat: streaming, markdown and math, sources, stats | done |
| 4 | Documents: list, upload, preview, semantic search | done |
| 5 | Memories and Instructions | done |
| 6 | New project modal and autofill, locate folder | done |
| 7 | Work tab: rich-text draft editor and proofreading | done |
| 8 | Motion, quill animation, light theme and keyboard polish; Appearance settings and custom themes | done |
| 9 | Remove `frontend/` and `src-tauri/` | done |

## Decisions

- **GPUI Kit, not separate `gpui` + `gpui-component` crates.** `gpui-component` 0.13 is published as part of GPUI Kit,
  which pins a matching GPUI and re-exports it. It also brings AccessKit support, so screen readers get roles and
  names: the main accessibility gap feared for a GPUI port.
- **Math: `latex-rust` (spike, 2026-12-13).** It is a pure-Rust TeX-math layout engine with STIX Two Math and SVG
  output, and one required dependency (`skrifa`). On the 61 display formulas extracted from the project's sources it
  rendered 60, at about 0.4 ms each. The one failure was an OCR artifact, `\operatorname*{m i n}`, which will show as
  TeX source the way KaTeX's `throwOnError: false` does. The SVG output is correctly bounded; the crate's own PNG
  backend clips tall formulas, so it isn't used. Formulas are drawn with GPUI's `svg()`, the way icons are: it
  rasterizes the SVG at its exact size on screen (at twice the device pixels, then halved) as a mask tinted with
  the text color, so formulas stay sharp at any zoom and scale and are rendered once whatever the theme. They were
  first drawn with `img()` from a fixed 64 px-per-em raster, which the GPU scaled down about 4× without filtering,
  breaking thin strokes. This replaces the planned typst + mitex pipeline, which would pull in a document compiler to typeset
  formulas. `src/math.rs` renders and caches formulas with their baseline for inline alignment.
- **Shortcuts use `ctrl-`/`cmd-` chosen at compile time.** GPUI's `secondary-` modifier only parses when the
  keymap is loaded with an OS, which `KeyBinding::new` doesn't pass. Zoom binds both `=` and `+` so it works on
  layouts where `+` has its own key.
- **HTTP: `ureq`, blocking and without TLS.** The client only talks to the loopback Flask server, and GPUI already
  has a background executor, so there is no async runtime and no TLS stack.
- **Markdown: `markdown` (markdown-rs), rendered from its syntax tree.** It parses GFM and `$$` math (with
  `math_text_single_dollar` off) into an mdast that maps one to one onto GPUI elements. A paragraph without math is
  one `StyledText` with a run per mark (inline code switches the font); with inline math, words and formulas wrap
  as separate pieces on a shared baseline, since GPUI text can't hold images. Tables are a GPUI grid with equal
  columns, not the browser's auto-sized ones. Parsed trees and math images are cached by source.
- **The draft editor is written here, not taken from GPUI Kit.** Kit's text input is plain text. The draft keeps
  ProseMirror's document shape but stores it flat, a block per textblock with its container path, which makes
  positions, line layout and the review's offsets simple. Undo keeps whole-document snapshots (drafts are short),
  grouped by 500 ms the way Tiptap's history is.
- **Appearance is a native-app setting.** The web app only follows the system; Settings → Appearance adds
  light, dark, the system's, and custom themes from terminal colour schemes. `COWRITER_APPEARANCE=light|dark`
  overrides the choice, for checking both themes.
- **Focus rings are inset.** GPUI paints an outer box shadow under the whole element, which fills transparent
  buttons, so the 2 px focus ring sits just inside the edge rather than 2 px outside it like the CSS outline.
- **Chat scrolling follows content, not every frame.** Pinning to the end on each render undid wheel scrolling
  (one notch is less than the 96 px "near the end" margin), so the chat scrolls along only when the conversation
  grows, as the web app does.
- **Dropdowns are menus, not native selects.** GPUI has no select element, so sort, language and the embedding
  model open a menu anchored to a button. Uploads use the system file picker (`prompt_for_paths`) and GPUI's
  `ExternalPaths` drops; files are read and sent one at a time on the background executor.
- **Closing asks about unsaved instructions both ways.** The title bar's close button and a close request from the
  window manager (`on_window_should_close`) open the same confirm. Fonts are matched by exact family name, so code
  and raw prompt text use the kit's resolved monospace family (`theme::mono_font`), not the CSS name `monospace`.
