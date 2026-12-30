# BamboUI Documentation Registry & Quick Reference

Local, offline BM25 documentation registry for **BamboUI** (`Scrakk-Team/bamboui`,
version `0.0.1`), built so parallel swarm agents can look up real headers,
components, examples, and CMake rules without guessing APIs.

- **Upstream:** `https://github.com/Scrakk-Team/bamboui.git`
- **Pinned commit:** `ed4e36505c735b7d640155195ebb3940209cd64a`
- **Local source clone (if present):** `vendor/bamboui/` (ignored by git)
- **Tracked corpus:** `docs/bamboui/corpus.jsonl` + `docs/bamboui/manifest.json`
- **Local search index:** `docs/bamboui/index.db` (SQLite FTS5, gitignored, auto-rebuilt on first query)

## Querying the Registry

Zero extra dependencies (Python 3 stdlib + SQLite FTS5):

```bash
# Full-text BM25 search across docs, headers, components, examples, and build files
python3 docs/bamboui/query.py search "resize divider"
python3 docs/bamboui/query.py search "bamboo::field" --category headers
python3 docs/bamboui/query.py search "scroll virtualized" --top 5 --full

# Fetch a full chunk by ID or match a file path
python3 docs/bamboui/query.py get doc-1234abcd56
python3 docs/bamboui/query.py get include/bamboo/ui/element.hpp

# List indexed files or inspect pinned SHA & counts
python3 docs/bamboui/query.py list --category components
python3 docs/bamboui/query.py stats
```

To pull a local `vendor/bamboui` clone at the pinned SHA and rebuild the index:

```bash
./docs/bamboui/sync.sh            # uses pinned SHA in manifest.json
./docs/bamboui/sync.sh --update   # fetches latest upstream HEAD & re-indexes
```

## Build & Linking (Linux)

- Requires CMake >= 3.22, Ninja, C++20 compiler, GLFW 3, HarfBuzz, FreeType, ICU, and Dawn (all provided by this repo's `flake.nix`).
- Build BamboUI itself into `libbamboo.so` (which bundles Dawn, GLFW, HarfBuzz, the glyph atlas, and default Inter font):

  ```bash
  ./build.sh --linux
  # or:
  cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
  cmake --build build -j8
  ```

- Dawn resolution is controlled by `BAMBOO_DAWN_MODE=local|download|system` (`local` checks `third_party/dawn`, falling back to `download`).
- To link from another app after `cmake --install build --prefix <prefix>`:
  `-I<prefix>/include -L<prefix>/lib -lbamboo` (or pkg-config via `bamboo.pc`).
- Run tests: `./build.sh --linux --test` (runs `bamboo_tests`, `bamboo_code_editor_tests`, `bamboo_terminal_tests`).
- Headless verification: `Embedded::offscreen(theme, build)` renders premultiplied RGBA without owning a GLFW window.

## Core API Cheatsheet

### Umbrella Include & Entry Point

```cpp
#include <bamboo/bamboo.hpp>
using namespace bamboo;

Element view(Ui& ui) {
    return div().flex_col().gap_3().p_6()
        .child(ui.components().create("text", ui, Props{}.set("value", "Hello")));
}

int main() {
    WindowOptions options;
    options.title = "Cowriter";
    options.width = 1280;
    options.height = 800;
    // options.native_titlebar = false; // for custom titlebar component
    return App::run(options, Theme::dark(), view);
}
```

`bamboo.hpp` includes core/UI/layout/theme/signal/component plumbing — **no concrete components**. Include `<bamboo/components/<id>/<X>Api.hpp>` when you need a component's typed API and C++ callbacks.

### Watch Out: Non-Obvious Component Namespaces

| Component id | C++ namespace | Header |
| --- | --- | --- |
| `switch` | `bamboo::toggle` | `<bamboo/components/switch/...>` |
| `input` | `bamboo::field` | `<bamboo/components/input/...>` |
| `contextmenu` | `bamboo::menu` | `<bamboo/components/contextmenu/...>` |
| `markdown` | `bamboo::markdown` | `<bamboo/components/markdown/MarkdownApi.hpp>` |
| `code_editor` | `bamboo::code_editor` | `<bamboo/components/code_editor/CodeEditorApi.hpp>` |
| `text` | registry / `text()` / `bamboo::txt::api` | `<bamboo/components/text/TextApi.hpp>` |

### Fluent `Element` Primitives & Layout

- **Handles are per-frame:** Never cache `Element` values across frames.
- **Primitives:** `div()`, `row()`, `col()`, `text(s)`, `spacer()`.
- **Flex/Grid:** `flex()`, `flex_row()`, `flex_col()`, `grow(v)`, `shrink(v)` (`shrink(0)` opt-out), `basis(len)`, `wrap()`, `items_*()`, `justify_*()`, `gap(v)` / `gap_1..gap_6()`, `grid()`, `grid_cols(...)`, `grid_rows(...)`.
- **Sizing/Spacing:** `w(len)`, `h(len)`, `size(w, h)`, `size_full()`, `full_width()`, `fit_content()`, `min_w/min_h`, `max_w/max_h`, `p/px/py/pt/pr/pb/pl(v)` / `p_1..p_8()`, `m/mx/my(v)`.
- **Styling:** `bg(color)`, `bg_gradient(...)`, `opacity(v)`, `rounded(v)` / `rounded_sm/md/lg/xl/full()`, `rounded_tl/tr/br/bl(v)`, `border(w, color)`, `shadow(...)` / `shadow_sm/md/lg()`, `clip()`.
- **Text:** `text_size(v)`, `text_color(c)`, `font_weight(w)`, `font_family(name)`, `leading(v)`, `text_wrap(v)`, `ellipsis()`, `text_selectable(bool)`, `text_runs(runs)`.
- **Interaction:** `on_click`, `on_right_click`, `on_click_outside`, `on_hover_enter/leave`, `hover_style`, `on_text_change`, `on_enter`, `on_escape`, `on_wheel`, `on_layout`, `on_link`, `cursor(...)`, `key(k)`.
- **Scroll:** `scroll_enabled(bool)`, `scroll_options(ScrollOptions)`, `scroll_key(k)`, `virtualized(bool)`, `virtual_row_height(v)`.
- **Overlays & Layering:** `absolute()`, `top/right/bottom/left(v)`, `index(n)` (`kOverlayIndex = 1000` for window overlays).

### State & Retained Updates

- Store UI state in `Ui::state()` (keyed host store) or `Signal<T>`.
- Prefer retained bindings (`bind_style`, `bind_bg`, `bind_opacity`, `bind_text_color`, `bind_border_color`, `bind_text`, `bind_bounds`) so updates stay paint-only or incremental without forcing full rebuilds.
- Use `ui.components().create(id, ui, Props{}.set(...))` for manifest defaults or typed `<ns>::build(...)` when passing C++ callbacks.
- Sentinel `-1` in radii/shadows requests the theme/preset value; empty color string requests the default token.

### Known Limits (from upstream docs)

- `clip()` is parsed but not enforced; draw order is rects-then-glyphs per frame.
- No MSAA (analytic SDF anti-aliasing instead).
- Linux (GLFW X11/Wayland + Dawn/Vulkan) is the reference platform.

## Best Example Files to Reference

Look these up via `query.py get <path>` or directly in `vendor/bamboui/`:

| Pattern | Example path |
| --- | --- |
| Multi-pane resizable desktop app, sidebar, chat, overlay | `examples/discord_example/` (`main.cpp`, `view.cpp`, `channels.cpp`, `chat.cpp`, `servers.cpp`) |
| Component gallery (cards for built-in components) | `examples/text/` |
| Resizable hairline split panes | `examples/border_resize/` |
| Animations & CSS schema v2 clips | `examples/anim_gallery/` |
| Rich rendering & icons | `examples/foliorenderer/` |
| GPU effects, Canvas2D, Scene3D | `examples/gpu_showcase/` |
| Custom window / effects | `examples/effects_lab/` |
