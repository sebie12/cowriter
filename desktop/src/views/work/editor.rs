//! The draft editor (`WorkTab.tsx`'s TipTap editor): a GPUI entity holding
//! the `EditorState`, drawn as one text element per block. The elements
//! record their layout while painting, so clicks, arrow keys and the IME can
//! map between screen points and draft positions.

use std::ops::Range;

use gpui_kit::{
    App, Bounds, ClipboardItem, Context, CursorStyle, Element, ElementId, ElementInputHandler, Entity,
    EntityInputHandler, EventEmitter, FocusHandle, Focusable, FontStyle, FontWeight, GlobalElementId, Hsla,
    InspectorElementId, InteractiveElement, IntoElement, KeyBinding, LayoutId, MouseButton, MouseDownEvent,
    MouseMoveEvent, MouseUpEvent, ParentElement, Pixels, Point, Render, ScrollHandle, SharedString,
    StatefulInteractiveElement, StrikethroughStyle, Style, Styled, TextAlign, TextRun, UTF16Selection, UnderlineStyle,
    Window, WrappedLine, actions, div, fill, font, point, px, quad, relative, size,
};

use gpui_kit::prelude::FluentBuilder as _;

use crate::api::IssueType;
use crate::draft::model::{Block, shared_depth};
use crate::draft::{BlockKind, ContainerKind, EditorState, Marks, Pos};
use crate::theme::{PROSE_FONT, Palette, PaletteExt, RADIUS_CONTROL};
use crate::ui::{fade, r};

actions!(
    draft_editor,
    [
        Backspace,
        BackspaceWord,
        Delete,
        DeleteWord,
        Enter,
        HardBreak,
        Indent,
        Outdent,
        Left,
        Right,
        Up,
        Down,
        WordLeft,
        WordRight,
        SelectLeft,
        SelectRight,
        SelectUp,
        SelectDown,
        SelectWordLeft,
        SelectWordRight,
        LineStart,
        LineEnd,
        SelectLineStart,
        SelectLineEnd,
        DocStart,
        DocEnd,
        SelectDocStart,
        SelectDocEnd,
        PageUp,
        PageDown,
        SelectAll,
        Copy,
        Cut,
        Paste,
        Undo,
        Redo,
        Bold,
        Italic,
        Strike,
        Heading1,
        Heading2,
        Heading3,
        Paragraph,
        BulletList,
        OrderedList,
        Blockquote,
    ]
);

pub const CONTEXT: &str = "DraftEditor";

/// Tiptap's shortcuts, with Cmd on macOS and Ctrl elsewhere.
pub fn bind_keys(cx: &mut App) {
    let mac = cfg!(target_os = "macos");
    // Bindings take static keystrokes; these few are built once at startup.
    let keep = |keys: String| -> &'static str { Box::leak(keys.into_boxed_str()) };
    let m = |key: &str| keep(format!("{}-{key}", if mac { "cmd" } else { "ctrl" }));
    // Word movement is Alt on macOS, Ctrl elsewhere; line ends are Cmd-arrows on macOS.
    let w = |key: &str| keep(format!("{}-{key}", if mac { "alt" } else { "ctrl" }));
    let c = Some(CONTEXT);
    let mut bindings = vec![
        KeyBinding::new("backspace", Backspace, c),
        KeyBinding::new("shift-backspace", Backspace, c),
        KeyBinding::new(w("backspace"), BackspaceWord, c),
        KeyBinding::new("delete", Delete, c),
        KeyBinding::new(w("delete"), DeleteWord, c),
        KeyBinding::new("enter", Enter, c),
        KeyBinding::new("shift-enter", HardBreak, c),
        KeyBinding::new(m("enter"), HardBreak, c),
        KeyBinding::new("tab", Indent, c),
        KeyBinding::new("shift-tab", Outdent, c),
        KeyBinding::new("left", Left, c),
        KeyBinding::new("right", Right, c),
        KeyBinding::new("up", Up, c),
        KeyBinding::new("down", Down, c),
        KeyBinding::new(w("left"), WordLeft, c),
        KeyBinding::new(w("right"), WordRight, c),
        KeyBinding::new("shift-left", SelectLeft, c),
        KeyBinding::new("shift-right", SelectRight, c),
        KeyBinding::new("shift-up", SelectUp, c),
        KeyBinding::new("shift-down", SelectDown, c),
        KeyBinding::new(keep(format!("shift-{}", w("left"))), SelectWordLeft, c),
        KeyBinding::new(keep(format!("shift-{}", w("right"))), SelectWordRight, c),
        KeyBinding::new("home", LineStart, c),
        KeyBinding::new("end", LineEnd, c),
        KeyBinding::new("shift-home", SelectLineStart, c),
        KeyBinding::new("shift-end", SelectLineEnd, c),
        KeyBinding::new(m("home"), DocStart, c),
        KeyBinding::new(m("end"), DocEnd, c),
        KeyBinding::new(keep(format!("shift-{}", m("home"))), SelectDocStart, c),
        KeyBinding::new(keep(format!("shift-{}", m("end"))), SelectDocEnd, c),
        KeyBinding::new("pageup", PageUp, c),
        KeyBinding::new("pagedown", PageDown, c),
        KeyBinding::new(m("a"), SelectAll, c),
        KeyBinding::new(m("c"), Copy, c),
        KeyBinding::new(m("x"), Cut, c),
        KeyBinding::new(m("v"), Paste, c),
        KeyBinding::new(m("z"), Undo, c),
        KeyBinding::new(keep(format!("shift-{}", m("z"))), Redo, c),
        KeyBinding::new(m("y"), Redo, c),
        KeyBinding::new(m("b"), Bold, c),
        KeyBinding::new(m("i"), Italic, c),
        KeyBinding::new(keep(format!("shift-{}", m("s"))), Strike, c),
        KeyBinding::new(keep(format!("alt-{}", m("1"))), Heading1, c),
        KeyBinding::new(keep(format!("alt-{}", m("2"))), Heading2, c),
        KeyBinding::new(keep(format!("alt-{}", m("3"))), Heading3, c),
        KeyBinding::new(keep(format!("alt-{}", m("0"))), Paragraph, c),
        KeyBinding::new(keep(format!("shift-{}", m("8"))), BulletList, c),
        KeyBinding::new(keep(format!("shift-{}", m("7"))), OrderedList, c),
        KeyBinding::new(keep(format!("shift-{}", m("b"))), Blockquote, c),
    ];
    if mac {
        bindings.extend([
            KeyBinding::new("cmd-left", LineStart, c),
            KeyBinding::new("cmd-right", LineEnd, c),
            KeyBinding::new("shift-cmd-left", SelectLineStart, c),
            KeyBinding::new("shift-cmd-right", SelectLineEnd, c),
            KeyBinding::new("cmd-up", DocStart, c),
            KeyBinding::new("cmd-down", DocEnd, c),
        ]);
    }
    cx.bind_keys(bindings);
}

pub enum DraftEvent {
    /// The draft's text or formatting changed (save it).
    Changed,
    /// Issues were removed by edits, or one was activated.
    HighlightsChanged,
    /// A highlighted issue was clicked in the draft.
    IssueClicked(String),
    SelectionMenuChanged(Option<Point<Pixels>>),
}

/// Where a scroll should bring the draft.
#[derive(Clone, Copy, Debug)]
enum Reveal {
    /// Keep the caret in view.
    Cursor,
    /// Center this position (an issue picked in the feedback panel).
    Center(Pos),
}

/// One line of a block between hard breaks, and where its wrapped rows start.
#[derive(Clone, Debug)]
struct Segment {
    /// Byte range in the block's text.
    start: usize,
    end: usize,
    /// Distance from the block's top.
    top: Pixels,
    /// Byte offsets (in the block) where each wrapped row starts.
    rows: Vec<usize>,
}

/// What a block element laid out last frame.
struct BlockLayout {
    bounds: Bounds<Pixels>,
    line_height: Pixels,
    segments: Vec<Segment>,
    lines: Vec<WrappedLine>,
}

impl BlockLayout {
    fn segment_of(&self, offset: usize) -> usize {
        self.segments.iter().rposition(|s| s.start <= offset).unwrap_or(0)
    }

    /// The row of `offset` in segment `index` (a wrap point starts the next row).
    fn row_of(&self, index: usize, offset: usize) -> usize {
        self.segments[index].rows.iter().rposition(|&start| start <= offset).unwrap_or(0)
    }

    fn row_end(&self, segment: usize, row: usize) -> usize {
        let s = &self.segments[segment];
        s.rows.get(row + 1).copied().unwrap_or(s.end)
    }

    /// The x of `offset` from the start of its row.
    fn x_in_row(&self, segment: usize, row: usize, offset: usize) -> Pixels {
        let s = &self.segments[segment];
        let layout = &self.lines[segment].unwrapped_layout;
        layout.x_for_index(offset - s.start) - layout.x_for_index(s.rows[row] - s.start)
    }

    /// The caret's box (window coordinates) at `offset`.
    fn caret(&self, offset: usize) -> Bounds<Pixels> {
        let segment = self.segment_of(offset);
        let row = self.row_of(segment, offset);
        let x = self.x_in_row(segment, row, offset);
        let top = self.segments[segment].top + self.line_height * row as f32;
        Bounds::new(self.bounds.origin + point(x, top), size(px(1.5), self.line_height))
    }

    /// Boxes covering `range` of the block, one per row. `continues`: the
    /// selection goes on past the block, so its end shows a sliver for the break.
    fn rects(&self, range: Range<usize>, continues: bool) -> Vec<Bounds<Pixels>> {
        let mut rects = Vec::new();
        let last_segment = self.segments.len().saturating_sub(1);
        for (index, segment) in self.segments.iter().enumerate() {
            for row in 0..segment.rows.len() {
                let (start, end) = (segment.rows[row], self.row_end(index, row));
                let line_end = row + 1 == segment.rows.len();
                let past = line_end && (range.end > end || (continues && index == last_segment));
                let (from, to) = (range.start.max(start), range.end.min(end));
                if from > to || (from == to && !past) {
                    continue;
                }
                let x1 = self.x_in_row(index, row, from);
                let x2 = self.x_in_row(index, row, to) + if past { px(6.) } else { px(0.) };
                let top = segment.top + self.line_height * row as f32;
                rects.push(Bounds::from_corners(
                    self.bounds.origin + point(x1, top),
                    self.bounds.origin + point(x2, top + self.line_height),
                ));
            }
        }
        rects
    }

    /// The text offset closest to `position` (window coordinates).
    fn offset_at(&self, position: Point<Pixels>) -> usize {
        let local = position - self.bounds.origin;
        let index = self.segments.iter().rposition(|s| s.top <= local.y).unwrap_or(0);
        let segment = &self.segments[index];
        let rows = segment.rows.len().max(1) as f32;
        let y = (local.y - segment.top).clamp(px(0.), self.line_height * rows - px(1.));
        let found = self.lines[index].closest_index_for_position(point(local.x, y), self.line_height);
        segment.start + found.unwrap_or_else(|index| index)
    }
}

pub struct DraftEditor {
    pub state: EditorState,
    focus: FocusHandle,
    scroll: ScrollHandle,
    layouts: Vec<Option<BlockLayout>>,
    /// The IME's composition, inserted in the draft while it is being typed.
    marked: Option<(Pos, Pos)>,
    selecting: bool,
    /// Where Up and Down aim, kept across consecutive vertical moves.
    goal_x: Option<Pixels>,
    reveal: Option<Reveal>,
    selection_menu_open: bool,
    scroll_corners: (f32, f32),
}

impl EventEmitter<DraftEvent> for DraftEditor {}

impl Focusable for DraftEditor {
    fn focus_handle(&self, _: &App) -> FocusHandle {
        self.focus.clone()
    }
}

impl DraftEditor {
    pub fn new(state: EditorState, cx: &mut Context<Self>) -> Self {
        Self {
            state,
            focus: cx.focus_handle(),
            scroll: ScrollHandle::new(),
            layouts: Vec::new(),
            marked: None,
            selecting: false,
            goal_x: None,
            reveal: None,
            selection_menu_open: false,
            scroll_corners: (RADIUS_CONTROL, 0.0),
        }
    }

    pub fn focus(&self, window: &mut Window, cx: &mut App) {
        window.focus(&self.focus, cx);
    }

    /// Runs a command and reports what it changed.
    fn run(&mut self, cx: &mut Context<Self>, command: impl FnOnce(&mut EditorState)) {
        let version = self.state.version;
        let highlights = self.highlight_ids();
        let active = self.state.active.clone();
        command(&mut self.state);
        self.marked = None;
        self.goal_x = None;
        self.reveal = Some(Reveal::Cursor);
        self.clear_selection_menu(cx);
        self.report(version, highlights, active, cx);
        cx.notify();
    }

    pub fn clear_selection_menu(&mut self, cx: &mut Context<Self>) {
        if self.selection_menu_open {
            self.selection_menu_open = false;
            cx.emit(DraftEvent::SelectionMenuChanged(None));
        }
    }

    fn selection_anchor_point(&self) -> Option<Point<Pixels>> {
        if self.state.is_collapsed() {
            return None;
        }
        let (start, end) = self.state.selection();
        for (index, layout) in self.layouts.iter().enumerate() {
            let Some(layout) = layout else { continue };
            if index < start.block || index > end.block {
                continue;
            }
            let from = if index == start.block { start.offset } else { 0 };
            let to = if index == end.block { end.offset } else { self.state.doc.blocks[index].len() };
            if let Some(rect) = layout.rects(from..to, end.block > index).into_iter().next() {
                return Some(point(rect.origin.x, rect.origin.y));
            }
        }
        None
    }

    fn emit_selection_menu_if_needed(&mut self, fallback: Point<Pixels>, cx: &mut Context<Self>) {
        if self.state.is_collapsed() {
            self.clear_selection_menu(cx);
            return;
        }
        let anchor = self.selection_anchor_point().unwrap_or(fallback);
        self.selection_menu_open = true;
        cx.emit(DraftEvent::SelectionMenuChanged(Some(anchor)));
    }

    fn highlight_ids(&self) -> Vec<String> {
        self.state.highlights.iter().map(|h| h.id.clone()).collect()
    }

    fn report(&self, version: u64, highlights: Vec<String>, active: Option<String>, cx: &mut Context<Self>) {
        if self.state.version != version {
            cx.emit(DraftEvent::Changed);
        }
        if self.highlight_ids() != highlights || self.state.active != active {
            cx.emit(DraftEvent::HighlightsChanged);
        }
    }

    /// Changes from outside (the review, the feedback panel) go through here too.
    pub fn update_state(&mut self, cx: &mut Context<Self>, change: impl FnOnce(&mut EditorState)) {
        let version = self.state.version;
        let highlights = self.highlight_ids();
        let active = self.state.active.clone();
        change(&mut self.state);
        self.report(version, highlights, active, cx);
        cx.notify();
    }

    /// Scrolls an issue to the middle of the draft.
    pub fn reveal(&mut self, pos: Pos, cx: &mut Context<Self>) {
        self.reveal = Some(Reveal::Center(pos));
        cx.notify();
    }

    // Positions on screen

    fn pos_for_point(&self, position: Point<Pixels>) -> Option<Pos> {
        let mut best: Option<(Pixels, usize)> = None;
        for (index, layout) in self.layouts.iter().enumerate() {
            let Some(layout) = layout else { continue };
            let b = layout.bounds;
            let distance = if position.y < b.top() {
                b.top() - position.y
            } else if position.y >= b.bottom() {
                position.y - b.bottom() + px(0.5)
            } else {
                px(0.)
            };
            if best.is_none_or(|(d, _)| distance < d) {
                best = Some((distance, index));
            }
        }
        let (_, index) = best?;
        let layout = self.layouts[index].as_ref()?;
        let b = layout.bounds;
        let y = position.y.clamp(b.top(), b.bottom() - px(1.));
        Some(Pos::new(index, layout.offset_at(point(position.x, y))))
    }

    fn caret_bounds(&self, pos: Pos) -> Option<Bounds<Pixels>> {
        Some(self.layouts.get(pos.block)?.as_ref()?.caret(pos.offset))
    }

    /// Every wrapped row in the draft, top to bottom: (block, segment, row).
    fn rows(&self) -> Vec<(usize, usize, usize)> {
        let mut rows = Vec::new();
        for (block, layout) in self.layouts.iter().enumerate() {
            let Some(layout) = layout else { continue };
            for (segment, s) in layout.segments.iter().enumerate() {
                rows.extend((0..s.rows.len()).map(|row| (block, segment, row)));
            }
        }
        rows
    }

    fn row_of(&self, pos: Pos) -> Option<(usize, usize, usize)> {
        let layout = self.layouts.get(pos.block)?.as_ref()?;
        let segment = layout.segment_of(pos.offset);
        Some((pos.block, segment, layout.row_of(segment, pos.offset)))
    }

    /// Up or Down by `count` rows, keeping the column.
    fn move_vertically(&mut self, rows_to_move: isize, extend: bool, cx: &mut Context<Self>) {
        let head = self.state.head;
        let (Some(caret), Some(current)) = (self.caret_bounds(head), self.row_of(head)) else { return };
        let goal = self.goal_x.unwrap_or(caret.left());
        let rows = self.rows();
        let Some(index) = rows.iter().position(|&row| row == current) else { return };
        let target = index as isize + rows_to_move;
        let pos = if target < 0 {
            self.state.doc_start()
        } else if target as usize >= rows.len() {
            self.state.doc_end()
        } else {
            let (block, segment, row) = rows[target as usize];
            let layout = self.layouts[block].as_ref().expect("laid out");
            let top = layout.bounds.top() + layout.segments[segment].top + layout.line_height * (row as f32 + 0.5);
            let local = point(goal - layout.bounds.left(), top - layout.bounds.top() - layout.segments[segment].top);
            let found = layout.lines[segment].closest_index_for_position(point(local.x, local.y), layout.line_height);
            let offset = layout.segments[segment].start + found.unwrap_or_else(|i| i);
            // The end of a wrapped row would show at the start of the next one.
            let end = layout.row_end(segment, row);
            let wrapped = row + 1 < layout.segments[segment].rows.len();
            Pos::new(block, if wrapped && offset >= end { previous_char(&self.state, block, end) } else { offset })
        };
        self.state.move_head(pos, extend);
        self.marked = None;
        self.goal_x = Some(goal);
        self.reveal = Some(Reveal::Cursor);
        cx.notify();
    }

    fn line_edge(&mut self, end: bool, extend: bool, cx: &mut Context<Self>) {
        let head = self.state.head;
        let Some((block, segment, row)) = self.row_of(head) else { return };
        let layout = self.layouts[block].as_ref().expect("laid out");
        let offset = if end {
            let row_end = layout.row_end(segment, row);
            let wrapped = row + 1 < layout.segments[segment].rows.len();
            if wrapped { previous_char(&self.state, block, row_end) } else { row_end }
        } else {
            layout.segments[segment].rows[row]
        };
        self.run(cx, |state| state.move_head(Pos::new(block, offset), extend));
    }

    // Mouse

    fn on_mouse_down(&mut self, event: &MouseDownEvent, window: &mut Window, cx: &mut Context<Self>) {
        self.focus(window, cx);
        self.clear_selection_menu(cx);
        let Some(pos) = self.pos_for_point(event.position) else { return };
        self.selecting = true;
        self.goal_x = None;
        self.marked = None;
        match event.click_count {
            2 => {
                let (start, end) = self.state.word_at(pos);
                self.state.set_selection(start, end);
                self.selecting = false;
                self.emit_selection_menu_if_needed(event.position, cx);
            }
            count if count >= 3 => {
                let length = self.state.doc.blocks[pos.block].len();
                self.state.set_selection(Pos::new(pos.block, 0), Pos::new(pos.block, length));
                self.selecting = false;
                self.emit_selection_menu_if_needed(event.position, cx);
            }
            _ => {
                self.state.move_head(pos, event.modifiers.shift);
                if !event.modifiers.shift
                    && let Some(highlight) = self.state.highlight_at(pos)
                {
                    cx.emit(DraftEvent::IssueClicked(highlight.id.clone()));
                }
            }
        }
        cx.notify();
    }

    fn on_mouse_move(&mut self, event: &MouseMoveEvent, _: &mut Window, cx: &mut Context<Self>) {
        if !self.selecting || event.pressed_button != Some(MouseButton::Left) {
            return;
        }
        if let Some(pos) = self.pos_for_point(event.position)
            && pos != self.state.head
        {
            self.state.move_head(pos, true);
            self.reveal = Some(Reveal::Cursor);
            cx.notify();
        }
    }

    // Actions

    fn backspace(&mut self, _: &Backspace, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| _ = s.backspace(false));
    }
    fn backspace_word(&mut self, _: &BackspaceWord, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| _ = s.backspace(true));
    }
    fn delete(&mut self, _: &Delete, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| _ = s.delete(false));
    }
    fn delete_word(&mut self, _: &DeleteWord, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| _ = s.delete(true));
    }
    fn enter(&mut self, _: &Enter, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| _ = s.enter());
    }
    fn hard_break(&mut self, _: &HardBreak, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| _ = s.hard_break());
    }
    fn indent(&mut self, _: &Indent, _: &mut Window, cx: &mut Context<Self>) {
        // Outside a list, Tab moves focus on as usual.
        if !self.state.is_inside(ContainerKind::Item) {
            cx.propagate();
            return;
        }
        self.run(cx, |s| _ = s.sink());
    }
    fn outdent(&mut self, _: &Outdent, _: &mut Window, cx: &mut Context<Self>) {
        if !self.state.is_inside(ContainerKind::Item) {
            cx.propagate();
            return;
        }
        self.run(cx, |s| _ = s.lift_list_item());
    }
    fn left(&mut self, _: &Left, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| s.move_horizontally(false, false, false));
    }
    fn right(&mut self, _: &Right, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| s.move_horizontally(true, false, false));
    }
    fn word_left(&mut self, _: &WordLeft, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| s.move_horizontally(false, false, true));
    }
    fn word_right(&mut self, _: &WordRight, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| s.move_horizontally(true, false, true));
    }
    fn select_left(&mut self, _: &SelectLeft, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| s.move_horizontally(false, true, false));
    }
    fn select_right(&mut self, _: &SelectRight, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| s.move_horizontally(true, true, false));
    }
    fn select_word_left(&mut self, _: &SelectWordLeft, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| s.move_horizontally(false, true, true));
    }
    fn select_word_right(&mut self, _: &SelectWordRight, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| s.move_horizontally(true, true, true));
    }
    fn up(&mut self, _: &Up, _: &mut Window, cx: &mut Context<Self>) {
        self.move_vertically(-1, false, cx);
    }
    fn down(&mut self, _: &Down, _: &mut Window, cx: &mut Context<Self>) {
        self.move_vertically(1, false, cx);
    }
    fn select_up(&mut self, _: &SelectUp, _: &mut Window, cx: &mut Context<Self>) {
        self.move_vertically(-1, true, cx);
    }
    fn select_down(&mut self, _: &SelectDown, _: &mut Window, cx: &mut Context<Self>) {
        self.move_vertically(1, true, cx);
    }
    fn page(&mut self, down: bool, cx: &mut Context<Self>) {
        let rows = (self.scroll.bounds().size.height / px(28.)).floor().max(1.) as isize;
        self.move_vertically(if down { rows } else { -rows }, false, cx);
    }
    fn page_up(&mut self, _: &PageUp, _: &mut Window, cx: &mut Context<Self>) {
        self.page(false, cx);
    }
    fn page_down(&mut self, _: &PageDown, _: &mut Window, cx: &mut Context<Self>) {
        self.page(true, cx);
    }
    fn line_start(&mut self, _: &LineStart, _: &mut Window, cx: &mut Context<Self>) {
        self.line_edge(false, false, cx);
    }
    fn line_end(&mut self, _: &LineEnd, _: &mut Window, cx: &mut Context<Self>) {
        self.line_edge(true, false, cx);
    }
    fn select_line_start(&mut self, _: &SelectLineStart, _: &mut Window, cx: &mut Context<Self>) {
        self.line_edge(false, true, cx);
    }
    fn select_line_end(&mut self, _: &SelectLineEnd, _: &mut Window, cx: &mut Context<Self>) {
        self.line_edge(true, true, cx);
    }
    fn doc_start(&mut self, _: &DocStart, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| s.move_head(s.doc_start(), false));
    }
    fn doc_end(&mut self, _: &DocEnd, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| s.move_head(s.doc_end(), false));
    }
    fn select_doc_start(&mut self, _: &SelectDocStart, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| s.move_head(s.doc_start(), true));
    }
    fn select_doc_end(&mut self, _: &SelectDocEnd, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| s.move_head(s.doc_end(), true));
    }
    fn select_all(&mut self, _: &SelectAll, _: &mut Window, cx: &mut Context<Self>) {
        self.state.select_all();
        cx.notify();
    }
    fn copy(&mut self, _: &Copy, _: &mut Window, cx: &mut Context<Self>) {
        if !self.state.is_collapsed() {
            cx.write_to_clipboard(ClipboardItem::new_string(self.state.selected_text()));
        }
    }
    fn cut(&mut self, _: &Cut, _: &mut Window, cx: &mut Context<Self>) {
        if self.state.is_collapsed() || self.state.read_only {
            return;
        }
        cx.write_to_clipboard(ClipboardItem::new_string(self.state.selected_text()));
        self.run(cx, |s| _ = s.backspace(false));
    }
    fn paste(&mut self, _: &Paste, _: &mut Window, cx: &mut Context<Self>) {
        if let Some(text) = cx.read_from_clipboard().and_then(|item| item.text()) {
            self.run(cx, |s| _ = s.paste(&text));
        }
    }
    fn undo(&mut self, _: &Undo, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| _ = s.undo());
    }
    fn redo(&mut self, _: &Redo, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| _ = s.redo());
    }
    fn bold(&mut self, _: &Bold, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| _ = s.toggle_mark(Marks::BOLD));
    }
    fn italic(&mut self, _: &Italic, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| _ = s.toggle_mark(Marks::ITALIC));
    }
    fn strike(&mut self, _: &Strike, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| _ = s.toggle_mark(Marks::STRIKE));
    }
    fn heading1(&mut self, _: &Heading1, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| _ = s.toggle_heading(1));
    }
    fn heading2(&mut self, _: &Heading2, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| _ = s.toggle_heading(2));
    }
    fn heading3(&mut self, _: &Heading3, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| _ = s.toggle_heading(3));
    }
    fn paragraph(&mut self, _: &Paragraph, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| _ = s.set_block_kind(BlockKind::Paragraph));
    }
    fn bullet_list(&mut self, _: &BulletList, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| _ = s.toggle_list(ContainerKind::BulletList));
    }
    fn ordered_list(&mut self, _: &OrderedList, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| _ = s.toggle_list(ContainerKind::OrderedList));
    }
    fn blockquote(&mut self, _: &Blockquote, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| _ = s.toggle_blockquote());
    }

    /// The toolbar's buttons run these too.
    pub fn command(&mut self, cx: &mut Context<Self>, command: impl FnOnce(&mut EditorState) -> bool) {
        self.run(cx, |s| _ = command(s));
    }

    /// Scrolls so `bounds` is in view (or centered), once the frame shows where it is.
    fn scroll_into_view(&self, bounds: Bounds<Pixels>, center: bool, window: &mut Window) {
        let viewport = self.scroll.bounds();
        if viewport.size.height <= px(0.) {
            return;
        }
        let mut offset = self.scroll.offset();
        let margin = px(24.).min(viewport.size.height / 4.);
        if center {
            offset.y += viewport.center().y - bounds.center().y;
        } else if bounds.top() < viewport.top() + margin {
            offset.y += viewport.top() + margin - bounds.top();
        } else if bounds.bottom() > viewport.bottom() - margin {
            offset.y -= bounds.bottom() - (viewport.bottom() - margin);
        } else {
            return;
        }
        let max = self.scroll.max_offset().y;
        offset.y = offset.y.clamp(-max, px(0.));
        if offset != self.scroll.offset() {
            self.scroll.set_offset(offset);
            window.refresh();
        }
    }
}

/// The offset of the character before `offset` in block `block`.
fn previous_char(state: &EditorState, block: usize, offset: usize) -> usize {
    crate::draft::editor::previous_boundary(&state.doc.blocks[block].text, offset)
}

// The IME and the platform's text services see the draft as UTF-16 text.
impl EntityInputHandler for DraftEditor {
    fn text_for_range(
        &mut self,
        range: Range<usize>,
        adjusted: &mut Option<Range<usize>>,
        _: &mut Window,
        _: &mut Context<Self>,
    ) -> Option<String> {
        adjusted.replace(range.clone());
        Some(self.state.utf16_text(range))
    }

    fn selected_text_range(&mut self, _: bool, _: &mut Window, _: &mut Context<Self>) -> Option<UTF16Selection> {
        let (start, end) = self.state.selection();
        Some(UTF16Selection {
            range: self.state.pos_to_utf16(start)..self.state.pos_to_utf16(end),
            reversed: self.state.head < self.state.anchor,
        })
    }

    fn marked_text_range(&self, _: &mut Window, _: &mut Context<Self>) -> Option<Range<usize>> {
        let (start, end) = self.marked?;
        Some(self.state.pos_to_utf16(start)..self.state.pos_to_utf16(end))
    }

    fn unmark_text(&mut self, _: &mut Window, cx: &mut Context<Self>) {
        self.marked = None;
        cx.notify();
    }

    fn replace_text_in_range(
        &mut self,
        range: Option<Range<usize>>,
        text: &str,
        _: &mut Window,
        cx: &mut Context<Self>,
    ) {
        let target = range.map(|r| (self.state.utf16_to_pos(r.start), self.state.utf16_to_pos(r.end))).or(self.marked);
        let marked = self.marked.take();
        let version = self.state.version;
        let highlights = self.highlight_ids();
        let active = self.state.active.clone();
        match target {
            // Plain typing goes through the input rules.
            Some((from, to)) if marked.is_some() || (from, to) != self.state.selection() => {
                self.state.replace(from, to, text);
            }
            _ => {
                self.state.type_text(text);
            }
        }
        self.goal_x = None;
        self.reveal = Some(Reveal::Cursor);
        self.clear_selection_menu(cx);
        self.report(version, highlights, active, cx);
        cx.notify();
    }

    fn replace_and_mark_text_in_range(
        &mut self,
        range: Option<Range<usize>>,
        text: &str,
        selected: Option<Range<usize>>,
        _: &mut Window,
        cx: &mut Context<Self>,
    ) {
        let (from, to) = range
            .map(|r| (self.state.utf16_to_pos(r.start), self.state.utf16_to_pos(r.end)))
            .or(self.marked)
            .unwrap_or_else(|| self.state.selection());
        let version = self.state.version;
        let highlights = self.highlight_ids();
        let active = self.state.active.clone();
        self.state.replace(from, to, text);
        let start = self.state.pos_to_utf16(from);
        let length = text.encode_utf16().count();
        self.marked = (!text.is_empty()).then(|| (from, self.state.utf16_to_pos(start + length)));
        if let Some(selected) = selected {
            let anchor = self.state.utf16_to_pos(start + selected.start.min(length));
            let head = self.state.utf16_to_pos(start + selected.end.min(length));
            self.state.set_selection(anchor, head);
        }
        self.reveal = Some(Reveal::Cursor);
        self.report(version, highlights, active, cx);
        cx.notify();
    }

    fn bounds_for_range(
        &mut self,
        range: Range<usize>,
        _: Bounds<Pixels>,
        _: &mut Window,
        _: &mut Context<Self>,
    ) -> Option<Bounds<Pixels>> {
        self.caret_bounds(self.state.utf16_to_pos(range.start))
    }

    fn character_index_for_point(
        &mut self,
        point: Point<Pixels>,
        _: &mut Window,
        _: &mut Context<Self>,
    ) -> Option<usize> {
        self.pos_for_point(point).map(|pos| self.state.pos_to_utf16(pos))
    }
}

/// How a block is set: font size, line height and the space CSS margins give it.
struct BlockStyle {
    font_size: f32,
    line_height: f32,
    margin_top: f32,
    margin_bottom: f32,
    bold: bool,
}

fn block_style(kind: &BlockKind) -> BlockStyle {
    // `.draft-editor .tiptap`: 16px, line height 1.75; headings 1.3, margins 1.4em above and 0.5em below.
    let heading = |em: f32| BlockStyle {
        font_size: 16. * em,
        line_height: 16. * em * 1.3,
        margin_top: 16. * em * 1.4,
        margin_bottom: 16. * em * 0.5,
        bold: true,
    };
    match kind {
        BlockKind::Heading(1) => heading(2.),
        BlockKind::Heading(2) => heading(1.3),
        BlockKind::Heading(_) => heading(1.17),
        BlockKind::Rule => {
            BlockStyle { font_size: 16., line_height: 1., margin_top: 8., margin_bottom: 8., bold: false }
        }
        _ => BlockStyle { font_size: 16., line_height: 28., margin_top: 0., margin_bottom: 16., bold: false },
    }
}

fn issue_colors(palette: &Palette, kind: IssueType) -> crate::theme::IssueColors {
    match kind {
        IssueType::Spelling => palette.spelling,
        IssueType::Grammar => palette.grammar,
        IssueType::Claim => palette.claim,
        IssueType::Style => palette.style,
        IssueType::Source => palette.source,
    }
}

/// The block's text runs: marks for weight, style and strike; issues for
/// their tint and underline (`.issue--*` in the web app).
fn block_runs(
    block: &Block,
    block_start: usize,
    state: &EditorState,
    palette: &Palette,
    bold: bool,
    color: Hsla,
) -> Vec<TextRun> {
    let mut cuts: Vec<usize> = vec![0, block.len()];
    let mut issues = Vec::new();
    for highlight in &state.highlights {
        let start = highlight.start.saturating_sub(block_start).min(block.len());
        let end = highlight.end.saturating_sub(block_start).min(block.len());
        if highlight.end > block_start && highlight.start < block_start + block.len() && start < end {
            cuts.extend([start, end]);
            issues.push((start..end, highlight.kind));
        }
    }
    cuts.extend(block.runs().map(|(range, _)| range.start));
    cuts.sort_unstable();
    cuts.dedup();
    let mut runs = Vec::new();
    for pair in cuts.windows(2) {
        let (start, end) = (pair[0], pair[1]);
        if start >= end {
            continue;
        }
        let marks =
            block.runs().find(|(range, _)| range.start <= start && start < range.end).map_or(Marks::NONE, |r| r.1);
        let issue = issues.iter().find(|(range, _)| range.start <= start && start < range.end).map(|(_, kind)| *kind);
        let mut face = font(PROSE_FONT);
        if bold || marks.contains(Marks::BOLD) {
            face.weight = FontWeight::BOLD;
        }
        if marks.contains(Marks::ITALIC) {
            face.style = FontStyle::Italic;
        }
        let colors = issue.map(|kind| issue_colors(palette, kind));
        runs.push(TextRun {
            len: end - start,
            font: face,
            color,
            background_color: colors.map(|c| c.background),
            underline: issue.zip(colors).map(|(kind, c)| UnderlineStyle {
                thickness: px(match kind {
                    IssueType::Spelling => 1.5,
                    IssueType::Style => 1.,
                    _ => 2.,
                }),
                color: Some(c.ink),
                wavy: kind == IssueType::Spelling,
            }),
            strikethrough: marks
                .contains(Marks::STRIKE)
                .then(|| StrikethroughStyle { thickness: px(1.), color: Some(color) }),
        });
    }
    if runs.is_empty() {
        runs.push(TextRun {
            len: 0,
            font: font(PROSE_FONT),
            color,
            background_color: None,
            underline: None,
            strikethrough: None,
        });
    }
    runs
}

impl Render for DraftEditor {
    fn render(&mut self, window: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        let palette = *cx.editor_palette();
        let rem = window.rem_size();
        let scale = rem / px(16.);
        let entity = cx.entity();
        let blocks = &self.state.doc.blocks;
        // Text blocks record where they are as they paint; nothing else has a layout.
        self.layouts.clear();
        self.layouts.resize_with(blocks.len(), || None);
        let blank = self.state.doc.is_blank();
        let mut rows = Vec::with_capacity(blocks.len());
        let mut block_start = 0;
        let mut previous_bottom = 0.;
        let mut ordinals: Vec<(u32, u64)> = Vec::new();
        for (index, block) in blocks.iter().enumerate() {
            let style = block_style(&block.kind);
            let space = if index == 0 { 0. } else { style.margin_top.max(previous_bottom) };
            previous_bottom = style.margin_bottom;
            let previous_path = index.checked_sub(1).map(|i| blocks[i].path.as_slice()).unwrap_or_default();
            let shared = shared_depth(previous_path, &block.path);
            let quoted = block.path.iter().any(|c| c.kind == ContainerKind::Blockquote);
            let color = if quoted { palette.text_2 } else { palette.text };
            let marker = list_marker(blocks, index, &mut ordinals);
            let content: gpui_kit::AnyElement = if block.kind.is_text() {
                let runs = block_runs(block, block_start, &self.state, &palette, style.bold, color);
                BlockText {
                    editor: entity.clone(),
                    index,
                    text: SharedString::from(block.text.clone()),
                    runs,
                    font_size: px(style.font_size) * scale,
                    line_height: px(style.line_height) * scale,
                    placeholder: (blank && index == 0).then(|| (SharedString::from("Start writing…"), palette.text_3)),
                    colors: Colors {
                        selection: fade(palette.accent, 0.28),
                        caret: palette.text,
                        outline: palette.focus,
                    },
                }
                .into_any_element()
            } else if block.kind == BlockKind::Rule {
                div().w_full().h(r(1.)).bg(palette.border).into_any_element()
            } else {
                div()
                    .text_size(r(12.))
                    .text_color(palette.text_3)
                    .child("(Part of the draft this app can't show)")
                    .into_any_element()
            };
            // Containers the previous block shares keep their borders through the gap above.
            let mut element = content;
            for depth in (shared..block.path.len()).rev() {
                let marker = marker.clone().filter(|_| depth + 1 == block.path.len());
                element = container_box(&block.path[depth].kind, element, marker, &palette);
            }
            element = div().pt(r(space)).child(element).into_any_element();
            for depth in (0..shared.min(block.path.len())).rev() {
                element = container_box(&block.path[depth].kind, element, None, &palette);
            }
            rows.push(element);
            block_start += block.len() + 1;
        }

        let read_only = self.state.read_only;
        let (round_tr, round_br) = super::scroll_handle_corner_radii(&self.scroll);
        self.scroll_corners = (round_tr, round_br);
        let scroll_view = div()
            .id("draft-scroll")
            .key_context(CONTEXT)
            .track_focus(&self.focus)
            .flex_1()
            .min_h_0()
            .w_full()
            .overflow_y_scroll()
            .track_scroll(&self.scroll)
            .on_scroll(cx.listener(|_, _, _, cx| cx.notify()))
            .cursor(CursorStyle::IBeam)
            .on_mouse_down(MouseButton::Left, cx.listener(Self::on_mouse_down))
            .on_mouse_move(cx.listener(Self::on_mouse_move))
            .on_mouse_up(
                MouseButton::Left,
                cx.listener(|this, e: &MouseUpEvent, _, cx| {
                    if this.selecting {
                        this.selecting = false;
                        if !this.state.is_collapsed() {
                            this.emit_selection_menu_if_needed(e.position, cx);
                        }
                        cx.notify();
                    }
                }),
            )
            .on_mouse_up_out(
                MouseButton::Left,
                cx.listener(|this, e: &MouseUpEvent, _, cx| {
                    if this.selecting {
                        this.selecting = false;
                        if !this.state.is_collapsed() {
                            this.emit_selection_menu_if_needed(e.position, cx);
                        }
                        cx.notify();
                    }
                }),
            )
            .on_action(cx.listener(Self::backspace))
            .on_action(cx.listener(Self::backspace_word))
            .on_action(cx.listener(Self::delete))
            .on_action(cx.listener(Self::delete_word))
            .on_action(cx.listener(Self::enter))
            .on_action(cx.listener(Self::hard_break))
            .on_action(cx.listener(Self::indent))
            .on_action(cx.listener(Self::outdent))
            .on_action(cx.listener(Self::left))
            .on_action(cx.listener(Self::right))
            .on_action(cx.listener(Self::up))
            .on_action(cx.listener(Self::down))
            .on_action(cx.listener(Self::word_left))
            .on_action(cx.listener(Self::word_right))
            .on_action(cx.listener(Self::select_left))
            .on_action(cx.listener(Self::select_right))
            .on_action(cx.listener(Self::select_up))
            .on_action(cx.listener(Self::select_down))
            .on_action(cx.listener(Self::select_word_left))
            .on_action(cx.listener(Self::select_word_right))
            .on_action(cx.listener(Self::line_start))
            .on_action(cx.listener(Self::line_end))
            .on_action(cx.listener(Self::select_line_start))
            .on_action(cx.listener(Self::select_line_end))
            .on_action(cx.listener(Self::doc_start))
            .on_action(cx.listener(Self::doc_end))
            .on_action(cx.listener(Self::select_doc_start))
            .on_action(cx.listener(Self::select_doc_end))
            .on_action(cx.listener(Self::page_up))
            .on_action(cx.listener(Self::page_down))
            .on_action(cx.listener(Self::select_all))
            .on_action(cx.listener(Self::copy))
            .on_action(cx.listener(Self::cut))
            .on_action(cx.listener(Self::paste))
            .on_action(cx.listener(Self::undo))
            .on_action(cx.listener(Self::redo))
            .on_action(cx.listener(Self::bold))
            .on_action(cx.listener(Self::italic))
            .on_action(cx.listener(Self::strike))
            .on_action(cx.listener(Self::heading1))
            .on_action(cx.listener(Self::heading2))
            .on_action(cx.listener(Self::heading3))
            .on_action(cx.listener(Self::paragraph))
            .on_action(cx.listener(Self::bullet_list))
            .on_action(cx.listener(Self::ordered_list))
            .on_action(cx.listener(Self::blockquote))
            .child(
                div().w_full().pt(r(28.)).pb(r(80.)).px(r(24.)).child(
                    div()
                        .w_full()
                        .max_w(r(720.))
                        .mx_auto()
                        .min_h(r(420.))
                        // While a review runs the draft can't change (`.tiptap[contenteditable="false"]`).
                        .when(read_only, |this| this.opacity(0.75))
                        .children(rows),
                ),
            );
        div()
            .flex_1()
            .min_h_0()
            .w_full()
            .flex()
            .flex_col()
            .bg(palette.bg)
            .when(round_tr > 0.05, |this| this.rounded_tr(r(round_tr)))
            .when(round_br > 0.05, |this| this.rounded_br(r(round_br)))
            .overflow_hidden()
            .child(scroll_view)
    }
}

/// The marker of a block that opens a list item: a bullet by nesting, or
/// the item's number (a list split in two starts counting again).
fn list_marker(blocks: &[Block], index: usize, ordinals: &mut Vec<(u32, u64)>) -> Option<SharedString> {
    let block = &blocks[index];
    let depth = block.path.len().checked_sub(1)?;
    let shared = index.checked_sub(1).map_or(0, |i| shared_depth(&blocks[i].path, &block.path));
    if block.path[depth].kind != ContainerKind::Item || shared > depth {
        return None;
    }
    let list = &block.path[depth - 1];
    if list.kind == ContainerKind::BulletList {
        let nesting = block.path[..depth].iter().filter(|c| c.kind.is_list()).count();
        return Some(["•", "◦", "▪"][(nesting - 1) % 3].into());
    }
    let continues = shared >= depth;
    let number = match ordinals.iter_mut().find(|(id, _)| *id == list.id) {
        Some((_, count)) if continues => {
            *count += 1;
            *count
        }
        Some(entry) => {
            entry.1 = list.start();
            entry.1
        }
        None => {
            ordinals.push((list.id, list.start()));
            list.start()
        }
    };
    Some(format!("{number}.").into())
}

/// The box a container draws around a block: a quote's left rule, a list's indent and marker.
fn container_box(
    kind: &ContainerKind,
    child: gpui_kit::AnyElement,
    marker: Option<SharedString>,
    palette: &Palette,
) -> gpui_kit::AnyElement {
    match kind {
        ContainerKind::Blockquote => {
            div().border_l(r(3.)).border_color(palette.border).pl(r(14.)).child(child).into_any_element()
        }
        ContainerKind::BulletList | ContainerKind::OrderedList => div().pl(r(26.)).child(child).into_any_element(),
        ContainerKind::Item => div()
            .relative()
            .child(child)
            .when_some(marker, |this, marker| {
                this.child(
                    div()
                        .absolute()
                        .top_0()
                        .left(r(-30.))
                        .w(r(22.))
                        .flex()
                        .justify_end()
                        .font_family(PROSE_FONT)
                        .text_size(r(16.))
                        .line_height(r(28.))
                        .text_color(palette.text_2)
                        .child(marker),
                )
            })
            .into_any_element(),
    }
}

#[derive(Clone, Copy)]
struct Colors {
    selection: Hsla,
    caret: Hsla,
    outline: Hsla,
}

/// One text block of the draft.
struct BlockText {
    editor: Entity<DraftEditor>,
    index: usize,
    text: SharedString,
    runs: Vec<TextRun>,
    font_size: Pixels,
    line_height: Pixels,
    placeholder: Option<(SharedString, Hsla)>,
    colors: Colors,
}

struct Prepainted {
    lines: Vec<WrappedLine>,
    segments: Vec<Segment>,
    selection: Vec<Bounds<Pixels>>,
    outlines: Vec<Bounds<Pixels>>,
    caret: Option<Bounds<Pixels>>,
    placeholder: Option<WrappedLine>,
}

impl BlockText {
    fn shape(&self, width: Option<Pixels>, window: &Window) -> Vec<WrappedLine> {
        window
            .text_system()
            .shape_text(self.text.clone(), self.font_size, &self.runs, width, None)
            .map(|lines| lines.into_iter().collect())
            .unwrap_or_default()
    }
}

/// The segments and wrapped rows of shaped lines.
fn segments_of(lines: &[WrappedLine], line_height: Pixels) -> Vec<Segment> {
    let mut segments = Vec::with_capacity(lines.len());
    let (mut start, mut top) = (0, px(0.));
    for line in lines {
        let count = line.wrap_boundaries().len() + 1;
        let rows = (0..count)
            .map(|row| {
                let y = line_height * (row as f32 + 0.5);
                let found = line.closest_index_for_position(point(px(-1.), y), line_height);
                start + found.unwrap_or_else(|i| i)
            })
            .collect();
        segments.push(Segment { start, end: start + line.len(), top, rows });
        start += line.len() + 1;
        top += line_height * count as f32;
    }
    segments
}

impl Element for BlockText {
    type RequestLayoutState = ();
    type PrepaintState = Prepainted;

    fn id(&self) -> Option<ElementId> {
        None
    }

    fn source_location(&self) -> Option<&'static core::panic::Location<'static>> {
        None
    }

    fn request_layout(
        &mut self,
        _: Option<&GlobalElementId>,
        _: Option<&InspectorElementId>,
        window: &mut Window,
        _: &mut App,
    ) -> (LayoutId, ()) {
        let (text, runs, font_size, line_height) =
            (self.text.clone(), self.runs.clone(), self.font_size, self.line_height);
        let mut style = Style::default();
        style.size.width = relative(1.).into();
        let id = window.request_measured_layout(style, move |known, available, window, _| {
            let width = known.width.or(match available.width {
                gpui_kit::AvailableSpace::Definite(width) => Some(width),
                _ => None,
            });
            let lines = window.text_system().shape_text(text.clone(), font_size, &runs, width, None);
            let rows: usize = lines.map(|lines| lines.iter().map(|l| l.wrap_boundaries().len() + 1).sum()).unwrap_or(1);
            size(width.unwrap_or_default(), line_height * rows.max(1) as f32)
        });
        (id, ())
    }

    fn prepaint(
        &mut self,
        _: Option<&GlobalElementId>,
        _: Option<&InspectorElementId>,
        bounds: Bounds<Pixels>,
        _: &mut (),
        window: &mut Window,
        cx: &mut App,
    ) -> Prepainted {
        let lines = self.shape(Some(bounds.size.width), window);
        let segments = segments_of(&lines, self.line_height);
        let placeholder = self.placeholder.as_ref().and_then(|(text, color)| {
            let run = TextRun {
                len: text.len(),
                font: font(PROSE_FONT),
                color: *color,
                background_color: None,
                underline: None,
                strikethrough: None,
            };
            window.text_system().shape_text(text.clone(), self.font_size, &[run], None, None).ok()?.into_iter().next()
        });
        let layout = BlockLayout { bounds, line_height: self.line_height, segments: segments.clone(), lines };
        let editor = self.editor.read(cx);
        let state = &editor.state;
        let focused = editor.focus.is_focused(window);
        let length = self.text.len();
        let (start, end) = state.selection();
        let mut selection = Vec::new();
        if start != end && start.block <= self.index && self.index <= end.block {
            let from = if start.block == self.index { start.offset } else { 0 };
            let to = if end.block == self.index { end.offset } else { length };
            selection = layout.rects(from..to, end.block > self.index);
        }
        let mut outlines = Vec::new();
        if let Some((from, to)) = state.active.as_deref().and_then(|id| state.highlight_range(id))
            && from.block <= self.index
            && self.index <= to.block
        {
            let a = if from.block == self.index { from.offset } else { 0 };
            let b = if to.block == self.index { to.offset } else { length };
            outlines = layout.rects(a..b, false);
        }
        let caret = (focused && start == end && state.head.block == self.index && !state.read_only).then(|| {
            let mut caret = layout.caret(state.head.offset);
            let height = (self.font_size * 1.35).min(self.line_height);
            caret.origin.y += (self.line_height - height) / 2.;
            caret.size.height = height;
            caret
        });
        let reveal = editor.reveal;
        let head = state.head;
        let center = match reveal {
            Some(Reveal::Center(pos)) if pos.block == self.index => Some(layout.caret(pos.offset)),
            _ => None,
        };
        let follow = matches!(reveal, Some(Reveal::Cursor)) && head.block == self.index;
        let head_caret = follow.then(|| layout.caret(head.offset));
        if let Some(bounds) = center.or(head_caret) {
            self.editor.update(cx, |editor, _| {
                editor.reveal = None;
                editor.scroll_into_view(bounds, center.is_some(), window);
            });
        }
        let BlockLayout { lines, .. } = layout;
        Prepainted { lines, segments, selection, outlines, caret, placeholder }
    }

    fn paint(
        &mut self,
        _: Option<&GlobalElementId>,
        _: Option<&InspectorElementId>,
        bounds: Bounds<Pixels>,
        _: &mut (),
        prepainted: &mut Prepainted,
        window: &mut Window,
        cx: &mut App,
    ) {
        let focus = self.editor.read(cx).focus.clone();
        let head_here = self.editor.read(cx).state.head.block == self.index;
        if head_here && focus.is_focused(window) {
            window.handle_input(&focus, ElementInputHandler::new(bounds, self.editor.clone()), cx);
        }
        let selection_color =
            if focus.is_focused(window) { self.colors.selection } else { fade(self.colors.selection, 0.6) };
        for rect in &prepainted.selection {
            window.paint_quad(fill(*rect, selection_color));
        }
        if let Some(placeholder) = &prepainted.placeholder {
            placeholder.paint(bounds.origin, self.line_height, TextAlign::Left, None, window, cx).ok();
        }
        for (line, segment) in prepainted.lines.iter().zip(&prepainted.segments) {
            let origin = bounds.origin + point(px(0.), segment.top);
            line.paint_background(origin, self.line_height, TextAlign::Left, None, window, cx).ok();
            line.paint(origin, self.line_height, TextAlign::Left, None, window, cx).ok();
        }
        for rect in &prepainted.outlines {
            window.paint_quad(quad(
                rect.dilate(px(1.)),
                px(2.),
                gpui_kit::transparent_black(),
                px(2.),
                self.colors.outline,
                gpui_kit::BorderStyle::Solid,
            ));
        }
        if let Some(caret) = prepainted.caret {
            window.paint_quad(fill(caret, self.colors.caret));
        }
        let lines = std::mem::take(&mut prepainted.lines);
        let segments = std::mem::take(&mut prepainted.segments);
        let index = self.index;
        let line_height = self.line_height;
        self.editor.update(cx, |editor, cx| {
            if let Some(slot) = editor.layouts.get_mut(index) {
                *slot = Some(BlockLayout { bounds, line_height, segments, lines });
            }
            let corners = super::scroll_handle_corner_radii(&editor.scroll);
            if super::corner_radii_differ(corners, editor.scroll_corners) {
                editor.scroll_corners = corners;
                cx.notify();
            }
        });
    }
}
