use std::hash::{Hash as _, Hasher as _};
use std::ops::Range;
use std::sync::Arc;
use std::time::{Duration, Instant};

use gpui_kit::base::input::{InputEditorStyle, Textarea as BaseTextarea};
use gpui_kit::component::input::{InputEvent, TextareaState};
use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    App, AppContext as _, Bounds, ClipboardItem, Context, CursorStyle, Edges, Element, ElementId, ElementInputHandler,
    Entity, EntityInputHandler, EventEmitter, FocusHandle, Focusable, FontStyle, FontWeight, GlobalElementId, Hsla,
    InspectorElementId, InteractiveElement, IntoElement, KeyBinding, KeyDownEvent, LayoutId, Modifiers, MouseButton,
    MouseDownEvent, MouseMoveEvent, MouseUpEvent, ObjectFit, ParentElement, PathBuilder, Pixels, Point, Render, Rgba,
    ScrollEvent, ScrollHandle, SharedString, StatefulInteractiveElement, StrikethroughStyle, Style, Styled,
    StyledImage, Subscription, TextAlign, TextRun, TouchPhase, TransformationMatrix, UTF16Selection, UnderlineStyle,
    Window, WrappedLine, actions, canvas, div, fill, font, img, point, px, quad, relative, size, svg,
};

use crate::api::IssueType;
use crate::latex::buffer::{LatexBufferState, LatexViewMode};
use crate::latex::parser::{
    InlineMathSpan, VisualBlock, VisualDoc, VisualMarks, VisualReferenceKind, VisualReferenceSpan, VisualText,
    parse_visual,
};
use crate::latex::syntax::{SyntaxToken, TokenKind, tokenize_lines};
use crate::theme::{Palette, PaletteExt, RADIUS_MD, RADIUS_PANE, RADIUS_SM, mono_font, visual_serif_font};
use crate::ui::{fade, icon, mix, r};

actions!(
    latex_editor,
    [
        Backspace,
        BackspaceWord,
        Delete,
        DeleteWord,
        Enter,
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
        InlineMath,
        Save,
    ]
);

pub const CONTEXT: &str = "LatexEditor";

pub fn bind_keys(cx: &mut App) {
    let mac = cfg!(target_os = "macos");
    let keep = |keys: String| -> &'static str { Box::leak(keys.into_boxed_str()) };
    let m = |key: &str| keep(format!("{}-{key}", if mac { "cmd" } else { "ctrl" }));
    let w = |key: &str| keep(format!("{}-{key}", if mac { "alt" } else { "ctrl" }));
    let c = Some(CONTEXT);
    let mut bindings = vec![
        KeyBinding::new("backspace", Backspace, c),
        KeyBinding::new("shift-backspace", Backspace, c),
        KeyBinding::new(w("backspace"), BackspaceWord, c),
        KeyBinding::new("delete", Delete, c),
        KeyBinding::new(w("delete"), DeleteWord, c),
        KeyBinding::new("enter", Enter, c),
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
        KeyBinding::new(m("m"), InlineMath, c),
        KeyBinding::new(m("s"), Save, c),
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

pub enum LatexEditorEvent {
    Changed,
    SaveRequested,
    HighlightsChanged,
    IssueClicked(String),
    SelectionMenuChanged(Option<Point<Pixels>>),
    OpenFile(String),
    ReferenceClicked(VisualReferenceKind),
    RefEditRequested { source_range: Range<usize>, current_label: String, position: Point<Pixels> },
    ModeChanged,
}

#[derive(Clone, Copy, Debug)]
enum Reveal {
    Cursor,
    Center(usize),
    LineSpan(usize, usize),
}

struct RowAnchor {
    line_start: usize,
    line_end: usize,
    gutter_pt: f32,
    bounds: Bounds<Pixels>,
}

#[derive(Clone)]
struct CachedRow {
    line_start: usize,
    line_end: usize,
    content_top: f32,
    content_bottom: f32,
}

#[derive(Clone, Default)]
struct ModeMetrics {
    version: u64,
    viewport_width: i32,
    max_scroll: f32,
    rows: Vec<CachedRow>,
}

const MODE_TRANSITION_SECS: f32 = 0.05;
const MODE_SLIDE_MID_BOOST: f32 = 0.80;
const TEXT_MAX_MOTION_BLUR_PX: f32 = 8.0;
const GUTTER_WIDTH_PX: f32 = 48.0;
const GUTTER_SHADOW_PX: f32 = 10.0;
const GUTTER_MAX_BLUR_PX: f32 = 3.6;
const SWIPE_ACTIVATION_PX: f32 = 14.0;
const SWIPE_COMMIT_RATIO: f32 = 0.50;
const SWIPE_COMMIT_VELOCITY_PX_S: f32 = 650.0;
const SWIPE_MIN_FLICK_PX: f32 = 24.0;
const SWIPE_IDLE_SNAP_SECS: f32 = 0.085;
const SWIPE_VERTICAL_LOCK_MS: u64 = 180;
const SWIPE_COOLDOWN_MS: u64 = 100;

struct ModeTransition {
    started_at: Instant,
    duration_secs: f32,
    from_progress: f32,
    to_progress: f32,
    secondary_mode: LatexViewMode,
    secondary_scroll_y: f32,
    secondary_corners: (f32, f32),
    viewport_width: f32,
    snapping_back: bool,
}

struct LiveSwipe {
    target_mode: LatexViewMode,
    drag_px: f32,
    viewport_width: f32,
    anchor_scroll_y: Pixels,
    preview_scroll_y: f32,
    preview_corners: (f32, f32),
    velocity_px_s: f32,
    last_event_at: Instant,
    has_touch_phase: bool,
}

#[derive(Clone, Copy)]
struct ActiveSlide {
    fraction: f32,
    primary_is_incoming: bool,
    secondary_mode: LatexViewMode,
    secondary_scroll_y: f32,
    secondary_corners: (f32, f32),
    viewport_width: f32,
    source_to_visual: bool,
}

#[derive(Clone, Copy)]
struct RenderPass {
    scale: f32,
    colors: PaintColors,
    interactive: bool,
    motion_blur_px: f32,
}

fn smoothstep(edge0: f32, edge1: f32, x: f32) -> f32 {
    if (edge1 - edge0).abs() < f32::EPSILON {
        return if x >= edge1 { 1.0 } else { 0.0 };
    }
    let u = ((x - edge0) / (edge1 - edge0)).clamp(0.0, 1.0);
    u * u * (3.0 - 2.0 * u)
}

fn slide_ease(t: f32, mid_boost: f32) -> f32 {
    let t = t.clamp(0.0, 1.0);
    let b = mid_boost.max(0.0);
    let amp = b / (std::f32::consts::TAU * (2.0 + b));
    (t - amp * (std::f32::consts::TAU * t).sin()).clamp(0.0, 1.0)
}

fn slide_pane_offsets_at(viewport_width: f32, fraction: f32, source_to_visual: bool) -> (f32, f32) {
    let f = fraction.clamp(0.0, 1.0);
    if source_to_visual {
        (-viewport_width * f, viewport_width * (1.0 - f))
    } else {
        (viewport_width * f, -viewport_width * (1.0 - f))
    }
}

#[cfg_attr(not(test), allow(dead_code))]
fn slide_pane_offsets(viewport_width: f32, progress: f32, source_to_visual: bool) -> (f32, f32) {
    slide_pane_offsets_at(viewport_width, slide_ease(progress, MODE_SLIDE_MID_BOOST), source_to_visual)
}

fn transition_duration_secs(from_progress: f32, to_progress: f32) -> f32 {
    (MODE_TRANSITION_SECS * (to_progress - from_progress).abs()).clamp(0.025, MODE_TRANSITION_SECS)
}

fn text_motion_blur_px(progress: f32) -> f32 {
    let p = progress.clamp(0.0, 1.0);
    (p * std::f32::consts::PI).sin() * TEXT_MAX_MOTION_BLUR_PX
}

fn gutter_blur_params(progress: f32) -> (f32, f32, f32, f32) {
    let p = progress.clamp(0.0, 1.0);
    let out_alpha = 1.0 - smoothstep(0.0, 0.78, p);
    let in_alpha = smoothstep(0.22, 1.0, p);
    let out_blur = smoothstep(0.0, 0.65, p) * GUTTER_MAX_BLUR_PX;
    let in_blur = (1.0 - smoothstep(0.35, 1.0, p)) * GUTTER_MAX_BLUR_PX;
    (out_alpha, out_blur, in_alpha, in_blur)
}

fn should_commit_swipe(drag_px: f32, viewport_width: f32, velocity_px_s: f32) -> bool {
    if viewport_width <= 0.0 || drag_px <= 0.0 {
        return false;
    }
    if velocity_px_s < -250.0 {
        return false;
    }
    let midpoint = viewport_width * SWIPE_COMMIT_RATIO;
    drag_px >= midpoint || (drag_px >= SWIPE_MIN_FLICK_PX && velocity_px_s >= SWIPE_COMMIT_VELOCITY_PX_S)
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum ScrollAlign {
    NotReady,
    AlreadyAligned,
    Scrolled,
}

struct RowProbe {
    editor: Entity<LatexEditor>,
    line_start: usize,
    line_end: usize,
    gutter_pt: f32,
    is_last: bool,
    secondary: bool,
}

impl Element for RowProbe {
    type RequestLayoutState = ();
    type PrepaintState = ();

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
        cx: &mut App,
    ) -> (LayoutId, ()) {
        let mut style = Style::default();
        style.size.width = px(0.).into();
        style.flex_shrink = 0.;
        (window.request_layout(style, [], cx), ())
    }

    fn prepaint(
        &mut self,
        _: Option<&GlobalElementId>,
        _: Option<&InspectorElementId>,
        _: Bounds<Pixels>,
        _: &mut (),
        _: &mut Window,
        _: &mut App,
    ) {
    }

    fn paint(
        &mut self,
        _: Option<&GlobalElementId>,
        _: Option<&InspectorElementId>,
        bounds: Bounds<Pixels>,
        _: &mut (),
        _: &mut (),
        _: &mut Window,
        cx: &mut App,
    ) {
        let line_start = self.line_start;
        let line_end = self.line_end;
        let gutter_pt = self.gutter_pt;
        let is_last = self.is_last;
        let secondary = self.secondary;
        self.editor.update(cx, |editor, cx| {
            let anchor = RowAnchor { line_start, line_end, gutter_pt, bounds };
            if secondary {
                editor.secondary_row_anchors.push(anchor);
                return;
            }
            editor.row_anchors.push(anchor);
            if is_last {
                editor.cache_current_mode_metrics();
                if let Some(Reveal::LineSpan(top_line, bottom_line)) = editor.reveal {
                    match editor.scroll_span_centered(top_line, bottom_line) {
                        ScrollAlign::NotReady => cx.notify(),
                        ScrollAlign::AlreadyAligned => {
                            editor.reveal = None;
                        }
                        ScrollAlign::Scrolled => {
                            editor.reveal = None;
                            editor.scroll_corners = super::scroll_handle_corner_radii(&editor.scroll);
                            cx.notify();
                        }
                    }
                }
            }
        });
    }
}

fn visible_line_span_in_viewport(
    rows: &[(usize, usize, f32, f32)],
    viewport_top: f32,
    viewport_bottom: f32,
) -> Option<(usize, usize)> {
    if viewport_bottom <= viewport_top {
        return None;
    }
    let tol = 4.0;
    let top_line = rows
        .iter()
        .filter(|&&(_, _, top, _)| top >= viewport_top - tol && top < viewport_bottom)
        .map(|&(start, _, _, _)| start)
        .min()
        .or_else(|| {
            rows.iter()
                .filter(|&&(_, _, top, bottom)| bottom > viewport_top && top < viewport_bottom)
                .map(|&(start, _, _, _)| start)
                .min()
        })?;
    let bottom_line = rows
        .iter()
        .filter(|&&(_, _, _, bottom)| bottom <= viewport_bottom + tol && bottom > viewport_top)
        .map(|&(_, end, _, _)| end)
        .max()
        .or_else(|| {
            rows.iter()
                .filter(|&&(_, _, top, bottom)| bottom > viewport_top && top < viewport_bottom)
                .map(|&(_, end, _, _)| end)
                .max()
        })
        .unwrap_or(top_line);
    Some((top_line, bottom_line.max(top_line)))
}

fn select_row_for_line(rows: &[(usize, usize)], target_line: usize) -> Option<usize> {
    if rows.is_empty() {
        return None;
    }
    rows.iter()
        .position(|&(start, end)| target_line >= start && target_line <= end)
        .or_else(|| {
            rows.iter()
                .enumerate()
                .filter(|&(_, &(start, _))| start >= target_line)
                .min_by_key(|&(_, &(start, _))| start)
                .map(|(idx, _)| idx)
        })
        .or_else(|| rows.iter().enumerate().max_by_key(|&(_, &(_, end))| end).map(|(idx, _)| idx))
}

fn centered_scroll_for_span(
    rows: &[(usize, usize, f32, f32)],
    top_line: usize,
    bottom_line: usize,
    viewport_height: f32,
    max_scroll: f32,
) -> Option<f32> {
    if rows.is_empty() || viewport_height <= 0.0 {
        return None;
    }
    let ranges: Vec<(usize, usize)> = rows.iter().map(|&(s, e, _, _)| (s, e)).collect();
    let top_idx = select_row_for_line(&ranges, top_line)?;
    let bottom_idx = select_row_for_line(&ranges, bottom_line)?;
    let y_top = rows[top_idx].2.min(rows[bottom_idx].2);
    let y_bottom = rows[top_idx].3.max(rows[bottom_idx].3);
    Some(((y_top + y_bottom) * 0.5 - viewport_height * 0.5).clamp(0.0, max_scroll.max(0.0)))
}

#[derive(Clone)]
struct Segment {
    start: usize,
    end: usize,
    top: Pixels,
    rows: Vec<usize>,
}

struct LineLayout {
    bounds: Bounds<Pixels>,
    line_height: Pixels,
    src_start: usize,
    src_end: usize,
    segments: Vec<Segment>,
    lines: Vec<WrappedLine>,
    visual: Option<VisualText>,
}

impl LineLayout {
    fn display_len(&self) -> usize {
        self.visual.as_ref().map_or(self.src_end - self.src_start, |v| v.display.len())
    }

    fn display_to_source(&self, d_off: usize) -> usize {
        match &self.visual {
            Some(v) => v.display_to_source(d_off, self.src_start, self.src_end),
            None => (self.src_start + d_off).min(self.src_end),
        }
    }

    fn source_to_display(&self, s_off: usize) -> usize {
        match &self.visual {
            Some(v) => {
                if s_off <= self.src_start {
                    0
                } else if s_off >= self.src_end {
                    v.display.len()
                } else {
                    v.source_to_display(s_off).unwrap_or(0)
                }
            }
            None => s_off.saturating_sub(self.src_start).min(self.src_end - self.src_start),
        }
    }

    fn segment_of(&self, offset: usize) -> usize {
        self.segments.iter().rposition(|s| s.start <= offset).unwrap_or(0)
    }

    fn row_of(&self, index: usize, offset: usize) -> usize {
        self.segments[index].rows.iter().rposition(|&start| start <= offset).unwrap_or(0)
    }

    fn row_end(&self, segment: usize, row: usize) -> usize {
        let s = &self.segments[segment];
        s.rows.get(row + 1).copied().unwrap_or(s.end)
    }

    fn x_in_row(&self, segment: usize, row: usize, offset: usize) -> Pixels {
        let s = &self.segments[segment];
        let layout = &self.lines[segment].unwrapped_layout;
        let max_len = self.lines[segment].len();
        let off = offset.saturating_sub(s.start).min(max_len);
        let row_s = s.rows[row].saturating_sub(s.start).min(max_len);
        layout.x_for_index(off) - layout.x_for_index(row_s)
    }

    fn caret_display(&self, d_offset: usize) -> Bounds<Pixels> {
        let off = d_offset.min(self.display_len());
        let segment = self.segment_of(off);
        let row = self.row_of(segment, off);
        let x = self.x_in_row(segment, row, off);
        let top = self.segments[segment].top + self.line_height * row as f32;
        Bounds::new(self.bounds.origin + point(x, top), size(px(1.5), self.line_height))
    }

    fn rects_display(&self, range: Range<usize>) -> Vec<Bounds<Pixels>> {
        let mut rects = Vec::new();
        let d_len = self.display_len();
        let start_all = range.start.min(d_len);
        let end_all = range.end.min(d_len);
        for (index, segment) in self.segments.iter().enumerate() {
            for row in 0..segment.rows.len() {
                let (start, end) = (segment.rows[row], self.row_end(index, row));
                let (from, to) = (start_all.max(start), end_all.min(end));
                if from >= to {
                    continue;
                }
                let x1 = self.x_in_row(index, row, from);
                let x2 = self.x_in_row(index, row, to);
                let top = segment.top + self.line_height * row as f32;
                rects.push(Bounds::from_corners(
                    self.bounds.origin + point(x1, top),
                    self.bounds.origin + point(x2, top + self.line_height),
                ));
            }
        }
        rects
    }

    fn offset_at_source(&self, position: Point<Pixels>) -> usize {
        let local = position - self.bounds.origin;
        let index = self.segments.iter().rposition(|s| s.top <= local.y).unwrap_or(0);
        let segment = &self.segments[index];
        let row = ((local.y - segment.top) / self.line_height).floor().max(0.) as usize;
        let row = row.min(segment.rows.len().saturating_sub(1));
        let row_y = self.line_height * (row as f32 + 0.5);
        let rel = self.lines[index]
            .closest_index_for_position(point(local.x.max(px(0.)), row_y), self.line_height)
            .unwrap_or_else(|i| i);
        let d_off = (segment.start + rel).min(self.display_len());
        self.display_to_source(d_off)
    }
}

struct BlockEditState {
    range: Range<usize>,
    wrap_newlines: bool,
    label: &'static str,
    input: Entity<TextareaState>,
    _sub: Subscription,
}

fn edit_matches_block(edit_range: &Range<usize>, block_range: &Range<usize>) -> bool {
    edit_range.start == block_range.start
        || (block_range.start >= edit_range.start
            && block_range.end <= edit_range.end
            && block_range.start < block_range.end)
}

type TokenizedLine = (Range<usize>, Vec<SyntaxToken>);

pub struct LatexEditor {
    pub state: LatexBufferState,
    pub mode: LatexViewMode,
    pub is_tex: bool,
    pub root_path: String,
    pub relative_path: String,
    pub focus: FocusHandle,
    scroll: ScrollHandle,
    selecting: bool,
    reveal: Option<Reveal>,
    marked: Option<Range<usize>>,
    layouts: Vec<LineLayout>,
    row_anchors: Vec<RowAnchor>,
    secondary_row_anchors: Vec<RowAnchor>,
    source_metrics: ModeMetrics,
    visual_metrics: ModeMetrics,
    last_scale: f32,
    mode_transition: Option<ModeTransition>,
    swipe: Option<LiveSwipe>,
    swipe_pending: Option<(f32, Instant)>,
    touch_scroll_active: bool,
    vertical_scroll_lock_until: Option<Instant>,
    swipe_cooldown_until: Option<Instant>,
    cached_tokens: (u64, Vec<TokenizedLine>),
    cached_visual: (u64, VisualDoc),
    editing_block: Option<BlockEditState>,
    pending_inline_math_edit: Option<usize>,
    selection_menu_open: bool,
    hovering_reference: bool,
    ctrl_held: bool,
    scroll_corners: (f32, f32),
}

impl EventEmitter<LatexEditorEvent> for LatexEditor {}

impl Focusable for LatexEditor {
    fn focus_handle(&self, _: &App) -> FocusHandle {
        self.focus.clone()
    }
}

impl LatexEditor {
    pub fn new(text: String, is_tex: bool, root_path: String, relative_path: String, cx: &mut Context<Self>) -> Self {
        let mode = if is_tex { LatexViewMode::Visual } else { LatexViewMode::Source };
        let mut state = LatexBufferState::new(text);
        if is_tex {
            let doc = parse_visual(&state.text);
            let initial_pos = doc
                .blocks
                .iter()
                .find_map(VisualBlock::content_range)
                .map(|r| r.start)
                .or_else(|| doc.title.as_ref().map(|(r, _)| r.start))
                .or_else(|| {
                    state
                        .text
                        .find("\\begin{document}")
                        .map(|p| state.text[p..].find('\n').map_or(state.text.len(), |n| p + n + 1))
                })
                .unwrap_or(0);
            state.set_cursor(initial_pos);
        }
        Self {
            state,
            mode,
            is_tex,
            root_path,
            relative_path,
            focus: cx.focus_handle(),
            scroll: ScrollHandle::new(),
            selecting: false,
            reveal: None,
            marked: None,
            layouts: Vec::new(),
            row_anchors: Vec::new(),
            secondary_row_anchors: Vec::new(),
            source_metrics: ModeMetrics::default(),
            visual_metrics: ModeMetrics::default(),
            last_scale: 1.0,
            mode_transition: None,
            swipe: None,
            swipe_pending: None,
            touch_scroll_active: false,
            vertical_scroll_lock_until: None,
            swipe_cooldown_until: None,
            cached_tokens: (u64::MAX, Vec::new()),
            cached_visual: (u64::MAX, VisualDoc::default()),
            editing_block: None,
            pending_inline_math_edit: None,
            selection_menu_open: false,
            hovering_reference: false,
            ctrl_held: false,
            scroll_corners: (RADIUS_PANE, 0.0),
        }
    }

    pub fn focus(&self, window: &mut Window, cx: &mut Context<Self>) {
        window.focus(&self.focus, cx);
    }

    pub fn set_mode(&mut self, mode: LatexViewMode, cx: &mut Context<Self>) {
        let next = if !self.is_tex { LatexViewMode::Source } else { mode };
        self.swipe = None;
        self.swipe_pending = None;
        if self.mode != next {
            self.commit_mode_switch(next, 0.0, cx);
        }
    }

    fn commit_mode_switch(&mut self, next: LatexViewMode, start_progress: f32, cx: &mut Context<Self>) {
        let outgoing_mode = self.mode;
        let outgoing_scroll_y = (-f32::from(self.scroll.offset().y)).max(0.0);
        let outgoing_corners = super::scroll_handle_corner_radii(&self.scroll);
        let viewport_width = f32::from(self.scroll.bounds().size.width);
        self.cache_current_mode_metrics();
        let span = self.visible_line_span();
        self.mode = next;
        self.editing_block = None;
        self.pending_inline_math_edit = None;
        self.hovering_reference = false;
        self.clear_selection_menu(cx);
        self.mode_transition = (viewport_width > 0.0 && start_progress < 0.995).then(|| ModeTransition {
            started_at: Instant::now(),
            duration_secs: transition_duration_secs(start_progress, 1.0),
            from_progress: start_progress,
            to_progress: 1.0,
            secondary_mode: outgoing_mode,
            secondary_scroll_y: outgoing_scroll_y,
            secondary_corners: outgoing_corners,
            viewport_width,
            snapping_back: false,
        });
        if let Some((top_line, bottom_line)) = span {
            self.apply_immediate_mode_scroll(next, top_line, bottom_line);
            self.reveal = Some(Reveal::LineSpan(top_line, bottom_line));
        } else {
            self.reveal = None;
        }
        cx.emit(LatexEditorEvent::ModeChanged);
        cx.notify();
    }

    fn start_swipe(&mut self, drag_px: f32, has_touch_phase: bool, cx: &mut Context<Self>) {
        let viewport_width = f32::from(self.scroll.bounds().size.width);
        if viewport_width <= 0.0 {
            return;
        }
        let target_mode =
            if self.mode == LatexViewMode::Source { LatexViewMode::Visual } else { LatexViewMode::Source };
        self.cache_current_mode_metrics();
        let span = self.visible_line_span();
        let anchor_scroll_y = self.scroll.offset().y;
        let (preview_scroll_y, preview_corners) = span
            .and_then(|(top, bottom)| self.estimate_target_scroll(target_mode, top, bottom))
            .map(|(y, max_y)| (y, super::scroll_edge_corner_radii(y, max_y, true)))
            .unwrap_or_else(|| ((-f32::from(anchor_scroll_y)).max(0.0), (RADIUS_PANE, 0.0)));
        self.clear_selection_menu(cx);
        self.hovering_reference = false;
        let now = Instant::now();
        self.swipe = Some(LiveSwipe {
            target_mode,
            drag_px: drag_px.clamp(0.0, viewport_width),
            viewport_width,
            anchor_scroll_y,
            preview_scroll_y,
            preview_corners,
            velocity_px_s: 0.0,
            last_event_at: now,
            has_touch_phase,
        });
    }

    fn snap_back_swipe(&mut self, cx: &mut Context<Self>) {
        let Some(swipe) = self.swipe.take() else {
            return;
        };
        let now = Instant::now();
        self.swipe_cooldown_until = Some(now + Duration::from_millis(80));
        let start_p = (swipe.drag_px / swipe.viewport_width).clamp(0.0, 1.0);
        if start_p > 0.005 && !cx.reduce_motion() && swipe.viewport_width > 0.0 {
            self.mode_transition = Some(ModeTransition {
                started_at: now,
                duration_secs: transition_duration_secs(start_p, 0.0),
                from_progress: start_p,
                to_progress: 0.0,
                secondary_mode: swipe.target_mode,
                secondary_scroll_y: swipe.preview_scroll_y,
                secondary_corners: swipe.preview_corners,
                viewport_width: swipe.viewport_width,
                snapping_back: true,
            });
        }
        cx.notify();
    }

    fn finish_swipe(&mut self, cx: &mut Context<Self>) {
        let Some((target_mode, drag_px, viewport_width, velocity_px_s)) =
            self.swipe.as_ref().map(|s| (s.target_mode, s.drag_px, s.viewport_width, s.velocity_px_s))
        else {
            return;
        };
        if should_commit_swipe(drag_px, viewport_width, velocity_px_s) {
            self.swipe = None;
            let start_p = (drag_px / viewport_width).clamp(0.0, 1.0);
            self.swipe_cooldown_until = Some(Instant::now() + Duration::from_millis(SWIPE_COOLDOWN_MS));
            self.commit_mode_switch(target_mode, start_p, cx);
        } else {
            self.snap_back_swipe(cx);
        }
    }

    fn on_scroll_event(&mut self, event: &ScrollEvent, _window: &mut Window, cx: &mut Context<Self>) {
        match event.touch_phase {
            TouchPhase::Started => self.touch_scroll_active = true,
            TouchPhase::Ended | TouchPhase::Cancelled => self.touch_scroll_active = false,
            TouchPhase::Moved => {}
        }
        cx.notify();
        if event.touch_phase == TouchPhase::Cancelled {
            self.swipe_pending = None;
            if self.swipe.is_some() {
                self.snap_back_swipe(cx);
            }
            return;
        }
        if event.touch_phase == TouchPhase::Ended {
            self.swipe_pending = None;
            if self.swipe.is_some() {
                self.finish_swipe(cx);
            }
            return;
        }
        if !self.is_tex
            || self.editing_block.is_some()
            || self.mode_transition.is_some()
            || event.modifiers.control
            || event.modifiers.platform
            || event.modifiers.alt
            || event.modifiers.shift
        {
            self.swipe_pending = None;
            return;
        }
        let delta = event.delta.pixel_delta(px(22.0 * self.last_scale.max(0.5)));
        let dx = f32::from(delta.x);
        let dy = f32::from(delta.y);
        let now = Instant::now();
        let signed_dx = if self.mode == LatexViewMode::Source { -dx } else { dx };
        if let Some(swipe) = self.swipe.as_mut() {
            self.scroll.set_offset(point(px(0.), swipe.anchor_scroll_y));
            swipe.has_touch_phase |= self.touch_scroll_active;
            let dt = now.duration_since(swipe.last_event_at).as_secs_f32().clamp(0.004, 0.1);
            let inst_v = signed_dx / dt;
            if swipe.velocity_px_s * inst_v < 0.0 {
                swipe.velocity_px_s = swipe.velocity_px_s * 0.25 + inst_v * 0.75;
            } else {
                swipe.velocity_px_s = swipe.velocity_px_s * 0.55 + inst_v * 0.45;
            }
            swipe.drag_px = (swipe.drag_px + signed_dx).clamp(0.0, swipe.viewport_width);
            swipe.last_event_at = now;
            return;
        }
        if self.swipe_cooldown_until.is_some_and(|until| now < until) && event.touch_phase != TouchPhase::Started {
            return;
        }
        if dy.abs() > dx.abs() * 1.25 && dy.abs() > 1.5 {
            self.vertical_scroll_lock_until = Some(now + Duration::from_millis(SWIPE_VERTICAL_LOCK_MS));
            self.swipe_pending = None;
            return;
        }
        if self.vertical_scroll_lock_until.is_some_and(|until| now < until) && event.touch_phase != TouchPhase::Started
        {
            return;
        }
        if !(dx.abs() > dy.abs() * 1.5 && signed_dx > 0.5) {
            if dx.abs() > 0.5 && signed_dx < 0.0 {
                self.swipe_pending = None;
            }
            return;
        }
        let acc = match self.swipe_pending {
            Some((prev, prev_at)) if now.duration_since(prev_at).as_millis() <= 120 => prev + signed_dx,
            _ => signed_dx,
        };
        if acc >= SWIPE_ACTIVATION_PX {
            self.swipe_pending = None;
            self.start_swipe(acc, self.touch_scroll_active, cx);
        } else {
            self.swipe_pending = Some((acc, now));
        }
    }

    fn cache_current_mode_metrics(&mut self) {
        let viewport = self.scroll.bounds();
        if viewport.size.height <= px(0.) || self.row_anchors.is_empty() {
            return;
        }
        let base = viewport.top() + self.scroll.offset().y;
        let rows = self
            .row_anchors
            .iter()
            .map(|a| CachedRow {
                line_start: a.line_start,
                line_end: a.line_end,
                content_top: f32::from(a.bounds.top() - base),
                content_bottom: f32::from(a.bounds.bottom() - base),
            })
            .collect();
        let metrics = ModeMetrics {
            version: self.state.version,
            viewport_width: f32::from(viewport.size.width).round() as i32,
            max_scroll: f32::from(self.scroll.max_offset().y).max(0.0),
            rows,
        };
        if self.mode == LatexViewMode::Source {
            self.source_metrics = metrics;
        } else {
            self.visual_metrics = metrics;
        }
    }

    fn visible_line_span(&self) -> Option<(usize, usize)> {
        let viewport = self.scroll.bounds();
        let rows: Vec<(usize, usize, f32, f32)> = self
            .row_anchors
            .iter()
            .map(|a| (a.line_start, a.line_end, f32::from(a.bounds.top()), f32::from(a.bounds.bottom())))
            .collect();
        visible_line_span_in_viewport(&rows, f32::from(viewport.top()), f32::from(viewport.bottom()))
    }

    fn estimate_target_scroll(&self, next: LatexViewMode, top_line: usize, bottom_line: usize) -> Option<(f32, f32)> {
        let viewport = self.scroll.bounds();
        if viewport.size.height <= px(0.) {
            return None;
        }
        let viewport_h = f32::from(viewport.size.height);
        let viewport_w = f32::from(viewport.size.width).round() as i32;
        let metrics = if next == LatexViewMode::Source { &self.source_metrics } else { &self.visual_metrics };
        let cache_fresh =
            !metrics.rows.is_empty() && metrics.version == self.state.version && metrics.viewport_width == viewport_w;
        if cache_fresh {
            let rows: Vec<(usize, usize, f32, f32)> =
                metrics.rows.iter().map(|r| (r.line_start, r.line_end, r.content_top, r.content_bottom)).collect();
            centered_scroll_for_span(&rows, top_line, bottom_line, viewport_h, metrics.max_scroll)
                .map(|y| (y, metrics.max_scroll))
        } else if next == LatexViewMode::Source {
            let scale = self.last_scale.max(0.5);
            let line_h = 22.0 * scale;
            let top_pad = 14.0 * scale;
            let bottom_pad = 80.0 * scale;
            let line_count = self.state.text.bytes().filter(|&b| b == b'\n').count() + 1;
            let y_top = top_pad + top_line.saturating_sub(1) as f32 * line_h;
            let y_bottom = top_pad + bottom_line.max(top_line) as f32 * line_h;
            let est_max = (top_pad + bottom_pad + line_count as f32 * line_h - viewport_h).max(0.0);
            Some((((y_top + y_bottom) * 0.5 - viewport_h * 0.5).clamp(0.0, est_max), est_max))
        } else if !metrics.rows.is_empty() {
            let rows: Vec<(usize, usize, f32, f32)> =
                metrics.rows.iter().map(|r| (r.line_start, r.line_end, r.content_top, r.content_bottom)).collect();
            centered_scroll_for_span(&rows, top_line, bottom_line, viewport_h, metrics.max_scroll)
                .map(|y| (y, metrics.max_scroll))
        } else {
            None
        }
    }

    fn apply_immediate_mode_scroll(&mut self, next: LatexViewMode, top_line: usize, bottom_line: usize) {
        if let Some((target_y, _)) = self.estimate_target_scroll(next, top_line, bottom_line) {
            self.scroll.set_offset(point(px(0.), px(-target_y)));
            self.scroll_corners = super::scroll_handle_corner_radii(&self.scroll);
        }
    }

    fn scroll_span_centered(&self, top_line: usize, bottom_line: usize) -> ScrollAlign {
        let viewport = self.scroll.bounds();
        if viewport.size.height <= px(0.) {
            return ScrollAlign::NotReady;
        }
        let base = viewport.top() + self.scroll.offset().y;
        let rows: Vec<(usize, usize, f32, f32)> = self
            .row_anchors
            .iter()
            .map(|a| (a.line_start, a.line_end, f32::from(a.bounds.top() - base), f32::from(a.bounds.bottom() - base)))
            .collect();
        let Some(target_y) = centered_scroll_for_span(
            &rows,
            top_line,
            bottom_line,
            f32::from(viewport.size.height),
            f32::from(self.scroll.max_offset().y),
        ) else {
            return ScrollAlign::AlreadyAligned;
        };
        if (target_y - (-f32::from(self.scroll.offset().y))).abs() <= 0.5 {
            ScrollAlign::AlreadyAligned
        } else {
            self.scroll.set_offset(point(px(0.), px(-target_y)));
            ScrollAlign::Scrolled
        }
    }

    pub fn clear_selection_menu(&mut self, cx: &mut Context<Self>) {
        if self.selection_menu_open {
            self.selection_menu_open = false;
            cx.emit(LatexEditorEvent::SelectionMenuChanged(None));
        }
    }

    pub fn reveal(&mut self, offset: usize, cx: &mut Context<Self>) {
        self.reveal = Some(Reveal::Center(self.state.clamp(offset)));
        cx.notify();
    }

    pub fn reveal_near(&mut self, offset: usize, cx: &mut Context<Self>) {
        let clamped = self.state.clamp(offset);
        if self.mode != LatexViewMode::Visual {
            self.state.set_cursor(clamped);
            self.reveal(clamped, cx);
            return;
        }
        let doc = self.ensure_visual();
        let mut ranges: Vec<Range<usize>> = Vec::new();
        if let Some((title_range, _)) = &doc.title {
            ranges.push(title_range.clone());
        }
        for block in &doc.blocks {
            if let Some(range) = block.content_range() {
                ranges.push(range);
            }
        }
        let target = if ranges.iter().any(|r| clamped >= r.start && clamped <= r.end) {
            clamped
        } else {
            ranges
                .iter()
                .filter(|r| r.start <= clamped)
                .max_by_key(|r| r.start)
                .or_else(|| ranges.iter().filter(|r| r.start > clamped).min_by_key(|r| r.start))
                .map_or(clamped, |r| r.start)
        };
        self.state.set_cursor(target);
        self.reveal(target, cx);
    }

    pub fn reload_from_disk(&mut self, content: String, cx: &mut Context<Self>) {
        let cursor = self.state.head.min(content.len());
        self.state = LatexBufferState::new(content);
        self.state.set_cursor(cursor);
        self.cached_tokens = (u64::MAX, Vec::new());
        self.cached_visual = (u64::MAX, VisualDoc::default());
        self.editing_block = None;
        self.hovering_reference = false;
        self.clear_selection_menu(cx);
        cx.notify();
    }

    pub fn update_state(&mut self, cx: &mut Context<Self>, change: impl FnOnce(&mut LatexBufferState)) {
        let version = self.state.version;
        let highlights = self.state.highlights.clone();
        let active = self.state.active.clone();
        change(&mut self.state);
        self.report(version, highlights, active, cx);
        cx.notify();
    }

    pub fn insert_or_replace_ref(
        &mut self,
        label_insert: Option<(usize, String)>,
        mut target: Range<usize>,
        replace: bool,
        label: &str,
        cx: &mut Context<Self>,
    ) {
        let version = self.state.version;
        let highlights = self.state.highlights.clone();
        let active = self.state.active.clone();
        if let Some((raw_offset, insertion)) = label_insert {
            let offset = self.state.text.floor_char_boundary(raw_offset.min(self.state.text.len()));
            if self.state.replace_range(offset..offset, &insertion) {
                let delta = insertion.len();
                if offset <= target.start {
                    target.start += delta;
                    target.end += delta;
                } else if offset <= target.end {
                    target.end += delta;
                }
            }
        }
        let max_len = self.state.text.len();
        let clamped_start = self.state.text.floor_char_boundary(target.start.min(max_len));
        let clamped_end = self.state.text.floor_char_boundary(target.end.min(max_len)).max(clamped_start);
        if replace {
            let replacement = format!("\\ref{{{label}}}");
            self.state.replace_range(clamped_start..clamped_end, &replacement);
        } else {
            let insertion = crate::latex::sections::format_aside_ref(&self.state.text, clamped_end, label);
            self.state.replace_range(clamped_end..clamped_end, &insertion);
        }
        self.editing_block = None;
        self.clear_selection_menu(cx);
        self.reveal = Some(Reveal::Cursor);
        self.report(version, highlights, active, cx);
        cx.notify();
    }

    pub fn command(&mut self, cx: &mut Context<Self>, change: impl FnOnce(&mut LatexBufferState) -> bool) {
        self.run_command(cx, true, change);
    }

    pub fn command_keeping_selection_menu(
        &mut self,
        cx: &mut Context<Self>,
        change: impl FnOnce(&mut LatexBufferState) -> bool,
    ) {
        self.run_command(cx, false, change);
    }

    fn run_command(
        &mut self,
        cx: &mut Context<Self>,
        clear_menu: bool,
        change: impl FnOnce(&mut LatexBufferState) -> bool,
    ) {
        let version = self.state.version;
        let highlights = self.state.highlights.clone();
        let active = self.state.active.clone();
        let changed = change(&mut self.state);
        if changed {
            self.editing_block = None;
            if clear_menu {
                self.clear_selection_menu(cx);
            }
            self.reveal = Some(Reveal::Cursor);
        }
        self.report(version, highlights, active, cx);
        cx.notify();
    }

    fn run(&mut self, cx: &mut Context<Self>, change: impl FnOnce(&mut LatexBufferState)) {
        let version = self.state.version;
        let highlights = self.state.highlights.clone();
        let active = self.state.active.clone();
        change(&mut self.state);
        self.clear_selection_menu(cx);
        self.reveal = Some(Reveal::Cursor);
        self.report(version, highlights, active, cx);
        cx.notify();
    }

    fn report(
        &mut self,
        version: u64,
        highlights: Vec<crate::latex::buffer::LatexHighlight>,
        active: Option<String>,
        cx: &mut Context<Self>,
    ) {
        if self.state.version != version {
            cx.emit(LatexEditorEvent::Changed);
        }
        if self.state.highlights != highlights || self.state.active != active {
            cx.emit(LatexEditorEvent::HighlightsChanged);
        }
    }

    fn ensure_tokens(&mut self) -> &[(Range<usize>, Vec<SyntaxToken>)] {
        if self.cached_tokens.0 != self.state.version {
            let lines = tokenize_lines(&self.state.text);
            self.cached_tokens = (self.state.version, lines);
        }
        &self.cached_tokens.1
    }

    fn ensure_visual(&mut self) -> &VisualDoc {
        if self.cached_visual.0 != self.state.version {
            let doc = parse_visual(&self.state.text);
            self.cached_visual = (self.state.version, doc);
        }
        &self.cached_visual.1
    }

    fn offset_for_point(&self, position: Point<Pixels>) -> Option<usize> {
        if self.layouts.is_empty() {
            return None;
        }
        if let Some(layout) = self.layouts.iter().find(|l| l.bounds.contains(&position)) {
            return Some(layout.offset_at_source(position));
        }
        let closest = self.layouts.iter().min_by(|a, b| {
            let dy = |bounds: Bounds<Pixels>| {
                if position.y < bounds.top() {
                    bounds.top() - position.y
                } else if position.y > bounds.bottom() {
                    position.y - bounds.bottom()
                } else {
                    px(0.)
                }
            };
            dy(a.bounds).partial_cmp(&dy(b.bounds)).unwrap_or(std::cmp::Ordering::Equal)
        })?;
        Some(closest.offset_at_source(position))
    }

    fn selection_anchor_point(&self) -> Option<Point<Pixels>> {
        if self.state.is_collapsed() {
            return None;
        }
        let (sel_start, sel_end) = self.state.selection();
        for layout in &self.layouts {
            if layout.src_end <= sel_start || layout.src_start >= sel_end {
                continue;
            }
            let d_from = layout.source_to_display(sel_start.max(layout.src_start));
            let d_to = layout.source_to_display(sel_end.min(layout.src_end));
            if let Some(rect) = layout.rects_display(d_from..d_to).into_iter().next() {
                return Some(point(rect.origin.x, rect.origin.y));
            }
            let caret = layout.caret_display(d_from);
            return Some(point(caret.origin.x, caret.origin.y));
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
        cx.emit(LatexEditorEvent::SelectionMenuChanged(Some(anchor)));
    }

    fn caret_bounds(&self, src_offset: usize) -> Option<Bounds<Pixels>> {
        let layout = self.layouts.iter().find(|l| src_offset >= l.src_start && src_offset <= l.src_end)?;
        Some(layout.caret_display(layout.source_to_display(src_offset)))
    }

    fn visual_inline_math_at(&self, position: Point<Pixels>) -> Option<InlineMathSpan> {
        if self.mode != LatexViewMode::Visual {
            return None;
        }
        for layout in &self.layouts {
            if !layout.bounds.contains(&position) {
                continue;
            }
            let Some(visual) = &layout.visual else {
                continue;
            };
            for span in &visual.inline_math {
                if layout.rects_display(span.display_range.clone()).iter().any(|rect| rect.contains(&position)) {
                    return Some(span.clone());
                }
            }
        }
        None
    }

    fn visual_reference_span_at(&self, position: Point<Pixels>) -> Option<(VisualReferenceSpan, Bounds<Pixels>)> {
        if self.mode != LatexViewMode::Visual {
            return None;
        }
        for layout in &self.layouts {
            if !layout.bounds.contains(&position) {
                continue;
            }
            let Some(visual) = &layout.visual else {
                continue;
            };
            for span in &visual.references {
                if let Some(rect) =
                    layout.rects_display(span.display_range.clone()).into_iter().find(|rect| rect.contains(&position))
                {
                    return Some((span.clone(), rect));
                }
            }
        }
        None
    }

    fn visual_reference_at(&self, position: Point<Pixels>) -> Option<VisualReferenceKind> {
        self.visual_reference_span_at(position).map(|(span, _)| span.kind)
    }

    fn scroll_into_view(&self, caret: Bounds<Pixels>, center: bool, window: &Window) -> bool {
        let viewport = self.scroll.bounds();
        if viewport.size.height <= px(0.) {
            return false;
        }
        let margin = px(28.);
        let mut offset = self.scroll.offset();
        let top_in_view = caret.top() - viewport.top();
        let bottom_in_view = caret.bottom() - viewport.top();
        if center {
            let target = viewport.size.height / 2. - caret.size.height / 2.;
            offset.y += target - top_in_view;
        } else if top_in_view < margin {
            offset.y += margin - top_in_view;
        } else if bottom_in_view > viewport.size.height - margin {
            offset.y -= bottom_in_view - (viewport.size.height - margin);
        } else {
            return true;
        }
        let max_offset = self.scroll.max_offset().y;
        offset.y = offset.y.clamp(-max_offset, px(0.));
        if offset != self.scroll.offset() {
            self.scroll.set_offset(offset);
            let _ = window;
        }
        true
    }

    fn move_vertically(&mut self, delta: isize, extend: bool, cx: &mut Context<Self>) {
        let Some(caret) = self.caret_bounds(self.state.head) else { return };
        let line_h = self.layouts.first().map_or(px(22.), |l| l.line_height);
        let target = point(caret.origin.x, caret.origin.y + line_h * (delta as f32) + line_h / 2.);
        let target_offset = if let Some(off) = self.offset_for_point(target) {
            off
        } else if delta < 0 {
            0
        } else {
            self.state.text.len()
        };
        self.run(cx, |s| s.move_head(target_offset, extend));
    }

    fn line_edge(&mut self, end: bool, extend: bool, cx: &mut Context<Self>) {
        let range = self.state.line_range_at(self.state.head);
        let target = if end { range.end } else { range.start };
        self.run(cx, |s| s.move_head(target, extend));
    }

    fn start_block_edit(
        &mut self,
        range: Range<usize>,
        wrap_newlines: bool,
        label: &'static str,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        if self.state.read_only || range.end > self.state.text.len() || range.start > range.end {
            return;
        }
        let initial = if wrap_newlines {
            self.state.text[range.clone()].trim().to_owned()
        } else {
            self.state.text[range.clone()].to_owned()
        };
        let (min_rows, max_rows) = if wrap_newlines { (1, 8) } else { (4, 16) };
        let input = cx.new(|cx| TextareaState::new(window, cx).auto_grow(min_rows, max_rows).default_value(initial));
        let sub = cx.subscribe_in(&input, window, |this, entity, event: &InputEvent, _, cx| {
            if matches!(event, InputEvent::Change) {
                let new_src = entity.read(cx).value().to_string();
                let Some((range, wrap_newlines)) =
                    this.editing_block.as_ref().map(|e| (e.range.clone(), e.wrap_newlines))
                else {
                    return;
                };
                let replacement = if wrap_newlines { format!("\n{new_src}\n") } else { new_src };
                let version = this.state.version;
                let highlights = this.state.highlights.clone();
                let active = this.state.active.clone();
                if this.state.replace_range(range.clone(), &replacement) {
                    if let Some(edit) = this.editing_block.as_mut() {
                        edit.range = range.start..range.start + replacement.len();
                    }
                    this.report(version, highlights, active, cx);
                    cx.notify();
                }
            }
        });
        input.update(cx, |s, cx| s.focus(window, cx));
        self.editing_block = Some(BlockEditState { range, wrap_newlines, label, input, _sub: sub });
        cx.notify();
    }

    fn on_mouse_down(&mut self, event: &MouseDownEvent, window: &mut Window, cx: &mut Context<Self>) {
        self.focus(window, cx);
        self.editing_block = None;
        self.clear_selection_menu(cx);
        self.pending_inline_math_edit = None;
        if self.mode == LatexViewMode::Visual
            && event.click_count == 1
            && (event.modifiers.control || event.modifiers.platform)
            && let Some(reference) = self.visual_reference_at(event.position)
        {
            self.selecting = false;
            self.hovering_reference = false;
            cx.emit(LatexEditorEvent::ReferenceClicked(reference));
            cx.notify();
            return;
        }
        if self.mode == LatexViewMode::Visual
            && event.click_count == 1
            && !self.state.read_only
            && !event.modifiers.shift
            && !(event.modifiers.control || event.modifiers.platform)
            && let Some((span, rect)) = self.visual_reference_span_at(event.position)
            && let VisualReferenceKind::Ref { label } = span.kind
        {
            self.selecting = false;
            self.selection_menu_open = true;
            cx.emit(LatexEditorEvent::RefEditRequested {
                source_range: span.source_range,
                current_label: label,
                position: point(rect.origin.x, rect.origin.y - px(6.)),
            });
            cx.notify();
            return;
        }
        if self.mode == LatexViewMode::Visual
            && !self.state.read_only
            && !event.modifiers.shift
            && !(event.modifiers.control || event.modifiers.platform)
            && let Some(span) = self.visual_inline_math_at(event.position)
        {
            let already_editing =
                self.state.head > span.full_source_range.start && self.state.head < span.full_source_range.end;
            if !already_editing {
                if event.click_count >= 2 {
                    self.state.set_selection(span.inner_source_range.start, span.inner_source_range.end);
                    self.selecting = false;
                    cx.notify();
                    return;
                }
                if event.click_count == 1 {
                    self.pending_inline_math_edit = Some(span.inner_source_range.end);
                }
            }
        }
        let Some(pos) = self.offset_for_point(event.position) else {
            cx.notify();
            return;
        };
        self.selecting = true;
        self.marked = None;
        match event.click_count {
            2 => {
                let (s, e) = self.state.word_at(pos);
                self.state.set_selection(s, e);
                self.selecting = false;
                self.emit_selection_menu_if_needed(event.position, cx);
            }
            count if count >= 3 => {
                let line = self.state.line_range_at(pos);
                self.state.set_selection(line.start, line.end);
                self.selecting = false;
                self.emit_selection_menu_if_needed(event.position, cx);
            }
            _ => {
                self.state.move_head(pos, event.modifiers.shift);
                if !event.modifiers.shift
                    && let Some(highlight) = self.state.highlight_at(pos)
                {
                    cx.emit(LatexEditorEvent::IssueClicked(highlight.id.clone()));
                }
            }
        }
        cx.notify();
    }

    fn update_reference_hover(&mut self, position: Point<Pixels>, cx: &mut Context<Self>) -> bool {
        let hovering = !self.selecting
            && self.mode == LatexViewMode::Visual
            && self.ctrl_held
            && self.scroll.bounds().contains(&position)
            && self.visual_reference_at(position).is_some();
        if hovering != self.hovering_reference {
            self.hovering_reference = hovering;
            cx.notify();
            return true;
        }
        false
    }

    pub fn sync_modifiers(&mut self, modifiers: Modifiers, window: &mut Window, cx: &mut Context<Self>) {
        self.ctrl_held = modifiers.control || modifiers.platform;
        if self.update_reference_hover(window.mouse_position(), cx) {
            window.refresh();
        }
    }

    fn on_mouse_move(&mut self, event: &MouseMoveEvent, _: &mut Window, cx: &mut Context<Self>) {
        self.ctrl_held = event.modifiers.control || event.modifiers.platform;
        if !self.selecting {
            let _ = self.update_reference_hover(event.position, cx);
            return;
        }
        if event.pressed_button != Some(MouseButton::Left) {
            return;
        }
        if let Some(pos) = self.offset_for_point(event.position)
            && pos != self.state.head
        {
            self.state.move_head(pos, true);
            self.reveal = Some(Reveal::Cursor);
            cx.notify();
        }
    }

    fn on_mouse_up(&mut self, position: Point<Pixels>, cx: &mut Context<Self>) {
        let pending_math = self.pending_inline_math_edit.take();
        if self.selecting {
            self.selecting = false;
            if !self.state.is_collapsed() {
                self.emit_selection_menu_if_needed(position, cx);
            } else if let Some(edit_pos) = pending_math {
                self.state.set_cursor(edit_pos);
            }
            cx.notify();
        }
    }

    fn utf16_to_byte(&self, utf16: usize) -> usize {
        let mut units = 0usize;
        for (idx, ch) in self.state.text.char_indices() {
            if units >= utf16 {
                return idx;
            }
            units += ch.len_utf16();
        }
        self.state.text.len()
    }

    fn byte_to_utf16(&self, byte_off: usize) -> usize {
        let clamped = self.state.clamp(byte_off);
        self.state.text[..clamped].encode_utf16().count()
    }

    fn backspace(&mut self, _: &Backspace, _: &mut Window, cx: &mut Context<Self>) {
        if self.mode == LatexViewMode::Visual {
            self.run(cx, |s| _ = s.visual_backspace(false));
        } else {
            self.run(cx, |s| _ = s.backspace(false));
        }
    }
    fn backspace_word(&mut self, _: &BackspaceWord, _: &mut Window, cx: &mut Context<Self>) {
        if self.mode == LatexViewMode::Visual {
            self.run(cx, |s| _ = s.visual_backspace(true));
        } else {
            self.run(cx, |s| _ = s.backspace(true));
        }
    }
    fn delete(&mut self, _: &Delete, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| _ = s.delete(false));
    }
    fn delete_word(&mut self, _: &DeleteWord, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| _ = s.delete(true));
    }
    fn enter(&mut self, _: &Enter, _: &mut Window, cx: &mut Context<Self>) {
        if self.mode == LatexViewMode::Visual {
            self.run(cx, |s| _ = s.visual_enter());
        } else {
            self.run(cx, |s| _ = s.enter(true));
        }
    }
    fn indent(&mut self, _: &Indent, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| _ = s.indent());
    }
    fn outdent(&mut self, _: &Outdent, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| _ = s.outdent());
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
    fn page_up(&mut self, _: &PageUp, _: &mut Window, cx: &mut Context<Self>) {
        let rows = (self.scroll.bounds().size.height / px(22.)).floor().max(1.) as isize;
        self.move_vertically(-rows, false, cx);
    }
    fn page_down(&mut self, _: &PageDown, _: &mut Window, cx: &mut Context<Self>) {
        let rows = (self.scroll.bounds().size.height / px(22.)).floor().max(1.) as isize;
        self.move_vertically(rows, false, cx);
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
        self.run(cx, |s| s.move_head(0, false));
    }
    fn doc_end(&mut self, _: &DocEnd, _: &mut Window, cx: &mut Context<Self>) {
        let end = self.state.text.len();
        self.run(cx, |s| s.move_head(end, false));
    }
    fn select_doc_start(&mut self, _: &SelectDocStart, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| s.move_head(0, true));
    }
    fn select_doc_end(&mut self, _: &SelectDocEnd, _: &mut Window, cx: &mut Context<Self>) {
        let end = self.state.text.len();
        self.run(cx, |s| s.move_head(end, true));
    }
    fn select_all(&mut self, _: &SelectAll, _: &mut Window, cx: &mut Context<Self>) {
        self.state.select_all();
        self.clear_selection_menu(cx);
        cx.notify();
    }
    fn copy(&mut self, _: &Copy, _: &mut Window, cx: &mut Context<Self>) {
        if !self.state.is_collapsed() {
            cx.write_to_clipboard(ClipboardItem::new_string(self.state.selected_text().to_owned()));
        }
    }
    fn cut(&mut self, _: &Cut, _: &mut Window, cx: &mut Context<Self>) {
        if self.state.is_collapsed() || self.state.read_only {
            return;
        }
        cx.write_to_clipboard(ClipboardItem::new_string(self.state.selected_text().to_owned()));
        self.run(cx, |s| _ = s.backspace(false));
    }
    fn paste(&mut self, _: &Paste, _: &mut Window, cx: &mut Context<Self>) {
        if let Some(text) = cx.read_from_clipboard().and_then(|item| item.text()) {
            self.run(cx, |s| _ = s.insert_text(&text));
        }
    }
    fn undo(&mut self, _: &Undo, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| _ = s.undo());
    }
    fn redo(&mut self, _: &Redo, _: &mut Window, cx: &mut Context<Self>) {
        self.run(cx, |s| _ = s.redo());
    }
    fn bold(&mut self, _: &Bold, _: &mut Window, cx: &mut Context<Self>) {
        self.command(cx, |s| s.toggle_wrap("\\textbf{", "}"));
    }
    fn italic(&mut self, _: &Italic, _: &mut Window, cx: &mut Context<Self>) {
        self.command(cx, |s| s.toggle_wrap("\\textit{", "}"));
    }
    fn inline_math(&mut self, _: &InlineMath, _: &mut Window, cx: &mut Context<Self>) {
        self.command(cx, |s| s.toggle_wrap("$", "$"));
    }
    fn save(&mut self, _: &Save, _: &mut Window, cx: &mut Context<Self>) {
        cx.emit(LatexEditorEvent::SaveRequested);
    }
}

impl EntityInputHandler for LatexEditor {
    fn text_for_range(
        &mut self,
        range_utf16: Range<usize>,
        actual_range: &mut Option<Range<usize>>,
        _: &mut Window,
        _: &mut Context<Self>,
    ) -> Option<String> {
        let s = self.utf16_to_byte(range_utf16.start);
        let e = self.utf16_to_byte(range_utf16.end).max(s);
        *actual_range = Some(self.byte_to_utf16(s)..self.byte_to_utf16(e));
        Some(self.state.text[s..e].to_owned())
    }

    fn selected_text_range(&mut self, _: bool, _: &mut Window, _: &mut Context<Self>) -> Option<UTF16Selection> {
        let start = self.byte_to_utf16(self.state.anchor);
        let end = self.byte_to_utf16(self.state.head);
        Some(UTF16Selection { range: start.min(end)..start.max(end), reversed: end < start })
    }

    fn marked_text_range(&self, _: &mut Window, _: &mut Context<Self>) -> Option<Range<usize>> {
        self.marked.clone().map(|r| self.byte_to_utf16(r.start)..self.byte_to_utf16(r.end))
    }

    fn unmark_text(&mut self, _: &mut Window, _: &mut Context<Self>) {
        self.marked = None;
    }

    fn replace_text_in_range(
        &mut self,
        range_utf16: Option<Range<usize>>,
        new_text: &str,
        _: &mut Window,
        cx: &mut Context<Self>,
    ) {
        if self.state.read_only {
            return;
        }
        let target = range_utf16
            .map(|r| self.utf16_to_byte(r.start)..self.utf16_to_byte(r.end))
            .or_else(|| self.marked.take())
            .unwrap_or_else(|| {
                let (s, e) = self.state.selection();
                s..e
            });
        self.marked = None;
        self.run(cx, |s| {
            s.replace_range(target, new_text);
        });
    }

    fn replace_and_mark_text_in_range(
        &mut self,
        range_utf16: Option<Range<usize>>,
        new_text: &str,
        new_selected_range_utf16: Option<Range<usize>>,
        _: &mut Window,
        cx: &mut Context<Self>,
    ) {
        if self.state.read_only {
            return;
        }
        let target = range_utf16
            .map(|r| self.utf16_to_byte(r.start)..self.utf16_to_byte(r.end))
            .or_else(|| self.marked.take())
            .unwrap_or_else(|| {
                let (s, e) = self.state.selection();
                s..e
            });
        let start = self.state.clamp(target.start);
        let version = self.state.version;
        let highlights = self.state.highlights.clone();
        let active = self.state.active.clone();
        self.state.replace_range(target, new_text);
        self.marked = (!new_text.is_empty()).then_some(start..start + new_text.len());
        if let Some(sel) = new_selected_range_utf16 {
            let base = self.byte_to_utf16(start);
            let a = self.utf16_to_byte(base + sel.start);
            let h = self.utf16_to_byte(base + sel.end);
            self.state.set_selection(a, h);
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
        self.caret_bounds(self.utf16_to_byte(range.start))
    }

    fn character_index_for_point(
        &mut self,
        point: Point<Pixels>,
        _: &mut Window,
        _: &mut Context<Self>,
    ) -> Option<usize> {
        self.offset_for_point(point).map(|off| self.byte_to_utf16(off))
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

fn token_color(palette: &Palette, kind: TokenKind) -> Hsla {
    match kind {
        TokenKind::Plain => palette.text,
        TokenKind::Command => palette.accent,
        TokenKind::Environment => palette.status_warning,
        TokenKind::Brace | TokenKind::Bracket => palette.text_3,
        TokenKind::MathDelimiter => palette.grammar.ink,
        TokenKind::MathContent => palette.status_completed,
        TokenKind::Comment => palette.text_3,
        TokenKind::Reference => palette.status_running,
    }
}

fn source_line_runs(
    line: &str,
    line_start: usize,
    tokens: &[SyntaxToken],
    state: &LatexBufferState,
    palette: &Palette,
    mono: SharedString,
) -> Vec<TextRun> {
    let len = line.len();
    let mut cuts = vec![0usize, len];
    for tok in tokens {
        cuts.push(tok.start.min(len));
        cuts.push(tok.end.min(len));
    }
    let mut issues = Vec::new();
    for h in &state.highlights {
        if h.end > line_start && h.start < line_start + len {
            let s = h.start.saturating_sub(line_start).min(len);
            let e = h.end.saturating_sub(line_start).min(len);
            if s < e {
                cuts.push(s);
                cuts.push(e);
                issues.push((s..e, h.kind));
            }
        }
    }
    cuts.sort_unstable();
    cuts.dedup();
    let mut runs = Vec::new();
    for pair in cuts.windows(2) {
        let (s, e) = (pair[0], pair[1]);
        if s >= e {
            continue;
        }
        let kind = tokens.iter().find(|t| t.start <= s && s < t.end).map_or(TokenKind::Plain, |t| t.kind);
        let issue = issues.iter().find(|(r, _)| r.start <= s && s < r.end).map(|(_, k)| *k);
        let mut face = font(mono.clone());
        if kind == TokenKind::Comment {
            face.style = FontStyle::Italic;
        }
        let colors = issue.map(|k| issue_colors(palette, k));
        runs.push(TextRun {
            len: e - s,
            font: face,
            color: token_color(palette, kind),
            background_color: colors.map(|c| c.background),
            underline: issue.zip(colors).map(|(k, c)| UnderlineStyle {
                thickness: px(match k {
                    IssueType::Spelling => 1.5,
                    IssueType::Style => 1.,
                    _ => 2.,
                }),
                color: Some(c.ink),
                wavy: k == IssueType::Spelling,
            }),
            strikethrough: None,
        });
    }
    if runs.is_empty() {
        runs.push(TextRun {
            len: 0,
            font: font(mono),
            color: palette.text,
            background_color: None,
            underline: None,
            strikethrough: None,
        });
    }
    runs
}

fn visual_block_runs(
    visual: &VisualText,
    state: &LatexBufferState,
    palette: &Palette,
    serif: SharedString,
    mono: SharedString,
    base_bold: bool,
    base_color: Hsla,
) -> Vec<TextRun> {
    let len = visual.display.len();
    let mut cuts = vec![0usize, len];
    for run in &visual.runs {
        cuts.push(run.display_range.start.min(len));
        cuts.push(run.display_range.end.min(len));
    }
    let mut issues = Vec::new();
    for h in &state.highlights {
        if let Some(d_range) = visual.source_range_to_display(h.start..h.end) {
            cuts.push(d_range.start.min(len));
            cuts.push(d_range.end.min(len));
            issues.push((d_range, h.kind));
        }
    }
    cuts.sort_unstable();
    cuts.dedup();
    let mut runs = Vec::new();
    for pair in cuts.windows(2) {
        let (s, e) = (pair[0], pair[1]);
        if s >= e {
            continue;
        }
        let marks = visual
            .runs
            .iter()
            .find(|r| r.display_range.start <= s && s < r.display_range.end)
            .map_or(VisualMarks::NONE, |r| r.marks);
        let issue = issues.iter().find(|(r, _)| r.start <= s && s < r.end).map(|(_, k)| *k);
        let mut face = if marks.contains(VisualMarks::CODE) { font(mono.clone()) } else { font(serif.clone()) };
        if base_bold || marks.contains(VisualMarks::BOLD) {
            face.weight = FontWeight::BOLD;
        }
        if marks.contains(VisualMarks::ITALIC) {
            face.style = FontStyle::Italic;
        }
        let (mut color, mut bg) = (base_color, None);
        if marks.contains(VisualMarks::CITE) {
            color = palette.accent;
            bg = Some(fade(palette.accent, 0.14));
        } else if marks.contains(VisualMarks::REF) {
            color = palette.status_warning;
            bg = Some(fade(palette.status_warning, 0.14));
        } else if marks.contains(VisualMarks::CODE) {
            bg = Some(mix(palette.hover, palette.bg, 0.4));
        }
        let issue_c = issue.map(|k| issue_colors(palette, k));
        if let Some(c) = issue_c {
            bg = Some(c.background);
        }
        let underline = if let Some((k, c)) = issue.zip(issue_c) {
            Some(UnderlineStyle {
                thickness: px(match k {
                    IssueType::Spelling => 1.5,
                    IssueType::Style => 1.,
                    _ => 2.,
                }),
                color: Some(c.ink),
                wavy: k == IssueType::Spelling,
            })
        } else if marks.contains(VisualMarks::UNDERLINE) {
            Some(UnderlineStyle { thickness: px(1.), color: Some(color), wavy: false })
        } else {
            None
        };
        runs.push(TextRun {
            len: e - s,
            font: face,
            color,
            background_color: bg,
            underline,
            strikethrough: marks
                .contains(VisualMarks::STRIKE)
                .then(|| StrikethroughStyle { thickness: px(1.), color: Some(color) }),
        });
    }
    if runs.is_empty() {
        runs.push(TextRun {
            len: 0,
            font: font(serif),
            color: base_color,
            background_color: None,
            underline: None,
            strikethrough: None,
        });
    }
    runs
}

#[derive(Clone, Copy)]
struct PaintColors {
    selection: Hsla,
    caret: Hsla,
    outline: Hsla,
}

struct InlineMathOverlay {
    display_range: Range<usize>,
    rendered: Arc<crate::math::RenderedMath>,
    svg_w: f32,
    svg_h: f32,
    svg_baseline: f32,
    color: Hsla,
}

fn prepare_inline_math_visual(
    source: &str,
    visual: &VisualText,
    cursor: usize,
    font_size: f32,
    line_height: f32,
    color: Hsla,
) -> (VisualText, Vec<InlineMathOverlay>) {
    if visual.inline_math.is_empty() {
        return (visual.clone(), Vec::new());
    }
    let mut new_display = String::with_capacity(visual.display.len());
    let mut new_byte_map = Vec::with_capacity(visual.byte_map.len());
    let mut old_to_new = vec![0usize; visual.display.len() + 1];
    let mut new_inline_math = Vec::with_capacity(visual.inline_math.len());
    let mut overlays = Vec::with_capacity(visual.inline_math.len());
    let mut old_pos = 0usize;

    for span in &visual.inline_math {
        if span.display_range.start < old_pos || span.display_range.end > visual.display.len() {
            continue;
        }
        while old_pos < span.display_range.start {
            old_to_new[old_pos] = new_display.len();
            new_display.push(visual.display[old_pos..].chars().next().unwrap());
            let ch_len = new_display.chars().next_back().unwrap().len_utf8();
            for k in 0..ch_len {
                old_to_new[old_pos + k] = new_display.len() - ch_len + k;
                new_byte_map.push(visual.byte_map[old_pos + k]);
            }
            old_pos += ch_len;
        }

        let new_start = new_display.len();
        let editing_here = cursor > span.full_source_range.start && cursor < span.full_source_range.end;
        if editing_here && span.full_source_range.end <= source.len() {
            let mut src_pos = span.full_source_range.start;
            while src_pos < span.full_source_range.end {
                let ch = source[src_pos..span.full_source_range.end].chars().next().unwrap();
                let next_src = src_pos + ch.len_utf8();
                new_display.push(ch);
                for _ in 0..ch.len_utf8() {
                    new_byte_map.push((src_pos, next_src));
                }
                src_pos = next_src;
            }
        } else if let Ok(rendered) = crate::math::render(&span.tex, false) {
            let raw_w = rendered.width_em * font_size * 1.05;
            let raw_h = rendered.height_em * font_size * 1.05;
            let raw_base = rendered.baseline_em * font_size * 1.05;
            let max_h = line_height * 1.15;
            let fit = if raw_h > max_h && raw_h > 0.0 { max_h / raw_h } else { 1.0 };
            let svg_w = raw_w * fit;
            let svg_h = raw_h * fit;
            let svg_baseline = raw_base * fit;
            let nbsp_count = ((svg_w / (font_size * 0.24)).ceil() as usize).max(1);
            let placeholder = "\u{00A0}".repeat(nbsp_count);
            new_display.push_str(&placeholder);
            for _ in 0..placeholder.len() {
                new_byte_map.push((span.full_source_range.start, span.full_source_range.end));
            }
            overlays.push(InlineMathOverlay {
                display_range: new_start..new_display.len(),
                rendered,
                svg_w,
                svg_h,
                svg_baseline,
                color,
            });
        } else {
            let slice = &visual.display[span.display_range.clone()];
            new_display.push_str(slice);
            new_byte_map.extend_from_slice(&visual.byte_map[span.display_range.clone()]);
        }

        new_inline_math.push(InlineMathSpan {
            tex: span.tex.clone(),
            display_range: new_start..new_display.len(),
            full_source_range: span.full_source_range.clone(),
            inner_source_range: span.inner_source_range.clone(),
        });
        for slot in &mut old_to_new[span.display_range.start..span.display_range.end] {
            *slot = new_start;
        }
        old_pos = span.display_range.end;
    }

    while old_pos < visual.display.len() {
        let ch = visual.display[old_pos..].chars().next().unwrap();
        let ch_len = ch.len_utf8();
        let dest = new_display.len();
        new_display.push(ch);
        for k in 0..ch_len {
            old_to_new[old_pos + k] = dest + k;
            new_byte_map.push(visual.byte_map[old_pos + k]);
        }
        old_pos += ch_len;
    }
    old_to_new[visual.display.len()] = new_display.len();

    let runs = visual
        .runs
        .iter()
        .filter_map(|run| {
            let ns = old_to_new[run.display_range.start.min(visual.display.len())];
            let ne = old_to_new[run.display_range.end.min(visual.display.len())];
            (ns < ne).then(|| crate::latex::parser::VisualRun {
                display_range: ns..ne,
                source_range: run.source_range.clone(),
                marks: run.marks,
            })
        })
        .collect();
    let references = visual
        .references
        .iter()
        .filter_map(|rf| {
            let ns = old_to_new[rf.display_range.start.min(visual.display.len())];
            let ne = old_to_new[rf.display_range.end.min(visual.display.len())];
            (ns < ne).then(|| crate::latex::parser::VisualReferenceSpan {
                display_range: ns..ne,
                source_range: rf.source_range.clone(),
                kind: rf.kind.clone(),
            })
        })
        .collect();

    (
        VisualText { display: new_display, runs, inline_math: new_inline_math, references, byte_map: new_byte_map },
        overlays,
    )
}

fn hash_svg_key(bytes: &[u8]) -> SharedString {
    let mut hasher = std::collections::hash_map::DefaultHasher::new();
    bytes.hash(&mut hasher);
    SharedString::from(format!("__inline_math_svg__{}", hasher.finish()))
}

struct MotionBlurLines {
    radius: f32,
    center: Vec<WrappedLine>,
    inner: Vec<WrappedLine>,
    outer: Vec<WrappedLine>,
}

fn scale_runs_alpha(runs: &[TextRun], alpha: f32) -> Vec<TextRun> {
    runs.iter()
        .cloned()
        .map(|mut run| {
            run.color = fade(run.color, alpha);
            run.background_color = run.background_color.map(|c| fade(c, alpha));
            run
        })
        .collect()
}

struct LatexTextElement {
    editor: Entity<LatexEditor>,
    src_start: usize,
    src_end: usize,
    text: SharedString,
    runs: Vec<TextRun>,
    font_size: Pixels,
    line_height: Pixels,
    visual: Option<VisualText>,
    inline_maths: Vec<InlineMathOverlay>,
    placeholder: Option<(SharedString, Hsla)>,
    accept_fallback_input: bool,
    colors: PaintColors,
    interactive: bool,
    motion_blur_px: f32,
}

struct PrepaintedText {
    lines: Vec<WrappedLine>,
    segments: Vec<Segment>,
    selection: Vec<Bounds<Pixels>>,
    outlines: Vec<Bounds<Pixels>>,
    math_paints: Vec<(Bounds<Pixels>, SharedString, Arc<crate::math::RenderedMath>, Hsla)>,
    caret: Option<Bounds<Pixels>>,
    placeholder: Option<WrappedLine>,
    blur: Option<MotionBlurLines>,
}

fn segments_of(lines: &[WrappedLine], line_height: Pixels) -> Vec<Segment> {
    let mut segments = Vec::with_capacity(lines.len());
    let (mut start, mut top) = (0usize, px(0.));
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

impl Element for LatexTextElement {
    type RequestLayoutState = ();
    type PrepaintState = PrepaintedText;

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
                gpui_kit::AvailableSpace::Definite(w) => Some(w),
                _ => None,
            });
            let lines = window.text_system().shape_text(text.clone(), font_size, &runs, width, None);
            let rows: usize = lines.map(|ls| ls.iter().map(|l| l.wrap_boundaries().len() + 1).sum()).unwrap_or(1);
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
    ) -> PrepaintedText {
        let lines: Vec<WrappedLine> = window
            .text_system()
            .shape_text(self.text.clone(), self.font_size, &self.runs, Some(bounds.size.width), None)
            .map(|ls| ls.into_iter().collect())
            .unwrap_or_default();
        let segments = segments_of(&lines, self.line_height);
        let placeholder = self.placeholder.as_ref().filter(|_| self.text.is_empty()).and_then(|(text, color)| {
            let face = self.runs.first().map(|r| r.font.clone()).unwrap_or_else(|| font(crate::theme::PROSE_FONT));
            let run = TextRun {
                len: text.len(),
                font: face,
                color: *color,
                background_color: None,
                underline: None,
                strikethrough: None,
            };
            window.text_system().shape_text(text.clone(), self.font_size, &[run], None, None).ok()?.into_iter().next()
        });
        let layout = LineLayout {
            bounds,
            line_height: self.line_height,
            src_start: self.src_start,
            src_end: self.src_end,
            segments: segments.clone(),
            lines,
            visual: self.visual.clone(),
        };
        let editor = self.editor.read(cx);
        let viewport = editor.scroll.bounds();
        let state = &editor.state;
        let focused = editor.focus.is_focused(window);
        let (sel_start, sel_end) = state.selection();
        let mut selection = Vec::new();
        if sel_start != sel_end && sel_end >= self.src_start && sel_start <= self.src_end {
            let a = layout.source_to_display(sel_start.max(self.src_start));
            let b = layout.source_to_display(sel_end.min(self.src_end));
            if a < b {
                selection = layout.rects_display(a..b);
            }
        }
        let mut outlines = Vec::new();
        if let Some((from, to)) = state.active.as_deref().and_then(|id| state.highlight_range(id))
            && to > self.src_start
            && from < self.src_end
        {
            let a = layout.source_to_display(from.max(self.src_start));
            let b = layout.source_to_display(to.min(self.src_end));
            if a < b {
                outlines = layout.rects_display(a..b);
            }
        }
        let head_here = state.head >= self.src_start && state.head <= self.src_end;
        let caret = (self.interactive && focused && sel_start == sel_end && head_here && !state.read_only).then(|| {
            let mut c = layout.caret_display(layout.source_to_display(state.head));
            let h = (self.font_size * 1.35).min(self.line_height);
            c.origin.y += (self.line_height - h) / 2.;
            c.size.height = h;
            c
        });
        if self.interactive {
            let reveal = editor.reveal;
            let center_here = match reveal {
                Some(Reveal::Center(pos)) if pos >= self.src_start && pos <= self.src_end => {
                    Some(layout.caret_display(layout.source_to_display(pos)))
                }
                _ => None,
            };
            let cursor_here = matches!(reveal, Some(Reveal::Cursor)) && head_here;
            let cursor_caret = cursor_here.then(|| layout.caret_display(layout.source_to_display(state.head)));
            if let Some(target) = center_here.or(cursor_caret) {
                self.editor.update(cx, |editor, cx| {
                    if editor.scroll_into_view(target, center_here.is_some(), window) {
                        editor.reveal = None;
                    } else {
                        cx.notify();
                    }
                });
            }
        }
        let mut math_paints = Vec::with_capacity(self.inline_maths.len());
        for m in &self.inline_maths {
            if let Some(rect) = layout.rects_display(m.display_range.clone()).into_iter().next() {
                let x = rect.origin.x + (rect.size.width - px(m.svg_w)) * 0.5;
                let baseline_y = rect.origin.y + (self.line_height - self.font_size) * 0.5 + self.font_size * 0.82;
                let y = baseline_y - px(m.svg_baseline);
                let path = hash_svg_key(&m.rendered.svg);
                math_paints.push((
                    Bounds { origin: point(x, y), size: size(px(m.svg_w), px(m.svg_h)) },
                    path,
                    m.rendered.clone(),
                    m.color,
                ));
            }
        }
        let in_viewport = viewport.size.height <= px(0.)
            || (bounds.bottom() >= viewport.top() - px(40.) && bounds.top() <= viewport.bottom() + px(40.));
        let blur = (self.motion_blur_px >= 0.35 && in_viewport && !self.text.is_empty()).then(|| {
            let center_runs = scale_runs_alpha(&self.runs, 0.36);
            let inner_runs = scale_runs_alpha(&self.runs, 0.22);
            let outer_runs = scale_runs_alpha(&self.runs, 0.10);
            let shape = |runs: &[TextRun]| {
                window
                    .text_system()
                    .shape_text(self.text.clone(), self.font_size, runs, Some(bounds.size.width), None)
                    .map(|ls| ls.into_iter().collect())
                    .unwrap_or_default()
            };
            MotionBlurLines {
                radius: self.motion_blur_px,
                center: shape(&center_runs),
                inner: shape(&inner_runs),
                outer: shape(&outer_runs),
            }
        });
        PrepaintedText { lines: layout.lines, segments, selection, outlines, math_paints, caret, placeholder, blur }
    }

    fn paint(
        &mut self,
        _: Option<&GlobalElementId>,
        _: Option<&InspectorElementId>,
        bounds: Bounds<Pixels>,
        _: &mut (),
        prepainted: &mut PrepaintedText,
        window: &mut Window,
        cx: &mut App,
    ) {
        let focus = self.editor.read(cx).focus.clone();
        let head = self.editor.read(cx).state.head;
        let head_here = head >= self.src_start && head <= self.src_end;
        if self.interactive && (head_here || self.accept_fallback_input) && focus.is_focused(window) {
            window.handle_input(&focus, ElementInputHandler::new(bounds, self.editor.clone()), cx);
        }
        let sel_color = if focus.is_focused(window) { self.colors.selection } else { fade(self.colors.selection, 0.6) };
        for rect in &prepainted.selection {
            window.paint_quad(fill(*rect, sel_color));
        }
        if let Some(placeholder) = &prepainted.placeholder {
            placeholder.paint(bounds.origin, self.line_height, TextAlign::Left, None, window, cx).ok();
        }
        if let Some(blur) = &prepainted.blur {
            for (line, segment) in prepainted.lines.iter().zip(&prepainted.segments) {
                let origin = bounds.origin + point(px(0.), segment.top);
                line.paint_background(origin, self.line_height, TextAlign::Left, None, window, cx).ok();
            }
            for ((center, inner), (outer, segment)) in
                blur.center.iter().zip(&blur.inner).zip(blur.outer.iter().zip(&prepainted.segments))
            {
                let origin = bounds.origin + point(px(0.), segment.top);
                let r = blur.radius;
                outer.paint(origin + point(px(-r), px(0.)), self.line_height, TextAlign::Left, None, window, cx).ok();
                outer.paint(origin + point(px(r), px(0.)), self.line_height, TextAlign::Left, None, window, cx).ok();
                inner
                    .paint(origin + point(px(-r * 0.5), px(0.)), self.line_height, TextAlign::Left, None, window, cx)
                    .ok();
                inner
                    .paint(origin + point(px(r * 0.5), px(0.)), self.line_height, TextAlign::Left, None, window, cx)
                    .ok();
                center.paint(origin, self.line_height, TextAlign::Left, None, window, cx).ok();
            }
        } else {
            for (line, segment) in prepainted.lines.iter().zip(&prepainted.segments) {
                let origin = bounds.origin + point(px(0.), segment.top);
                line.paint_background(origin, self.line_height, TextAlign::Left, None, window, cx).ok();
                line.paint(origin, self.line_height, TextAlign::Left, None, window, cx).ok();
            }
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
        for (svg_bounds, path, rendered, color) in &prepainted.math_paints {
            if self.motion_blur_px >= 0.35 {
                let r = self.motion_blur_px;
                for (dx, weight) in [(-r, 0.10), (-r * 0.5, 0.22), (0.0, 0.36), (r * 0.5, 0.22), (r, 0.10)] {
                    let mut shifted = *svg_bounds;
                    shifted.origin.x += px(dx);
                    window
                        .paint_svg(
                            shifted,
                            path.clone(),
                            Some(&rendered.svg),
                            TransformationMatrix::unit(),
                            fade(*color, weight),
                            cx,
                        )
                        .ok();
                }
            } else {
                window
                    .paint_svg(*svg_bounds, path.clone(), Some(&rendered.svg), TransformationMatrix::unit(), *color, cx)
                    .ok();
            }
        }
        if let Some(caret) = prepainted.caret {
            window.paint_quad(fill(caret, self.colors.caret));
        }
        if self.interactive {
            let lines = std::mem::take(&mut prepainted.lines);
            let segments = std::mem::take(&mut prepainted.segments);
            let src_start = self.src_start;
            let src_end = self.src_end;
            let line_height = self.line_height;
            let visual = self.visual.take();
            self.editor.update(cx, |editor, cx| {
                editor.layouts.push(LineLayout { bounds, line_height, src_start, src_end, segments, lines, visual });
                let corners = super::scroll_handle_corner_radii(&editor.scroll);
                if super::corner_radii_differ(corners, editor.scroll_corners) {
                    editor.scroll_corners = corners;
                    cx.notify();
                }
            });
        }
    }
}

fn line_number_at(newlines: &[usize], offset: usize) -> usize {
    newlines.partition_point(|&nl| nl < offset) + 1
}

fn plot_color_to_hsla(c: crate::latex::pgfplots::PlotColor, dark_bg: bool) -> Hsla {
    let base: Hsla = Rgba { r: c.r, g: c.g, b: c.b, a: c.a }.into();
    if dark_bg && base.l < 0.45 { Hsla { l: (base.l + 0.30).min(0.82), ..base } } else { base }
}

fn render_pgfplot(
    plot: &crate::latex::pgfplots::PgfPlot,
    palette: &Palette,
    fonts: &EditorFonts,
    scale: f32,
) -> gpui_kit::AnyElement {
    use crate::latex::pgfplots::{LegendAnchor, LineDash, format_tick, resolved_bounds_and_ticks};

    let palette = *palette;
    let dark_bg = palette.bg.l < 0.4;
    let pb_res = resolved_bounds_and_ticks(plot);
    let ((xmin, xmax), (ymin, ymax), xticks, yticks) = (pb_res.x, pb_res.y, pb_res.xticks, pb_res.yticks);
    let x_step = if xticks.len() >= 2 { (xticks[1] - xticks[0]).abs() } else { (xmax - xmin).abs() / 4.0 };
    let y_step = if yticks.len() >= 2 { (yticks[1] - yticks[0]).abs() } else { (ymax - ymin).abs() / 4.0 };
    let x_pad_l = 56.0 * scale;
    let x_pad_r = 16.0 * scale;
    let y_pad_t = 10.0 * scale;
    let y_pad_b = 26.0 * scale;
    let plot_data = plot.clone();
    let xticks_paint = xticks.clone();
    let yticks_paint = yticks.clone();
    let tick_font = fonts.mono.clone();
    let chart_h = plot.height_px;

    let chart_canvas = canvas(
        |_, _, _| (),
        move |bounds, _, window, cx| {
            let pl = bounds.origin.x + px(x_pad_l);
            let pr = bounds.right() - px(x_pad_r);
            let pt = bounds.origin.y + px(y_pad_t);
            let pb = bounds.bottom() - px(y_pad_b);
            let pw = (pr - pl).max(px(10.));
            let ph = (pb - pt).max(px(10.));
            let plot_bounds = Bounds { origin: point(pl, pt), size: size(pw, ph) };

            window.paint_quad(fill(plot_bounds, fade(palette.bg, 1.0)));

            let grid_color = fade(palette.border, if plot_data.grid_dashed { 0.55 } else { 0.45 });
            let axis_color = palette.border;
            let tick_color = palette.text_3;
            let map_x = |x: f64| -> Pixels {
                let t = ((x - xmin) / (xmax - xmin)).clamp(0.0, 1.0) as f32;
                pl + pw * t
            };
            let map_y = |y: f64| -> Pixels {
                let t = ((y - ymin) / (ymax - ymin)).clamp(0.0, 1.0) as f32;
                pb - ph * t
            };

            let tick_fs = px(10.5 * scale);
            let tick_lh = px(14. * scale);

            for &yv in &yticks_paint {
                let py_pos = map_y(yv);
                if plot_data.grid {
                    let mut pb_line = PathBuilder::stroke(px(1.));
                    if plot_data.grid_dashed {
                        pb_line = pb_line.dash_array(&[px(4.), px(4.)]);
                    }
                    pb_line.move_to(point(pl, py_pos));
                    pb_line.line_to(point(pr, py_pos));
                    if let Ok(path) = pb_line.build() {
                        window.paint_path(path, grid_color);
                    }
                }
                let mut tl = PathBuilder::stroke(px(1.));
                tl.move_to(point(pl, py_pos));
                tl.line_to(point(pl + px(4.), py_pos));
                if let Ok(path) = tl.build() {
                    window.paint_path(path, axis_color);
                }
                let mut tr = PathBuilder::stroke(px(1.));
                tr.move_to(point(pr - px(4.), py_pos));
                tr.line_to(point(pr, py_pos));
                if let Ok(path) = tr.build() {
                    window.paint_path(path, axis_color);
                }
                let label = SharedString::from(format_tick(yv, y_step));
                let run = TextRun {
                    len: label.len(),
                    font: font(tick_font.clone()),
                    color: tick_color,
                    background_color: None,
                    underline: None,
                    strikethrough: None,
                };
                let shaped = window.text_system().shape_line(label, tick_fs, &[run], None);
                let lx = (pl - shaped.width - px(6.)).max(bounds.origin.x);
                let ly = py_pos - tick_lh * 0.5;
                shaped.paint(point(lx, ly), tick_lh, TextAlign::Left, None, window, cx).ok();
            }

            let mut last_x_label_right = pl - px(1000.);
            for &xv in &xticks_paint {
                let px_pos = map_x(xv);
                if plot_data.grid {
                    let mut pb_line = PathBuilder::stroke(px(1.));
                    if plot_data.grid_dashed {
                        pb_line = pb_line.dash_array(&[px(4.), px(4.)]);
                    }
                    pb_line.move_to(point(px_pos, pt));
                    pb_line.line_to(point(px_pos, pb));
                    if let Ok(path) = pb_line.build() {
                        window.paint_path(path, grid_color);
                    }
                }
                let mut tb = PathBuilder::stroke(px(1.));
                tb.move_to(point(px_pos, pb - px(4.)));
                tb.line_to(point(px_pos, pb));
                if let Ok(path) = tb.build() {
                    window.paint_path(path, axis_color);
                }
                let mut tt = PathBuilder::stroke(px(1.));
                tt.move_to(point(px_pos, pt));
                tt.line_to(point(px_pos, pt + px(4.)));
                if let Ok(path) = tt.build() {
                    window.paint_path(path, axis_color);
                }
                let label = SharedString::from(format_tick(xv, x_step));
                let run = TextRun {
                    len: label.len(),
                    font: font(tick_font.clone()),
                    color: tick_color,
                    background_color: None,
                    underline: None,
                    strikethrough: None,
                };
                let shaped = window.text_system().shape_line(label, tick_fs, &[run], None);
                let lx = px_pos - shaped.width * 0.5;
                if lx > last_x_label_right + px(4.) {
                    let ly = pb + px(6.);
                    shaped.paint(point(lx, ly), tick_lh, TextAlign::Left, None, window, cx).ok();
                    last_x_label_right = lx + shaped.width;
                }
            }

            for s in &plot_data.series {
                if s.points.is_empty() {
                    continue;
                }
                let color = plot_color_to_hsla(s.color, dark_bg);
                if s.points.len() >= 2 {
                    let mut builder = PathBuilder::stroke(px(s.stroke_width));
                    match s.dash {
                        LineDash::Solid => {}
                        LineDash::Dashed => builder = builder.dash_array(&[px(6.), px(4.)]),
                        LineDash::Dotted => builder = builder.dash_array(&[px(2.), px(3.)]),
                    }
                    let mut started = false;
                    for &(x, y) in &s.points {
                        let p = point(map_x(x), map_y(y));
                        if !started {
                            builder.move_to(p);
                            started = true;
                        } else {
                            builder.line_to(p);
                        }
                    }
                    if let Ok(path) = builder.build() {
                        window.paint_path(path, color);
                    }
                }
                if s.mark || s.points.len() == 1 {
                    for &(x, y) in &s.points {
                        let p = point(map_x(x), map_y(y));
                        let m_bounds = Bounds { origin: p - point(px(2.5), px(2.5)), size: size(px(5.), px(5.)) };
                        window.paint_quad(fill(m_bounds, color));
                    }
                }
            }

            window.paint_quad(quad(
                plot_bounds,
                px(0.),
                gpui_kit::transparent_black(),
                px(1.),
                axis_color,
                gpui_kit::BorderStyle::Solid,
            ));
        },
    )
    .size_full();

    let legend_items: Vec<(String, Hsla, LineDash, f32)> = plot
        .series
        .iter()
        .filter(|s| !s.forget_plot)
        .filter_map(|s| {
            s.legend.as_ref().map(|label| (label.clone(), plot_color_to_hsla(s.color, dark_bg), s.dash, s.stroke_width))
        })
        .collect();

    let mut chart_area = div().relative().w_full().h(r(chart_h)).child(chart_canvas);
    if !legend_items.is_empty() {
        let mut legend_box = div()
            .absolute()
            .px(r(8.))
            .py(r(5.))
            .rounded(r(RADIUS_SM))
            .bg(fade(palette.bg, 0.92))
            .border_1()
            .border_color(palette.border_soft)
            .flex()
            .flex_col()
            .gap(r(3.));
        legend_box = match plot.legend_anchor {
            LegendAnchor::NorthEast => legend_box.top(r(18.)).right(r(26.)),
            LegendAnchor::NorthWest => legend_box.top(r(18.)).left(r(66.)),
            LegendAnchor::SouthEast => legend_box.bottom(r(34.)).right(r(26.)),
            LegendAnchor::SouthWest => legend_box.bottom(r(34.)).left(r(66.)),
        };
        for (label, color, dash, sw) in legend_items {
            let swatch = canvas(
                |_, _, _| (),
                move |bounds, _, window, _| {
                    let y = bounds.center().y;
                    let mut b = PathBuilder::stroke(px(sw.max(1.5)));
                    match dash {
                        LineDash::Solid => {}
                        LineDash::Dashed => b = b.dash_array(&[px(5.), px(3.)]),
                        LineDash::Dotted => b = b.dash_array(&[px(2.), px(2.5)]),
                    }
                    b.move_to(point(bounds.origin.x, y));
                    b.line_to(point(bounds.right(), y));
                    if let Ok(path) = b.build() {
                        window.paint_path(path, color);
                    }
                },
            )
            .w(r(22.))
            .h(r(10.))
            .flex_none();
            legend_box = legend_box.child(
                div().flex().items_center().gap(r(6.)).child(swatch).child(
                    div()
                        .font_family(fonts.serif.clone())
                        .text_size(r(11.5))
                        .line_height(r(14.))
                        .text_color(palette.text)
                        .child(label),
                ),
            );
        }
        chart_area = chart_area.child(legend_box);
    }

    let mut wrapper = div().w_full().max_w(r(640.)).flex().flex_col().gap(r(2.));
    if plot.title.is_some() || plot.ylabel.is_some() {
        let mut header = div().w_full().flex().items_end().justify_between().px(r(8.));
        header = header.child(
            div()
                .font_family(fonts.serif.clone())
                .text_size(r(11.5))
                .text_color(palette.text_2)
                .child(plot.ylabel.clone().unwrap_or_default()),
        );
        if let Some(title) = &plot.title {
            header = header.child(
                div()
                    .flex_1()
                    .text_center()
                    .font_family(fonts.serif.clone())
                    .text_size(r(12.5))
                    .font_weight(FontWeight::SEMIBOLD)
                    .text_color(palette.text)
                    .child(title.clone()),
            );
        }
        wrapper = wrapper.child(header);
    }
    wrapper = wrapper.child(chart_area);
    if let Some(xlabel) = &plot.xlabel {
        wrapper = wrapper.child(
            div()
                .w_full()
                .pl(r(40.))
                .text_center()
                .font_family(fonts.serif.clone())
                .text_size(r(12.))
                .text_color(palette.text_2)
                .child(xlabel.clone()),
        );
    }
    wrapper.into_any_element()
}

#[derive(Clone, Copy)]
struct GutterBlend {
    progress: f32,
    primary_is_incoming: bool,
}

struct FloatingGutterElement {
    editor: Entity<LatexEditor>,
    palette: Palette,
    mono: SharedString,
    scale: f32,
    blend: Option<GutterBlend>,
    read_only: bool,
}

impl Element for FloatingGutterElement {
    type RequestLayoutState = ();
    type PrepaintState = ();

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
        cx: &mut App,
    ) -> (LayoutId, ()) {
        let mut style = Style::default();
        style.size.width = px((GUTTER_WIDTH_PX + GUTTER_SHADOW_PX) * self.scale).into();
        style.size.height = relative(1.0).into();
        (window.request_layout(style, [], cx), ())
    }

    fn prepaint(
        &mut self,
        _: Option<&GlobalElementId>,
        _: Option<&InspectorElementId>,
        _: Bounds<Pixels>,
        _: &mut (),
        _: &mut Window,
        _: &mut App,
    ) {
    }

    fn paint(
        &mut self,
        _: Option<&GlobalElementId>,
        _: Option<&InspectorElementId>,
        bounds: Bounds<Pixels>,
        _: &mut (),
        _: &mut (),
        window: &mut Window,
        cx: &mut App,
    ) {
        let gutter_w = px(GUTTER_WIDTH_PX * self.scale);
        let inner_r = (px(RADIUS_PANE * self.scale) - px(1.0)).max(px(0.0));
        let mut gutter_bg = fill(Bounds::new(bounds.origin, size(gutter_w, bounds.size.height)), self.palette.sidebar);
        gutter_bg.corner_radii =
            gpui_kit::Corners { top_left: inner_r, top_right: px(0.0), bottom_right: px(0.0), bottom_left: inner_r };
        window.paint_quad(gutter_bg);
        window.paint_quad(fill(
            Bounds::new(
                point(bounds.origin.x + gutter_w - px(1.0), bounds.origin.y),
                size(px(1.0), bounds.size.height),
            ),
            self.palette.border_soft,
        ));
        let base_alpha = match self.blend {
            None => 0.06,
            Some(blend) => 0.06 + 0.08 * (blend.progress * std::f32::consts::PI).sin().max(0.25),
        };
        let strip_count = 5usize;
        let strip_w = px((GUTTER_SHADOW_PX / strip_count as f32) * self.scale);
        for i in 0..strip_count {
            let frac = i as f32 / strip_count as f32;
            let strip_alpha = (1.0 - frac).powi(2) * base_alpha;
            let x = bounds.origin.x + gutter_w + strip_w * i as f32;
            window.paint_quad(fill(
                Bounds::new(point(x, bounds.origin.y), size(strip_w, bounds.size.height)),
                fade(self.palette.text, strip_alpha),
            ));
        }

        let (primary, secondary) = {
            let editor = self.editor.read(cx);
            (
                editor.row_anchors.iter().map(|a| (a.line_start, a.gutter_pt, a.bounds.top())).collect::<Vec<_>>(),
                editor
                    .secondary_row_anchors
                    .iter()
                    .map(|a| (a.line_start, a.gutter_pt, a.bounds.top()))
                    .collect::<Vec<_>>(),
            )
        };

        let right_x = bounds.origin.x + gutter_w - px(10.0 * self.scale);
        let font_size = px(12.0 * self.scale);
        let line_h = px(22.0 * self.scale);
        let paint_rows =
            |rows: &[(usize, f32, Pixels)], alpha: f32, blur_sigma: f32, window: &mut Window, cx: &mut App| {
                if alpha <= 0.01 {
                    return;
                }
                let effective_alpha = if self.read_only { alpha * 0.75 } else { alpha };
                for &(line_start, gutter_pt, row_top) in rows {
                    let y = row_top + px(gutter_pt * self.scale);
                    if y + line_h < bounds.top() || y > bounds.bottom() {
                        continue;
                    }
                    let label = SharedString::from(line_start.to_string());
                    if blur_sigma < 0.25 {
                        let run = TextRun {
                            len: label.len(),
                            font: font(self.mono.clone()),
                            color: fade(self.palette.text_3, effective_alpha),
                            background_color: None,
                            underline: None,
                            strikethrough: None,
                        };
                        let shaped = window.text_system().shape_line(label, font_size, &[run], None);
                        shaped.paint(point(right_x - shaped.width, y), line_h, TextAlign::Left, None, window, cx).ok();
                    } else {
                        let center_run = TextRun {
                            len: label.len(),
                            font: font(self.mono.clone()),
                            color: fade(self.palette.text_3, effective_alpha * 0.25),
                            background_color: None,
                            underline: None,
                            strikethrough: None,
                        };
                        let cardinal_run = TextRun {
                            len: label.len(),
                            font: font(self.mono.clone()),
                            color: fade(self.palette.text_3, effective_alpha * 0.125),
                            background_color: None,
                            underline: None,
                            strikethrough: None,
                        };
                        let diag_run = TextRun {
                            len: label.len(),
                            font: font(self.mono.clone()),
                            color: fade(self.palette.text_3, effective_alpha * 0.0625),
                            background_color: None,
                            underline: None,
                            strikethrough: None,
                        };
                        let center = window.text_system().shape_line(label.clone(), font_size, &[center_run], None);
                        let cardinal = window.text_system().shape_line(label.clone(), font_size, &[cardinal_run], None);
                        let diag = window.text_system().shape_line(label, font_size, &[diag_run], None);
                        let origin_x = right_x - center.width;
                        let d = blur_sigma * std::f32::consts::FRAC_1_SQRT_2;
                        for (ox, oy) in [(-d, -d), (d, -d), (-d, d), (d, d)] {
                            diag.paint(point(origin_x + px(ox), y + px(oy)), line_h, TextAlign::Left, None, window, cx)
                                .ok();
                        }
                        for (ox, oy) in [(-blur_sigma, 0.0), (blur_sigma, 0.0), (0.0, -blur_sigma), (0.0, blur_sigma)] {
                            cardinal
                                .paint(point(origin_x + px(ox), y + px(oy)), line_h, TextAlign::Left, None, window, cx)
                                .ok();
                        }
                        center.paint(point(origin_x, y), line_h, TextAlign::Left, None, window, cx).ok();
                    }
                }
            };

        match self.blend {
            None => paint_rows(&primary, 1.0, 0.0, window, cx),
            Some(GutterBlend { progress, primary_is_incoming }) => {
                let (out_alpha, out_blur, in_alpha, in_blur) = gutter_blur_params(progress);
                let (out_rows, in_rows) =
                    if primary_is_incoming { (&secondary, &primary) } else { (&primary, &secondary) };
                paint_rows(out_rows, out_alpha, out_blur * self.scale, window, cx);
                paint_rows(in_rows, in_alpha, in_blur * self.scale, window, cx);
            }
        }
    }
}

fn visual_row(probe: RowProbe, body: gpui_kit::AnyElement) -> gpui_kit::AnyElement {
    div()
        .w_full()
        .flex()
        .items_stretch()
        .child(probe)
        .child(div().w(r(GUTTER_WIDTH_PX)).flex_none())
        .child(div().flex_1().min_w_0().px(r(28.)).child(div().w_full().min_w_0().max_w(r(720.)).mx_auto().child(body)))
        .into_any_element()
}

#[derive(Clone, Copy)]
struct StyledVisualStyle {
    size_px: f32,
    lh_px: f32,
    bold: bool,
    centered: bool,
    color: Hsla,
}

#[derive(Clone)]
struct EditorFonts {
    serif: SharedString,
    mono: SharedString,
}

impl Render for LatexEditor {
    fn render(&mut self, window: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        let palette = *cx.editor_palette();
        let shell_palette = *cx.palette();
        let fonts = EditorFonts { serif: visual_serif_font(cx), mono: mono_font(cx) };
        let scale = window.rem_size() / px(16.);
        self.last_scale = scale;
        let entity = cx.entity();
        let mods = window.modifiers();
        self.ctrl_held = mods.control || mods.platform;
        if self.ctrl_held && !self.selecting && self.mode == LatexViewMode::Visual {
            let pos = window.mouse_position();
            self.hovering_reference = self.scroll.bounds().contains(&pos) && self.visual_reference_at(pos).is_some();
        } else {
            self.hovering_reference = false;
        }
        self.layouts.clear();
        self.row_anchors.clear();
        self.secondary_row_anchors.clear();
        if let Some(swipe) = self.swipe.as_ref()
            && !swipe.has_touch_phase
            && swipe.last_event_at.elapsed().as_secs_f32() >= SWIPE_IDLE_SNAP_SECS
        {
            self.finish_swipe(cx);
        }
        let active_slide = if let Some(swipe) = self.swipe.as_ref() {
            let live_w = f32::from(self.scroll.bounds().size.width);
            let pane_w = if live_w > 0.0 { live_w } else { swipe.viewport_width };
            if !swipe.has_touch_phase {
                window.request_animation_frame();
            }
            Some(ActiveSlide {
                fraction: (swipe.drag_px / pane_w.max(1.0)).clamp(0.0, 1.0),
                primary_is_incoming: false,
                secondary_mode: swipe.target_mode,
                secondary_scroll_y: swipe.preview_scroll_y,
                secondary_corners: swipe.preview_corners,
                viewport_width: pane_w,
                source_to_visual: self.mode == LatexViewMode::Source,
            })
        } else {
            let tr_slide = self.mode_transition.as_ref().and_then(|tr| {
                if cx.reduce_motion() {
                    return None;
                }
                let raw_t = (tr.started_at.elapsed().as_secs_f32() / tr.duration_secs).clamp(0.0, 1.0);
                if raw_t >= 1.0 {
                    return None;
                }
                let eased = slide_ease(raw_t, MODE_SLIDE_MID_BOOST);
                let fraction = (tr.from_progress + (tr.to_progress - tr.from_progress) * eased).clamp(0.0, 1.0);
                let live_w = f32::from(self.scroll.bounds().size.width);
                let pane_w = if live_w > 0.0 { live_w } else { tr.viewport_width };
                let source_to_visual = if tr.snapping_back {
                    self.mode == LatexViewMode::Source
                } else {
                    self.mode == LatexViewMode::Visual
                };
                Some(ActiveSlide {
                    fraction,
                    primary_is_incoming: !tr.snapping_back,
                    secondary_mode: tr.secondary_mode,
                    secondary_scroll_y: tr.secondary_scroll_y,
                    secondary_corners: tr.secondary_corners,
                    viewport_width: pane_w,
                    source_to_visual,
                })
            });
            if tr_slide.is_some() {
                window.request_animation_frame();
            } else {
                self.mode_transition = None;
            }
            tr_slide
        };
        let colors = PaintColors { selection: fade(palette.accent, 0.28), caret: palette.text, outline: palette.focus };
        let text_blur_px = active_slide.map_or(0.0, |slide| text_motion_blur_px(slide.fraction) * scale);
        let primary_pass = RenderPass { scale, colors, interactive: true, motion_blur_px: text_blur_px };
        let content = match self.mode {
            LatexViewMode::Source => self.render_source(&entity, &palette, fonts.mono.clone(), primary_pass),
            LatexViewMode::Visual => self.render_visual(&entity, &palette, fonts.clone(), primary_pass, cx),
        };
        let read_only = self.state.read_only;
        let (round_top, round_bottom) = super::scroll_handle_corner_radii(&self.scroll);
        self.scroll_corners = (round_top, round_bottom);
        let inner_r = |rad: f32| (px(rad * scale) - px(1.0)).max(px(0.0));
        let scroll_view = div()
            .id("latex-editor-scroll")
            .key_context(CONTEXT)
            .track_focus(&self.focus)
            .flex_1()
            .min_h_0()
            .w_full()
            .overflow_y_scroll()
            .track_scroll(&self.scroll)
            .cursor(if self.hovering_reference { CursorStyle::PointingHand } else { CursorStyle::IBeam })
            .on_mouse_down(MouseButton::Left, cx.listener(Self::on_mouse_down))
            .on_mouse_move(cx.listener(Self::on_mouse_move))
            .on_mouse_up(
                MouseButton::Left,
                cx.listener(|this, e: &MouseUpEvent, _, cx| this.on_mouse_up(e.position, cx)),
            )
            .on_mouse_up_out(
                MouseButton::Left,
                cx.listener(|this, e: &MouseUpEvent, _, cx| this.on_mouse_up(e.position, cx)),
            )
            .on_action(cx.listener(Self::backspace))
            .on_action(cx.listener(Self::backspace_word))
            .on_action(cx.listener(Self::delete))
            .on_action(cx.listener(Self::delete_word))
            .on_action(cx.listener(Self::enter))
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
            .on_action(cx.listener(Self::inline_math))
            .on_action(cx.listener(Self::save))
            .child(div().w_full().min_h_full().when(read_only, |this| this.opacity(0.75)).child(content));
        if let Some(slide) = active_slide {
            let secondary_pass = RenderPass { scale, colors, interactive: false, motion_blur_px: text_blur_px };
            let secondary_content = match slide.secondary_mode {
                LatexViewMode::Source => self.render_source(&entity, &palette, fonts.mono.clone(), secondary_pass),
                LatexViewMode::Visual => self.render_visual(&entity, &palette, fonts.clone(), secondary_pass, cx),
            };
            let (out_x, in_x) = slide_pane_offsets_at(slide.viewport_width, slide.fraction, slide.source_to_visual);
            let (primary_x, secondary_x) = if slide.primary_is_incoming { (in_x, out_x) } else { (out_x, in_x) };
            let (sec_top, sec_bottom) = slide.secondary_corners;
            let (outer_tr, outer_br) =
                if primary_x >= secondary_x { (round_top, round_bottom) } else { slide.secondary_corners };
            let primary_pane = div()
                .relative()
                .left(px(primary_x))
                .flex_1()
                .min_h_0()
                .w_full()
                .flex()
                .flex_col()
                .bg(palette.bg)
                .rounded_tl(inner_r(RADIUS_PANE))
                .rounded_bl(inner_r(RADIUS_PANE))
                .when(round_top > 0.05, |this| this.rounded_tr(inner_r(round_top)))
                .when(round_bottom > 0.05, |this| this.rounded_br(inner_r(round_bottom)))
                .overflow_hidden()
                .child(scroll_view);
            let sec_is_source = slide.secondary_mode == LatexViewMode::Source;
            let secondary_pane = div()
                .absolute()
                .top_0()
                .left(px(secondary_x))
                .w(px(slide.viewport_width))
                .h_full()
                .bg(palette.bg)
                .rounded_tl(inner_r(RADIUS_PANE))
                .rounded_bl(inner_r(RADIUS_PANE))
                .when(sec_top > 0.05, |this| this.rounded_tr(inner_r(sec_top)))
                .when(sec_bottom > 0.05, |this| this.rounded_br(inner_r(sec_bottom)))
                .when(sec_is_source, |this| this.border_r_1().border_color(palette.border_soft))
                .when(!sec_is_source, |this| this.border_l_1().border_color(palette.border_soft))
                .overflow_hidden()
                .child(
                    div()
                        .relative()
                        .top(px(-slide.secondary_scroll_y))
                        .w_full()
                        .min_h_full()
                        .when(read_only, |this| this.opacity(0.75))
                        .child(secondary_content),
                );
            let floating_gutter = div()
                .absolute()
                .top_0()
                .left_0()
                .bottom_0()
                .w(r(GUTTER_WIDTH_PX + GUTTER_SHADOW_PX))
                .overflow_hidden()
                .child(FloatingGutterElement {
                    editor: entity,
                    palette,
                    mono: fonts.mono,
                    scale,
                    blend: Some(GutterBlend {
                        progress: slide.fraction,
                        primary_is_incoming: slide.primary_is_incoming,
                    }),
                    read_only,
                });
            return div()
                .relative()
                .flex_1()
                .min_h_0()
                .w_full()
                .flex()
                .flex_col()
                .bg(shell_palette.sidebar)
                .border_1()
                .border_color(shell_palette.border_soft)
                .rounded_tl(r(RADIUS_PANE))
                .rounded_bl(r(RADIUS_PANE))
                .when(outer_tr > 0.05, |this| this.rounded_tr(r(outer_tr)))
                .when(outer_br > 0.05, |this| this.rounded_br(r(outer_br)))
                .overflow_hidden()
                .on_scroll(cx.listener(Self::on_scroll_event))
                .child(primary_pane)
                .child(secondary_pane)
                .child(floating_gutter);
        }
        let floating_gutter = div()
            .absolute()
            .top_0()
            .left_0()
            .bottom_0()
            .w(r(GUTTER_WIDTH_PX + GUTTER_SHADOW_PX))
            .overflow_hidden()
            .child(FloatingGutterElement { editor: entity, palette, mono: fonts.mono, scale, blend: None, read_only });
        div()
            .relative()
            .flex_1()
            .min_h_0()
            .w_full()
            .flex()
            .flex_col()
            .bg(palette.bg)
            .border_1()
            .border_color(shell_palette.border_soft)
            .rounded_tl(r(RADIUS_PANE))
            .rounded_bl(r(RADIUS_PANE))
            .when(round_top > 0.05, |this| this.rounded_tr(r(round_top)))
            .when(round_bottom > 0.05, |this| this.rounded_br(r(round_bottom)))
            .overflow_hidden()
            .on_scroll(cx.listener(Self::on_scroll_event))
            .child(scroll_view)
            .child(floating_gutter)
    }
}

impl LatexEditor {
    fn render_source(
        &mut self,
        entity: &Entity<Self>,
        palette: &Palette,
        mono: SharedString,
        pass: RenderPass,
    ) -> gpui_kit::AnyElement {
        let palette = *palette;
        let scale = pass.scale;
        let colors = pass.colors;
        let state = self.state.clone();
        let tokenized = self.ensure_tokens().to_vec();
        let last_idx = tokenized.len().saturating_sub(1);
        let mut rows = Vec::with_capacity(tokenized.len());
        for (idx, (range, toks)) in tokenized.into_iter().enumerate() {
            let line_str = &state.text[range.clone()];
            let runs = source_line_runs(line_str, range.start, &toks, &state, &palette, mono.clone());
            let elem = LatexTextElement {
                editor: entity.clone(),
                src_start: range.start,
                src_end: range.end,
                text: SharedString::from(line_str.to_owned()),
                runs,
                font_size: px(13.5) * scale,
                line_height: px(22.) * scale,
                visual: None,
                inline_maths: Vec::new(),
                placeholder: None,
                accept_fallback_input: false,
                colors,
                interactive: pass.interactive,
                motion_blur_px: pass.motion_blur_px,
            };
            rows.push(
                div()
                    .w_full()
                    .flex()
                    .items_stretch()
                    .child(RowProbe {
                        editor: entity.clone(),
                        line_start: idx + 1,
                        line_end: idx + 1,
                        gutter_pt: 0.0,
                        is_last: idx == last_idx,
                        secondary: !pass.interactive,
                    })
                    .child(div().w(r(GUTTER_WIDTH_PX)).flex_none())
                    .child(div().flex_1().min_w_0().pl(r(20.)).pr(r(16.)).child(elem)),
            );
        }
        div()
            .w_full()
            .min_h_full()
            .flex()
            .flex_col()
            .child(div().w_full().h(r(50.)))
            .children(rows)
            .child(div().w_full().flex_1().min_h(r(80.)))
            .into_any_element()
    }

    fn render_block_code_editor(
        &self,
        id: SharedString,
        edit: &BlockEditState,
        palette: &Palette,
        mono: SharedString,
        cx: &mut Context<Self>,
    ) -> gpui_kit::AnyElement {
        let editor_bg = palette.sidebar;
        edit.input.update(cx, |s, _| {
            s.set_editor_style(InputEditorStyle {
                foreground: palette.text,
                muted_foreground: palette.text_3,
                background: editor_bg,
                border: palette.border,
                selection: fade(palette.accent, 0.28),
                caret: palette.text,
                ..InputEditorStyle::default()
            });
            s.set_editor_paddings(Edges { top: px(8.), right: px(10.), bottom: px(8.), left: px(10.) });
        });
        div()
            .w_full()
            .min_w_0()
            .flex()
            .flex_col()
            .gap(r(6.))
            .on_mouse_down(MouseButton::Left, |_, _, cx| cx.stop_propagation())
            .on_key_down(cx.listener(|this, event: &KeyDownEvent, window, cx| {
                if event.keystroke.key == "escape" {
                    this.editing_block = None;
                    this.focus(window, cx);
                    cx.notify();
                }
            }))
            .child(
                div()
                    .w_full()
                    .flex()
                    .items_center()
                    .justify_between()
                    .child(
                        div()
                            .text_size(r(11.))
                            .font_weight(FontWeight::MEDIUM)
                            .text_color(palette.text_3)
                            .child(edit.label),
                    )
                    .child(
                        div()
                            .id(id)
                            .px(r(10.))
                            .py(r(3.))
                            .rounded(r(RADIUS_SM))
                            .bg(palette.accent)
                            .text_color(palette.accent_ink)
                            .text_size(r(11.))
                            .font_weight(FontWeight::SEMIBOLD)
                            .cursor_pointer()
                            .on_mouse_down(MouseButton::Left, |_, _, cx| cx.stop_propagation())
                            .on_click(cx.listener(|this, _, window, cx| {
                                this.editing_block = None;
                                this.focus(window, cx);
                                cx.notify();
                            }))
                            .child("Done"),
                    ),
            )
            .child(
                div()
                    .w_full()
                    .min_w_0()
                    .rounded(r(RADIUS_SM))
                    .border_1()
                    .border_color(palette.border)
                    .bg(editor_bg)
                    .text_color(palette.text)
                    .font_family(mono)
                    .text_size(r(12.5))
                    .line_height(r(19.))
                    .child(BaseTextarea::new(&edit.input)),
            )
            .into_any_element()
    }

    fn render_styled_visual(
        visual: &VisualText,
        state: &LatexBufferState,
        palette: &Palette,
        fonts: &EditorFonts,
        style: StyledVisualStyle,
    ) -> gpui_kit::AnyElement {
        if visual.display.is_empty() {
            return div().w_full().min_w_0().text_size(r(style.size_px)).line_height(r(style.lh_px)).into_any_element();
        }
        if visual.inline_math.is_empty() {
            let runs = visual_block_runs(
                visual,
                state,
                palette,
                fonts.serif.clone(),
                fonts.mono.clone(),
                style.bold,
                style.color,
            );
            return div()
                .w_full()
                .min_w_0()
                .font_family(fonts.serif.clone())
                .text_size(r(style.size_px))
                .line_height(r(style.lh_px))
                .text_color(style.color)
                .when(style.centered, |this| this.text_center())
                .child(gpui_kit::StyledText::new(SharedString::from(visual.display.clone())).with_runs(runs))
                .into_any_element();
        }
        let baseline = (style.lh_px - style.size_px) * 0.5 + style.size_px * 0.82;
        let mut pieces: Vec<gpui_kit::AnyElement> = Vec::new();
        let mut pos = 0usize;
        let push_words = |pieces: &mut Vec<gpui_kit::AnyElement>, slice: &str| {
            let mut word = String::new();
            for ch in slice.chars() {
                word.push(ch);
                if ch == ' ' {
                    let mut el = div()
                        .max_w_full()
                        .font_family(fonts.serif.clone())
                        .text_size(r(style.size_px))
                        .line_height(r(style.lh_px))
                        .text_color(style.color);
                    if style.bold {
                        el = el.font_weight(FontWeight::BOLD);
                    }
                    pieces.push(el.child(std::mem::take(&mut word)).into_any_element());
                }
            }
            if !word.is_empty() {
                let mut el = div()
                    .max_w_full()
                    .font_family(fonts.serif.clone())
                    .text_size(r(style.size_px))
                    .line_height(r(style.lh_px))
                    .text_color(style.color);
                if style.bold {
                    el = el.font_weight(FontWeight::BOLD);
                }
                pieces.push(el.child(word).into_any_element());
            }
        };
        for span in &visual.inline_math {
            if span.display_range.start < pos || span.display_range.end > visual.display.len() {
                continue;
            }
            if span.display_range.start > pos {
                push_words(&mut pieces, &visual.display[pos..span.display_range.start]);
            }
            match crate::math::render(&span.tex, false).ok() {
                Some(m) => {
                    let w = m.width_em * style.size_px * 1.05;
                    let h = m.height_em * style.size_px * 1.05;
                    let descent = (m.height_em - m.baseline_em) * style.size_px * 1.05;
                    let below = (style.lh_px - baseline - descent).max(0.0);
                    pieces.push(
                        div()
                            .flex_none()
                            .pb(r(below))
                            .child(svg().data(&m.svg).flex_none().w(r(w)).h(r(h)).text_color(style.color))
                            .into_any_element(),
                    );
                }
                None => push_words(&mut pieces, &visual.display[span.display_range.clone()]),
            }
            pos = span.display_range.end;
        }
        if pos < visual.display.len() {
            push_words(&mut pieces, &visual.display[pos..]);
        }
        div()
            .w_full()
            .min_w_0()
            .flex()
            .flex_wrap()
            .items_end()
            .when(style.centered, |this| this.justify_center())
            .children(pieces)
            .into_any_element()
    }

    fn render_visual(
        &mut self,
        entity: &Entity<Self>,
        palette: &Palette,
        fonts: EditorFonts,
        pass: RenderPass,
        cx: &mut Context<Self>,
    ) -> gpui_kit::AnyElement {
        let palette = *palette;
        let scale = pass.scale;
        let colors = pass.colors;
        let id_prefix = if pass.interactive { "" } else { "out-" };
        let EditorFonts { serif, mono } = fonts.clone();
        let state = self.state.clone();
        let doc = self.ensure_visual().clone();
        let graphics_paths = doc.graphics_paths.clone();
        let has_editable = doc.title.is_some() || doc.blocks.iter().any(|b| b.content_range().is_some());
        let title_has_head = doc.title.as_ref().is_some_and(|(r, _)| state.head >= r.start && state.head <= r.end);
        let head_in_editable = title_has_head
            || doc
                .blocks
                .iter()
                .filter_map(VisualBlock::content_range)
                .any(|r| state.head >= r.start && state.head <= r.end);
        let mut fallback_assigned = false;
        let fallback_offset = state
            .text
            .find("\\begin{document}")
            .map(|p| state.text[p..].find('\n').map_or(state.text.len(), |n| p + n + 1))
            .unwrap_or(0);
        let newlines: Vec<usize> = state.text.match_indices('\n').map(|(i, _)| i).collect();
        let mut pending_rows: Vec<(usize, usize, f32, gpui_kit::AnyElement)> = Vec::with_capacity(doc.blocks.len() + 2);

        if doc.title.is_some() || doc.author.is_some() || doc.date.is_some() {
            let header_line = doc.title.as_ref().map(|(range, _)| line_number_at(&newlines, range.start)).or(Some(1));
            let line_start = header_line.unwrap_or(1);
            let mut header =
                div().mb(r(26.)).pb(r(16.)).border_b_1().border_color(palette.border_soft).flex().flex_col().gap(r(6.));
            if let Some((title_range, title_inline)) = doc.title {
                let (title_inline, inline_maths) = prepare_inline_math_visual(
                    &state.text,
                    &title_inline,
                    state.head,
                    30. * scale,
                    38. * scale,
                    palette.text,
                );
                let runs =
                    visual_block_runs(&title_inline, &state, &palette, serif.clone(), mono.clone(), true, palette.text);
                let accept_fallback_input = !head_in_editable && !fallback_assigned;
                if accept_fallback_input {
                    fallback_assigned = true;
                }
                header = header.child(LatexTextElement {
                    editor: entity.clone(),
                    src_start: title_range.start,
                    src_end: title_range.end,
                    text: SharedString::from(title_inline.display.clone()),
                    runs,
                    font_size: px(30.) * scale,
                    line_height: px(38.) * scale,
                    visual: Some(title_inline),
                    inline_maths,
                    placeholder: None,
                    accept_fallback_input,
                    colors,
                    interactive: pass.interactive,
                    motion_blur_px: pass.motion_blur_px,
                });
            }
            if let Some(author) = doc.author {
                header = header
                    .child(div().font_family(serif.clone()).text_size(r(15.)).text_color(palette.text_2).child(author));
            }
            if let Some(date) = doc.date {
                header = header
                    .child(div().font_family(serif.clone()).text_size(r(13.)).text_color(palette.text_3).child(date));
            }
            pending_rows.push((line_start, line_start, 8., header.into_any_element()));
        }

        let mut matched_edit_block = false;
        for (idx, block) in doc.blocks.into_iter().enumerate() {
            let full = block.full_range();
            let line_start = line_number_at(&newlines, full.start);
            let line_end = line_number_at(&newlines, full.end.saturating_sub(1).max(full.start));
            match block {
                VisualBlock::Heading { level, number, content_range, inline, .. } => {
                    let (size_px, lh_px, mt, mb, bold) = match level {
                        0 => (26., 34., 28., 10., true),
                        1 => (21., 28., 24., 8., true),
                        2 => (17.5, 25., 18., 6., true),
                        3 => (15.5, 23., 14., 5., true),
                        _ => (15., 22., 12., 4., true),
                    };
                    let (inline, inline_maths) = prepare_inline_math_visual(
                        &state.text,
                        &inline,
                        state.head,
                        size_px * scale,
                        lh_px * scale,
                        palette.text,
                    );
                    let runs =
                        visual_block_runs(&inline, &state, &palette, serif.clone(), mono.clone(), bold, palette.text);
                    let accept_fallback_input = !head_in_editable && !fallback_assigned;
                    if accept_fallback_input {
                        fallback_assigned = true;
                    }
                    let elem = LatexTextElement {
                        editor: entity.clone(),
                        src_start: content_range.start,
                        src_end: content_range.end,
                        text: SharedString::from(inline.display.clone()),
                        runs,
                        font_size: px(size_px) * scale,
                        line_height: px(lh_px) * scale,
                        visual: Some(inline),
                        inline_maths,
                        placeholder: None,
                        accept_fallback_input,
                        colors,
                        interactive: pass.interactive,
                        motion_blur_px: pass.motion_blur_px,
                    };
                    let row = if let Some(num) = number {
                        div()
                            .flex()
                            .items_baseline()
                            .gap(r(10.))
                            .child(
                                div()
                                    .flex_none()
                                    .font_family(serif.clone())
                                    .text_size(r(size_px))
                                    .line_height(r(lh_px))
                                    .font_weight(FontWeight::BOLD)
                                    .text_color(palette.text_3)
                                    .child(num),
                            )
                            .child(div().flex_1().min_w_0().child(elem))
                            .into_any_element()
                    } else {
                        elem.into_any_element()
                    };
                    pending_rows.push((
                        line_start,
                        line_end,
                        mt + 2.,
                        div().pt(r(mt)).pb(r(mb)).child(row).into_any_element(),
                    ));
                }
                VisualBlock::Paragraph { range, inline } => {
                    let (inline, inline_maths) = prepare_inline_math_visual(
                        &state.text,
                        &inline,
                        state.head,
                        16. * scale,
                        28. * scale,
                        palette.text,
                    );
                    let runs =
                        visual_block_runs(&inline, &state, &palette, serif.clone(), mono.clone(), false, palette.text);
                    let accept_fallback_input = !head_in_editable && !fallback_assigned;
                    if accept_fallback_input {
                        fallback_assigned = true;
                    }
                    let elem = LatexTextElement {
                        editor: entity.clone(),
                        src_start: range.start,
                        src_end: range.end,
                        text: SharedString::from(inline.display.clone()),
                        runs,
                        font_size: px(16.) * scale,
                        line_height: px(28.) * scale,
                        visual: Some(inline),
                        inline_maths,
                        placeholder: None,
                        accept_fallback_input,
                        colors,
                        interactive: pass.interactive,
                        motion_blur_px: pass.motion_blur_px,
                    };
                    pending_rows.push((line_start, line_end, 3., div().pb(r(14.)).child(elem).into_any_element()));
                }
                VisualBlock::Abstract { paragraphs, .. } => {
                    let mut box_el = div()
                        .my(r(14.))
                        .px(r(18.))
                        .py(r(14.))
                        .rounded(r(RADIUS_MD))
                        .bg(fade(palette.sidebar, 0.7))
                        .flex()
                        .flex_col()
                        .gap(r(10.))
                        .child(
                            div()
                                .text_size(r(11.))
                                .font_weight(FontWeight::BOLD)
                                .text_color(palette.text_3)
                                .child("ABSTRACT"),
                        );
                    for (p_range, p_inline) in paragraphs {
                        let (p_inline, inline_maths) = prepare_inline_math_visual(
                            &state.text,
                            &p_inline,
                            state.head,
                            15. * scale,
                            25. * scale,
                            palette.text_2,
                        );
                        let runs = visual_block_runs(
                            &p_inline,
                            &state,
                            &palette,
                            serif.clone(),
                            mono.clone(),
                            false,
                            palette.text_2,
                        );
                        let accept_fallback_input = !head_in_editable && !fallback_assigned;
                        if accept_fallback_input {
                            fallback_assigned = true;
                        }
                        box_el = box_el.child(LatexTextElement {
                            editor: entity.clone(),
                            src_start: p_range.start,
                            src_end: p_range.end,
                            text: SharedString::from(p_inline.display.clone()),
                            runs,
                            font_size: px(15.) * scale,
                            line_height: px(25.) * scale,
                            visual: Some(p_inline),
                            inline_maths,
                            placeholder: None,
                            accept_fallback_input,
                            colors,
                            interactive: pass.interactive,
                            motion_blur_px: pass.motion_blur_px,
                        });
                    }
                    pending_rows.push((line_start, line_end, 16., box_el.into_any_element()));
                }
                VisualBlock::ListItem { ordered, ordinal, depth, content_range, inline, .. } => {
                    let marker =
                        if ordered { format!("{ordinal}.") } else { ["•", "◦", "▪"][depth % 3].to_owned() };
                    let (inline, inline_maths) = prepare_inline_math_visual(
                        &state.text,
                        &inline,
                        state.head,
                        16. * scale,
                        27. * scale,
                        palette.text,
                    );
                    let runs =
                        visual_block_runs(&inline, &state, &palette, serif.clone(), mono.clone(), false, palette.text);
                    let accept_fallback_input = !head_in_editable && !fallback_assigned;
                    if accept_fallback_input {
                        fallback_assigned = true;
                    }
                    let elem = LatexTextElement {
                        editor: entity.clone(),
                        src_start: content_range.start,
                        src_end: content_range.end,
                        text: SharedString::from(inline.display.clone()),
                        runs,
                        font_size: px(16.) * scale,
                        line_height: px(27.) * scale,
                        visual: Some(inline),
                        inline_maths,
                        placeholder: None,
                        accept_fallback_input,
                        colors,
                        interactive: pass.interactive,
                        motion_blur_px: pass.motion_blur_px,
                    };
                    pending_rows.push((
                        line_start,
                        line_end,
                        3.,
                        div()
                            .pl(r(22. + depth as f32 * 18.))
                            .pb(r(6.))
                            .flex()
                            .items_start()
                            .gap(r(8.))
                            .child(
                                div()
                                    .w(r(18.))
                                    .flex_none()
                                    .text_right()
                                    .font_family(serif.clone())
                                    .text_size(r(16.))
                                    .line_height(r(27.))
                                    .text_color(palette.text_2)
                                    .child(marker),
                            )
                            .child(div().flex_1().min_w_0().child(elem))
                            .into_any_element(),
                    ));
                }
                VisualBlock::Quote { content_range, inline, .. } => {
                    let (inline, inline_maths) = prepare_inline_math_visual(
                        &state.text,
                        &inline,
                        state.head,
                        15.5 * scale,
                        26. * scale,
                        palette.text_2,
                    );
                    let runs = visual_block_runs(
                        &inline,
                        &state,
                        &palette,
                        serif.clone(),
                        mono.clone(),
                        false,
                        palette.text_2,
                    );
                    let accept_fallback_input = !head_in_editable && !fallback_assigned;
                    if accept_fallback_input {
                        fallback_assigned = true;
                    }
                    let elem = LatexTextElement {
                        editor: entity.clone(),
                        src_start: content_range.start,
                        src_end: content_range.end,
                        text: SharedString::from(inline.display.clone()),
                        runs,
                        font_size: px(15.5) * scale,
                        line_height: px(26.) * scale,
                        visual: Some(inline),
                        inline_maths,
                        placeholder: None,
                        accept_fallback_input,
                        colors,
                        interactive: pass.interactive,
                        motion_blur_px: pass.motion_blur_px,
                    };
                    pending_rows.push((
                        line_start,
                        line_end,
                        12.,
                        div()
                            .my(r(10.))
                            .pl(r(14.))
                            .border_l(r(3.))
                            .border_color(palette.border)
                            .child(elem)
                            .into_any_element(),
                    ));
                }
                VisualBlock::DisplayMath { inner_range, tex, .. } => {
                    let is_editing = !matched_edit_block
                        && self
                            .editing_block
                            .as_ref()
                            .is_some_and(|e| e.wrap_newlines && edit_matches_block(&e.range, &inner_range));
                    if is_editing {
                        matched_edit_block = true;
                    }
                    let rendered = crate::math::render(&tex, true);
                    let math_view = match rendered {
                        Ok(m) => {
                            let h = (m.height_em * 18.).clamp(18., 220.);
                            let w = (m.width_em * 18.).max(18.);
                            svg().data(&m.svg).w(r(w)).h(r(h)).text_color(palette.text).into_any_element()
                        }
                        Err(_) => div()
                            .font_family(mono.clone())
                            .text_size(r(13.))
                            .text_color(palette.text_2)
                            .child(tex.clone())
                            .into_any_element(),
                    };
                    let inner_for_click = inner_range.clone();
                    let edit_box = is_editing
                        .then(|| {
                            self.editing_block.as_ref().map(|edit| {
                                div()
                                    .mt(r(10.))
                                    .pt(r(10.))
                                    .w_full()
                                    .min_w_0()
                                    .border_t_1()
                                    .border_color(palette.border_soft)
                                    .child(self.render_block_code_editor(
                                        SharedString::from(format!("{id_prefix}math-done-{idx}")),
                                        edit,
                                        &palette,
                                        mono.clone(),
                                        cx,
                                    ))
                            })
                        })
                        .flatten();
                    pending_rows.push((
                        line_start,
                        line_end,
                        18.,
                        div()
                            .id(SharedString::from(format!("{id_prefix}visual-math-{idx}")))
                            .my(r(14.))
                            .px(r(16.))
                            .py(r(12.))
                            .w_full()
                            .min_w_0()
                            .rounded(r(RADIUS_MD))
                            .when(is_editing, |this| {
                                this.bg(palette.elevated).border_1().border_color(palette.border_soft)
                            })
                            .when(!is_editing && pass.interactive && !self.state.read_only, |this| {
                                this.cursor_pointer().hover(move |s| s.bg(fade(palette.hover, 0.45)))
                            })
                            .flex()
                            .flex_col()
                            .items_center()
                            .when(pass.interactive, |this| {
                                this.on_mouse_down(MouseButton::Left, |_, _, cx| cx.stop_propagation()).on_click(
                                    cx.listener(move |this, _, window, cx| {
                                        if !is_editing && !this.state.read_only {
                                            this.start_block_edit(
                                                inner_for_click.clone(),
                                                true,
                                                "Equation",
                                                window,
                                                cx,
                                            );
                                        }
                                    }),
                                )
                            })
                            .child(math_view)
                            .children(edit_box)
                            .into_any_element(),
                    ));
                }
                VisualBlock::Table { range, caption, rows } => {
                    let is_editing = !matched_edit_block
                        && self
                            .editing_block
                            .as_ref()
                            .is_some_and(|e| !e.wrap_newlines && edit_matches_block(&e.range, &range));
                    if is_editing {
                        matched_edit_block = true;
                    }
                    let edit_box = is_editing
                        .then(|| {
                            self.editing_block.as_ref().map(|edit| {
                                div()
                                    .mt(r(6.))
                                    .pt(r(10.))
                                    .w_full()
                                    .min_w_0()
                                    .border_t_1()
                                    .border_color(palette.border_soft)
                                    .child(self.render_block_code_editor(
                                        SharedString::from(format!("{id_prefix}table-done-{idx}")),
                                        edit,
                                        &palette,
                                        mono.clone(),
                                        cx,
                                    ))
                            })
                        })
                        .flatten();
                    let range_for_click = range.clone();
                    let mut container = div()
                        .id(SharedString::from(format!("{id_prefix}visual-table-{idx}")))
                        .my(r(18.))
                        .p(r(10.))
                        .w_full()
                        .min_w_0()
                        .rounded(r(RADIUS_MD))
                        .when(is_editing, |this| this.bg(palette.elevated).border_1().border_color(palette.border_soft))
                        .when(!is_editing && pass.interactive && !self.state.read_only, |this| {
                            this.cursor_pointer().hover(move |s| s.bg(fade(palette.hover, 0.45)))
                        })
                        .flex()
                        .flex_col()
                        .gap(r(8.))
                        .when(pass.interactive, |this| {
                            this.on_mouse_down(MouseButton::Left, |_, _, cx| cx.stop_propagation()).on_click(
                                cx.listener(move |this, _, window, cx| {
                                    if !is_editing && !this.state.read_only {
                                        this.start_block_edit(
                                            range_for_click.clone(),
                                            false,
                                            "Table source",
                                            window,
                                            cx,
                                        );
                                    }
                                }),
                            )
                        });
                    if !rows.is_empty() {
                        let col_count = rows.iter().map(Vec::len).max().unwrap_or(1).max(1);
                        let mut grid = div()
                            .w_full()
                            .min_w_0()
                            .rounded(r(RADIUS_MD))
                            .border_1()
                            .border_color(palette.border_soft)
                            .overflow_hidden();
                        for (r_idx, row) in rows.iter().enumerate() {
                            let is_header = r_idx == 0;
                            let mut row_el = div()
                                .w_full()
                                .flex()
                                .items_stretch()
                                .when(r_idx > 0, |this| this.border_t_1().border_color(palette.border_soft))
                                .when(is_header, |this| this.bg(palette.sidebar));
                            for c_idx in 0..col_count {
                                let cell_el = if let Some(cell) = row.get(c_idx) {
                                    Self::render_styled_visual(
                                        cell,
                                        &state,
                                        &palette,
                                        &fonts,
                                        StyledVisualStyle {
                                            size_px: 13.,
                                            lh_px: 20.,
                                            bold: is_header,
                                            centered: false,
                                            color: if is_header { palette.text } else { palette.text_2 },
                                        },
                                    )
                                } else {
                                    div().into_any_element()
                                };
                                row_el = row_el.child(
                                    div()
                                        .flex_1()
                                        .min_w_0()
                                        .overflow_hidden()
                                        .px(r(10.))
                                        .py(r(7.))
                                        .when(c_idx > 0, |this| this.border_l_1().border_color(palette.border_soft))
                                        .child(cell_el),
                                );
                            }
                            grid = grid.child(row_el);
                        }
                        container = container.child(grid);
                    }
                    if let Some(cap) = caption {
                        container =
                            container.child(div().w_full().min_w_0().px(r(12.)).child(Self::render_styled_visual(
                                &cap,
                                &state,
                                &palette,
                                &fonts,
                                StyledVisualStyle {
                                    size_px: 13.,
                                    lh_px: 19.,
                                    bold: false,
                                    centered: true,
                                    color: palette.text_3,
                                },
                            )));
                    }
                    container = container.children(edit_box);
                    pending_rows.push((line_start, line_end, 18., container.into_any_element()));
                }
                VisualBlock::Figure { range, images, plots, caption } => {
                    let is_editing = !matched_edit_block
                        && self
                            .editing_block
                            .as_ref()
                            .is_some_and(|e| !e.wrap_newlines && edit_matches_block(&e.range, &range));
                    if !is_editing && images.is_empty() && plots.is_empty() && caption.is_none() {
                        continue;
                    }
                    if is_editing {
                        matched_edit_block = true;
                    }
                    let edit_label = if !plots.is_empty() { "Graph source" } else { "Figure source" };
                    let edit_box = is_editing
                        .then(|| {
                            self.editing_block.as_ref().map(|edit| {
                                div()
                                    .mt(r(6.))
                                    .pt(r(10.))
                                    .w_full()
                                    .min_w_0()
                                    .border_t_1()
                                    .border_color(palette.border_soft)
                                    .child(self.render_block_code_editor(
                                        SharedString::from(format!("{id_prefix}figure-done-{idx}")),
                                        edit,
                                        &palette,
                                        mono.clone(),
                                        cx,
                                    ))
                            })
                        })
                        .flatten();
                    let range_for_click = range.clone();
                    let mut container = div()
                        .id(SharedString::from(format!("{id_prefix}visual-figure-{idx}")))
                        .my(r(18.))
                        .p(r(10.))
                        .w_full()
                        .min_w_0()
                        .rounded(r(RADIUS_MD))
                        .when(is_editing, |this| this.bg(palette.elevated).border_1().border_color(palette.border_soft))
                        .when(!is_editing && pass.interactive && !self.state.read_only, |this| {
                            this.cursor_pointer().hover(move |s| s.bg(fade(palette.hover, 0.45)))
                        })
                        .flex()
                        .flex_col()
                        .items_center()
                        .gap(r(8.))
                        .when(pass.interactive, |this| {
                            this.on_mouse_down(MouseButton::Left, |_, _, cx| cx.stop_propagation()).on_click(
                                cx.listener(move |this, _, window, cx| {
                                    if !is_editing && !this.state.read_only {
                                        this.start_block_edit(range_for_click.clone(), false, edit_label, window, cx);
                                    }
                                }),
                            )
                        });
                    for plot in &plots {
                        container = container.child(render_pgfplot(plot, &palette, &fonts, scale));
                    }
                    if !images.is_empty() {
                        let multi = images.len() > 1;
                        let mut img_wrap = div().w_full().min_w_0().flex().items_center().justify_center();
                        if multi {
                            img_wrap = img_wrap.flex_wrap().gap(r(12.));
                        }
                        for (img_idx, raw_path) in images.iter().enumerate() {
                            let resolved = crate::project_fs::resolve_project_image(
                                &self.root_path,
                                &self.relative_path,
                                &graphics_paths,
                                raw_path,
                            );
                            let el = if let Some(path) = resolved {
                                let fallback_name = raw_path.clone();
                                let fallback_mono = mono.clone();
                                div().max_w_full().overflow_hidden().flex().justify_center().child(
                                    img(path)
                                        .id(SharedString::from(format!("{id_prefix}latex-fig-{idx}-{img_idx}")))
                                        .max_w_full()
                                        .max_h(r(420.))
                                        .object_fit(ObjectFit::Contain)
                                        .rounded(r(RADIUS_SM))
                                        .with_fallback(move || {
                                            div()
                                                .px(r(14.))
                                                .py(r(10.))
                                                .rounded(r(RADIUS_SM))
                                                .border_1()
                                                .border_dashed()
                                                .border_color(palette.border)
                                                .bg(palette.sidebar)
                                                .font_family(fallback_mono.clone())
                                                .text_size(r(12.))
                                                .text_color(palette.text_3)
                                                .child(format!("Could not display image: {fallback_name}"))
                                                .into_any_element()
                                        }),
                                )
                            } else {
                                div()
                                    .px(r(14.))
                                    .py(r(10.))
                                    .rounded(r(RADIUS_SM))
                                    .border_1()
                                    .border_dashed()
                                    .border_color(palette.border)
                                    .bg(palette.sidebar)
                                    .font_family(mono.clone())
                                    .text_size(r(12.))
                                    .text_color(palette.text_3)
                                    .child(raw_path.clone())
                            };
                            img_wrap = img_wrap.child(el);
                        }
                        container = container.child(img_wrap);
                    }
                    if let Some(cap) = caption {
                        container =
                            container.child(div().w_full().min_w_0().px(r(12.)).child(Self::render_styled_visual(
                                &cap,
                                &state,
                                &palette,
                                &fonts,
                                StyledVisualStyle {
                                    size_px: 13.,
                                    lh_px: 19.,
                                    bold: false,
                                    centered: true,
                                    color: palette.text_3,
                                },
                            )));
                    }
                    container = container.children(edit_box);
                    pending_rows.push((line_start, line_end, 20., container.into_any_element()));
                }
                VisualBlock::InputRef { target, .. } => {
                    let Some(rel) =
                        crate::project_fs::resolve_included_tex(&self.root_path, &self.relative_path, &target)
                    else {
                        continue;
                    };
                    let title = crate::project_fs::first_heading_title(&self.root_path, &rel)
                        .unwrap_or_else(|| target.rsplit('/').next().unwrap_or(&target).to_owned());
                    let rel_open = rel.clone();
                    pending_rows.push((
                        line_start,
                        line_end,
                        14.,
                        div()
                            .id(SharedString::from(format!("{id_prefix}input-ref-{idx}")))
                            .my(r(6.))
                            .px(r(14.))
                            .py(r(10.))
                            .rounded(r(RADIUS_MD))
                            .border_1()
                            .border_color(palette.border_soft)
                            .bg(fade(palette.sidebar, 0.55))
                            .flex()
                            .items_center()
                            .justify_between()
                            .gap(r(12.))
                            .when(pass.interactive, |this| {
                                this.cursor_pointer()
                                    .hover(move |s| s.bg(palette.hover).border_color(palette.border))
                                    .on_mouse_down(MouseButton::Left, |_, _, cx| cx.stop_propagation())
                                    .on_click(cx.listener(move |_, _, _, cx| {
                                        cx.emit(LatexEditorEvent::OpenFile(rel_open.clone()));
                                    }))
                            })
                            .child(
                                div()
                                    .flex()
                                    .flex_col()
                                    .gap(r(2.))
                                    .min_w_0()
                                    .child(
                                        div()
                                            .font_family(serif.clone())
                                            .text_size(r(15.))
                                            .font_weight(FontWeight::SEMIBOLD)
                                            .text_color(palette.text)
                                            .truncate()
                                            .child(title),
                                    )
                                    .child(
                                        div()
                                            .font_family(mono.clone())
                                            .text_size(r(11.))
                                            .text_color(palette.text_3)
                                            .truncate()
                                            .child(rel),
                                    ),
                            )
                            .child(icon("chevron-right").size(15.).color(palette.text_3))
                            .into_any_element(),
                    ));
                }
            }
        }

        if !matched_edit_block && let Some(edit) = self.editing_block.as_ref() {
            let edit_line_start = line_number_at(&newlines, edit.range.start);
            let edit_line_end = line_number_at(&newlines, edit.range.end.saturating_sub(1).max(edit.range.start));
            let card = div()
                .id(SharedString::from(format!("{id_prefix}visual-block-fallback")))
                .my(r(14.))
                .p(r(12.))
                .w_full()
                .min_w_0()
                .rounded(r(RADIUS_MD))
                .bg(palette.elevated)
                .border_1()
                .border_color(palette.border_soft)
                .when(pass.interactive, |this| this.on_mouse_down(MouseButton::Left, |_, _, cx| cx.stop_propagation()))
                .child(self.render_block_code_editor(
                    SharedString::from(format!("{id_prefix}block-done-fallback")),
                    edit,
                    &palette,
                    mono.clone(),
                    cx,
                ));
            let insert_at =
                pending_rows.iter().position(|(ls, _, _, _)| *ls > edit_line_start).unwrap_or(pending_rows.len());
            pending_rows.insert(insert_at, (edit_line_start, edit_line_end, 14., card.into_any_element()));
        }

        if !has_editable {
            let fallback_line = line_number_at(&newlines, fallback_offset);
            let empty_elem = LatexTextElement {
                editor: entity.clone(),
                src_start: fallback_offset,
                src_end: fallback_offset,
                text: SharedString::from(""),
                runs: vec![TextRun {
                    len: 0,
                    font: font(serif.clone()),
                    color: palette.text,
                    background_color: None,
                    underline: None,
                    strikethrough: None,
                }],
                font_size: px(16.) * scale,
                line_height: px(28.) * scale,
                visual: None,
                inline_maths: Vec::new(),
                placeholder: Some((SharedString::from("Start writing…"), palette.text_3)),
                accept_fallback_input: true,
                colors,
                interactive: pass.interactive,
                motion_blur_px: pass.motion_blur_px,
            };
            pending_rows.push((
                fallback_line,
                fallback_line,
                3.,
                div().pb(r(14.)).child(empty_elem).into_any_element(),
            ));
        }

        let last_idx = pending_rows.len().saturating_sub(1);
        let children: Vec<gpui_kit::AnyElement> = pending_rows
            .into_iter()
            .enumerate()
            .map(|(row_idx, (line_start, line_end, gutter_pt, body))| {
                let probe = RowProbe {
                    editor: entity.clone(),
                    line_start,
                    line_end,
                    gutter_pt,
                    is_last: row_idx == last_idx,
                    secondary: !pass.interactive,
                };
                visual_row(probe, body)
            })
            .collect();

        div()
            .w_full()
            .min_h_full()
            .flex()
            .flex_col()
            .child(div().w_full().h(r(50.)))
            .children(children)
            .child(div().w_full().flex_1().min_h(r(80.)))
            .into_any_element()
    }
}

#[cfg(test)]
mod tests {
    use super::{
        MODE_SLIDE_MID_BOOST, TEXT_MAX_MOTION_BLUR_PX, centered_scroll_for_span, edit_matches_block,
        gutter_blur_params, line_number_at, prepare_inline_math_visual, select_row_for_line, should_commit_swipe,
        slide_ease, slide_pane_offsets, text_motion_blur_px, transition_duration_secs, visible_line_span_in_viewport,
    };

    #[test]
    fn computes_one_based_line_numbers() {
        let text = "first\nsecond\nthird";
        let newlines: Vec<usize> = text.match_indices('\n').map(|(i, _)| i).collect();
        assert_eq!(line_number_at(&newlines, 0), 1);
        assert_eq!(line_number_at(&newlines, 5), 1);
        assert_eq!(line_number_at(&newlines, 6), 2);
        assert_eq!(line_number_at(&newlines, 12), 2);
        assert_eq!(line_number_at(&newlines, 13), 3);
        assert_eq!(line_number_at(&[], 0), 1);
    }

    #[test]
    fn picks_visible_line_span_in_viewport() {
        assert_eq!(visible_line_span_in_viewport(&[], 100.0, 500.0), None);
        assert_eq!(visible_line_span_in_viewport(&[(10, 12, 100.0, 120.0)], 100.0, 100.0), None);

        let rows = vec![
            (5, 6, 60.0, 90.0),
            (8, 10, 90.0, 130.0),
            (12, 15, 130.0, 170.0),
            (20, 24, 170.0, 490.0),
            (30, 32, 490.0, 540.0),
        ];
        assert_eq!(visible_line_span_in_viewport(&rows, 100.0, 500.0), Some((12, 24)));

        let within_tol = vec![(8, 9, 97.0, 130.0), (12, 15, 130.0, 503.0)];
        assert_eq!(visible_line_span_in_viewport(&within_tol, 100.0, 500.0), Some((8, 15)));

        let tall_block = vec![(15, 22, 20.0, 620.0), (25, 28, 620.0, 660.0)];
        assert_eq!(visible_line_span_in_viewport(&tall_block, 100.0, 500.0), Some((15, 22)));
    }

    #[test]
    fn centers_scroll_evenly_for_line_span() {
        assert_eq!(centered_scroll_for_span(&[], 1, 5, 400.0, 800.0), None);
        assert_eq!(centered_scroll_for_span(&[(1, 1, 0.0, 20.0)], 1, 1, 0.0, 800.0), None);

        let rows = vec![
            (1, 5, 0.0, 100.0),
            (10, 10, 200.0, 240.0),
            (15, 20, 300.0, 400.0),
            (30, 35, 700.0, 1000.0),
            (40, 45, 1050.0, 1200.0),
        ];
        assert_eq!(centered_scroll_for_span(&rows, 10, 20, 400.0, 800.0), Some(100.0));
        assert_eq!(centered_scroll_for_span(&rows, 10, 35, 400.0, 800.0), Some(400.0));
        assert_eq!(centered_scroll_for_span(&rows, 1, 5, 400.0, 800.0), Some(0.0));
        assert_eq!(centered_scroll_for_span(&rows, 40, 45, 400.0, 800.0), Some(800.0));
        assert_eq!(centered_scroll_for_span(&rows, 10, 10, 400.0, 800.0), Some(20.0));
        assert_eq!(centered_scroll_for_span(&rows, 7, 12, 400.0, 800.0), Some(100.0));
    }

    #[test]
    fn selects_matching_or_nearest_row_for_line() {
        assert_eq!(select_row_for_line(&[], 10), None);

        let rows = vec![(12, 12), (25, 25), (30, 42), (50, 55)];
        assert_eq!(select_row_for_line(&rows, 25), Some(1));
        assert_eq!(select_row_for_line(&rows, 35), Some(2));
        assert_eq!(select_row_for_line(&rows, 1), Some(0));
        assert_eq!(select_row_for_line(&rows, 45), Some(3));
        assert_eq!(select_row_for_line(&rows, 99), Some(3));

        let unordered = vec![(40, 40), (10, 15), (20, 25)];
        assert_eq!(select_row_for_line(&unordered, 5), Some(1));
        assert_eq!(select_row_for_line(&unordered, 18), Some(2));
        assert_eq!(select_row_for_line(&unordered, 60), Some(0));
    }

    #[test]
    fn slide_pane_offsets_keep_panes_joined() {
        let width = 800.0;
        assert_eq!(slide_pane_offsets(width, 0.0, true), (0.0, width));
        assert_eq!(slide_pane_offsets(width, 1.0, true), (-width, 0.0));
        assert_eq!(slide_pane_offsets(width, 0.0, false), (0.0, -width));
        assert_eq!(slide_pane_offsets(width, 1.0, false), (width, 0.0));

        for t in [0.0, 0.25, 0.5, 0.75, 1.0] {
            let (out_x, in_x) = slide_pane_offsets(width, t, true);
            assert!((in_x - (out_x + width)).abs() < 1e-3);
            let (out_x_rev, in_x_rev) = slide_pane_offsets(width, t, false);
            assert!((out_x_rev - (in_x_rev + width)).abs() < 1e-3);
        }
    }

    #[test]
    fn prepares_inline_math_placeholders_and_editing_source() {
        let src = "Sum $\\frac{1}{P} \\sum_{k=1}^{P} s_{k,j}$ and \\cite{foo}.";
        let visual = crate::latex::parser::parse_inline(src, 0..src.len());
        let color = gpui_kit::black();

        let (rendered_vis, overlays) = prepare_inline_math_visual(src, &visual, 0, 16.0, 28.0, color);
        assert_eq!(overlays.len(), 1);
        assert!(overlays[0].svg_w > 0.0 && overlays[0].svg_h > 0.0);
        assert!(rendered_vis.display[overlays[0].display_range.clone()].chars().all(|c| c == '\u{00A0}'));
        assert_eq!(rendered_vis.inline_math[0].display_range, overlays[0].display_range);
        assert_eq!(rendered_vis.references.len(), 1);
        let rf = &rendered_vis.references[0];
        assert_eq!(&rendered_vis.display[rf.display_range.clone()], "[foo]");

        let click_pos = rendered_vis.inline_math[0].inner_source_range.end;
        let (editing_vis, edit_overlays) = prepare_inline_math_visual(src, &visual, click_pos, 16.0, 28.0, color);
        assert!(edit_overlays.is_empty());
        assert!(editing_vis.display.contains("$\\frac{1}{P} \\sum_{k=1}^{P} s_{k,j}$"));
    }

    #[test]
    fn matches_edited_block_ranges() {
        assert!(edit_matches_block(&(10..50), &(10..50)));
        assert!(edit_matches_block(&(10..50), &(10..80)));
        assert!(edit_matches_block(&(10..50), &(14..46)));
        assert!(!edit_matches_block(&(10..50), &(14..14)));
        assert!(!edit_matches_block(&(10..50), &(55..90)));
        assert!(!edit_matches_block(&(10..50), &(0..50)));
    }

    #[test]
    fn slide_ease_boosts_midpoint_speed_by_eighty_percent() {
        assert_eq!(slide_ease(0.0, MODE_SLIDE_MID_BOOST), 0.0);
        assert!((slide_ease(0.5, MODE_SLIDE_MID_BOOST) - 0.5).abs() < 1e-5);
        assert_eq!(slide_ease(1.0, MODE_SLIDE_MID_BOOST), 1.0);
        let mut prev = -1.0;
        for i in 0..=100 {
            let v = slide_ease(i as f32 / 100.0, MODE_SLIDE_MID_BOOST);
            assert!(v > prev);
            prev = v;
        }
        let h = 1e-3;
        let v_start = (slide_ease(h, MODE_SLIDE_MID_BOOST) - slide_ease(0.0, MODE_SLIDE_MID_BOOST)) / h;
        let v_mid = (slide_ease(0.5 + h, MODE_SLIDE_MID_BOOST) - slide_ease(0.5 - h, MODE_SLIDE_MID_BOOST)) / (2.0 * h);
        let v_end = (slide_ease(1.0, MODE_SLIDE_MID_BOOST) - slide_ease(1.0 - h, MODE_SLIDE_MID_BOOST)) / h;
        assert!((v_mid / v_start - 1.8).abs() < 1e-2);
        assert!((v_mid / v_end - 1.8).abs() < 1e-2);
    }

    #[test]
    fn gutter_blur_params_crossfade_and_defocus_symmetrically() {
        let (o0, ob0, i0, ib0) = gutter_blur_params(0.0);
        assert!((o0 - 1.0).abs() < 1e-5 && ob0.abs() < 1e-5);
        assert!(i0.abs() < 1e-5 && ib0 > 0.0);

        let (o1, ob1, i1, ib1) = gutter_blur_params(1.0);
        assert!(o1.abs() < 1e-5 && ob1 > 0.0);
        assert!((i1 - 1.0).abs() < 1e-5 && ib1.abs() < 1e-5);

        let (om, obm, im, ibm) = gutter_blur_params(0.5);
        assert!(obm > 0.0 && ibm > 0.0);
        assert!((om - im).abs() < 1e-5);
        assert!((obm - ibm).abs() < 1e-5);

        for p in [0.1, 0.25, 0.4] {
            let (oa, oba, ia, iba) = gutter_blur_params(p);
            let (ob, obb, ib, ibb) = gutter_blur_params(1.0 - p);
            assert!((oa - ib).abs() < 1e-4);
            assert!((ia - ob).abs() < 1e-4);
            assert!((oba - ibb).abs() < 1e-4);
            assert!((iba - obb).abs() < 1e-4);
        }
    }

    #[test]
    fn text_motion_blur_peaks_at_midpoint_and_is_zero_at_rest() {
        assert!(text_motion_blur_px(0.0).abs() < 1e-5);
        assert!(text_motion_blur_px(1.0).abs() < 1e-5);
        assert!((text_motion_blur_px(0.5) - TEXT_MAX_MOTION_BLUR_PX).abs() < 1e-5);
        for p in [0.1, 0.25, 0.4] {
            assert!((text_motion_blur_px(p) - text_motion_blur_px(1.0 - p)).abs() < 1e-5);
            assert!(text_motion_blur_px(p) > 0.0 && text_motion_blur_px(p) < TEXT_MAX_MOTION_BLUR_PX);
        }
    }

    #[test]
    fn should_commit_swipe_checks_distance_velocity_and_reversal() {
        assert!(!should_commit_swipe(0.0, 800.0, 1000.0));
        assert!(!should_commit_swipe(50.0, 0.0, 1000.0));
        assert!(!should_commit_swipe(399.0, 800.0, 0.0));
        assert!(should_commit_swipe(400.0, 800.0, 0.0));
        assert!(!should_commit_swipe(599.0, 1200.0, 0.0));
        assert!(should_commit_swipe(600.0, 1200.0, 0.0));
        assert!(should_commit_swipe(30.0, 800.0, 700.0));
        assert!(!should_commit_swipe(16.0, 800.0, 1200.0));
        assert!(!should_commit_swipe(500.0, 800.0, -300.0));
        assert!((transition_duration_secs(0.0, 1.0) - 0.05).abs() < 1e-5);
        assert!((transition_duration_secs(0.5, 1.0) - 0.025).abs() < 1e-5);
    }
}
