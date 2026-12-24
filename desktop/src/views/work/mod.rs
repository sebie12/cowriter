//! The Work tab (`components/work/WorkTab.tsx`, `FeedbackPanel.tsx`): the
//! draft with its formatting toolbar, the model that reviews it, and the
//! review's feedback beside it. The draft saves itself 800 ms after the last
//! edit (`App.tsx`), and right away on leaving the project or closing.

pub mod editor;
pub mod latex_editor;

use std::cell::Cell;
use std::collections::HashMap;
use std::ops::Range;
use std::rc::Rc;
use std::time::{Duration, Instant};

use gpui_kit::component::input::{Input, InputEvent, InputState};
use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    Anchor, AnyElement, App, AppContext as _, Bounds, Context, Entity, Focusable as _, FontWeight, InteractiveElement,
    IntoElement, MouseButton, MouseMoveEvent, ParentElement, Pixels, Point, ScrollHandle, SharedString,
    StatefulInteractiveElement, Styled, StyledImage as _, Subscription, Task, Window, anchored, canvas, deferred, div,
    point, px,
};
use serde_json::Value;

use crate::api::{IssueType, NewCitation, ProofreadIssue, ProofreadRequest, ProofreadTopic, Verdict};
use crate::app::CowriterApp;
use crate::draft::json;
use crate::draft::text::DraftText;
use crate::draft::{ContainerKind, EditorState, Marks};
use crate::latex::buffer::{LatexHighlight, LatexViewMode};
use crate::latex::prose as latex_prose;
use crate::latex::sections::{self, SectionNode, SubmenuSide};
use crate::latex::selection_actions::{self, SelectionActionContext, SelectionActionId};
use crate::theme::{Palette, PaletteExt, RADIUS_CONTROL, RADIUS_MD, RADIUS_SM, mono_font};
use crate::ui::FocusRing as _;
use crate::ui::{StatusTone, Tip, fade, icon, r, status_glyph};
use crate::views::project_views::{ProjectView, TabStatus, TabTone};
use crate::views::sidebar::{menu_header, menu_item, menu_panel, menu_scroll_list};
use editor::{DraftEditor, DraftEvent};
use latex_editor::{LatexEditor, LatexEditorEvent};

/// A toolbar button: its label, glyph, whether it is on, and its command.
type FormatButton = (&'static str, &'static str, bool, fn(&mut EditorState) -> bool);
type LatexFormatButton = (&'static str, &'static str, bool, fn(&mut crate::latex::LatexBufferState) -> bool);

const DRAFT_SAVE_DELAY: Duration = Duration::from_millis(800);
const POPUP_MENU_W: f32 = 280.0;
const POPUP_MENU_MAX_H: f32 = 278.0;
const SECTION_SUBMENU_W: f32 = 256.0;
const SECTION_SUBMENU_MAX_H: f32 = 268.0;
const SECTION_SUBMENU_GAP: f32 = -10.0;
const SECTION_SUBMENU_MARGIN: f32 = 12.0;
const STACK_PUSH_SECS: f32 = 0.09;
const SEARCH_BAR_H: f32 = 40.0;
const SUBMENU_HEADER_H: f32 = 38.0;
const MENU_ROW_H: f32 = 38.0;
const SUBMENU_REOPEN_COOLDOWN: Duration = Duration::from_millis(350);
const SUBMENU_OPEN_GRACE: Duration = Duration::from_millis(140);

#[derive(Clone)]
enum PopupMenuItem {
    ReferenceSection,
    LatexFormat {
        label: &'static str,
        glyph: &'static str,
        pressed: bool,
        cmd: fn(&mut crate::latex::LatexBufferState) -> bool,
        shortcut: Option<String>,
    },
    Action(selection_actions::SelectionActionSpec),
}

enum PopupListRow {
    Header(&'static str),
    Item(usize, PopupMenuItem),
}

struct SectionLevelSpec<'a> {
    level_idx: usize,
    nodes: &'a [SectionNode],
    active_child: Option<usize>,
    kbd_selected: Option<usize>,
    current_ref_label: Option<&'a str>,
    pos: Point<Pixels>,
    anchor_top_left: bool,
    snap_to_window: bool,
    header_label: &'static str,
}

#[derive(Clone)]
enum SectionMenuMode {
    InsertAside,
    ReplaceRef { source_range: Range<usize>, current_label: String, anchor: Point<Pixels> },
}

#[derive(Clone, Copy)]
struct StackPushAnim {
    from_x: f32,
    to_x: f32,
    from_y: f32,
    to_y: f32,
    started_at: Instant,
}

struct SectionPickerState {
    mode: SectionMenuMode,
    roots: Vec<SectionNode>,
    level1_open: bool,
    level1_anchor: Option<Point<Pixels>>,
    hovered_l1: Option<usize>,
    level2_anchor: Option<Point<Pixels>>,
    hovered_l2: Option<usize>,
    level3_anchor: Option<Point<Pixels>>,
    level_hovered: [bool; 3],
    active_level: usize,
    selected_row: [usize; 3],
    opened_by_keyboard: bool,
    opened_at: [Option<Instant>; 3],
    reopen_cooldown_until: [Option<Instant>; 3],
    base_left: Option<f32>,
    base_right: Option<f32>,
    base_top: Option<f32>,
    overflow_mouse: Option<Point<Pixels>>,
    push_x: f32,
    shift_y: f32,
    push_anim: Option<StackPushAnim>,
}

impl SectionPickerState {
    fn new(mode: SectionMenuMode, roots: Vec<SectionNode>, level1_open: bool) -> Self {
        let now = Instant::now();
        Self {
            mode,
            roots,
            level1_open,
            level1_anchor: None,
            hovered_l1: None,
            level2_anchor: None,
            hovered_l2: None,
            level3_anchor: None,
            level_hovered: [false; 3],
            active_level: usize::from(level1_open),
            selected_row: [0; 3],
            opened_by_keyboard: false,
            opened_at: [level1_open.then_some(now), None, None],
            reopen_cooldown_until: [None; 3],
            base_left: None,
            base_right: None,
            base_top: None,
            overflow_mouse: None,
            push_x: 0.0,
            shift_y: 0.0,
            push_anim: None,
        }
    }

    fn in_cooldown(&self, level: usize) -> bool {
        self.reopen_cooldown_until[level].is_some_and(|t| Instant::now() < t)
    }

    fn in_open_grace(&self, level: usize) -> bool {
        self.opened_at[level].is_some_and(|t| t.elapsed() < SUBMENU_OPEN_GRACE)
    }

    fn open_submenus(&self) -> usize {
        let mut count = 0usize;
        if self.level1_open {
            if matches!(self.mode, SectionMenuMode::InsertAside) {
                count += 1;
            }
            if let Some(i1) = self.hovered_l1
                && self.roots.get(i1).is_some_and(|ch| !ch.children.is_empty())
            {
                count += 1;
                if let Some(i2) = self.hovered_l2
                    && self.roots.get(i1).and_then(|ch| ch.children.get(i2)).is_some_and(|sec| !sec.children.is_empty())
                {
                    count += 1;
                }
            }
        }
        count
    }

    fn newest_submenu_count(&self) -> usize {
        if let Some(i1) = self.hovered_l1
            && let Some(ch) = self.roots.get(i1)
        {
            if let Some(i2) = self.hovered_l2
                && let Some(sec) = ch.children.get(i2)
                && !sec.children.is_empty()
            {
                return sec.children.len();
            }
            if !ch.children.is_empty() {
                return ch.children.len();
            }
        }
        self.roots.len()
    }

    fn current_shift(&self) -> (f32, f32) {
        if let Some(anim) = self.push_anim {
            let t = (anim.started_at.elapsed().as_secs_f32() / STACK_PUSH_SECS).clamp(0.0, 1.0);
            let eased = crate::motion::EASE_OUT_QUICK.at(t);
            (anim.from_x + (anim.to_x - anim.from_x) * eased, anim.from_y + (anim.to_y - anim.from_y) * eased)
        } else {
            (self.push_x, self.shift_y)
        }
    }

    fn is_pushing(&self) -> bool {
        self.push_anim.is_some_and(|anim| anim.started_at.elapsed().as_secs_f32() < STACK_PUSH_SECS)
    }

    fn settle_push(&mut self) {
        if self.push_anim.is_some_and(|anim| anim.started_at.elapsed().as_secs_f32() >= STACK_PUSH_SECS) {
            self.push_anim = None;
        }
    }

    fn animate_shift_to(&mut self, target_x: f32, target_y: f32, reduce_motion: bool) {
        let (from_x, from_y) = self.current_shift();
        self.push_x = target_x;
        self.shift_y = target_y;
        if !reduce_motion && ((target_x - from_x).abs() > 0.5 || (target_y - from_y).abs() > 0.5) {
            self.push_anim =
                Some(StackPushAnim { from_x, to_x: target_x, from_y, to_y: target_y, started_at: Instant::now() });
        } else {
            self.push_anim = None;
        }
    }
}

fn bounds_probe(slot: Rc<Cell<Option<Bounds<Pixels>>>>) -> AnyElement {
    canvas(move |bounds, _, _| slot.set(Some(bounds)), |_, _, _, _| ()).absolute().inset_0().into_any_element()
}

fn point_in_padded_bounds(pos: Point<Pixels>, bounds: Bounds<Pixels>, pad: f32) -> bool {
    let x = f32::from(pos.x);
    let y = f32::from(pos.y);
    x >= f32::from(bounds.left()) - pad
        && x <= f32::from(bounds.right()) + pad
        && y >= f32::from(bounds.top()) - pad
        && y <= f32::from(bounds.bottom()) + pad
}

fn point_in_menu_bridge(pos: Point<Pixels>, a: Bounds<Pixels>, b: Bounds<Pixels>, gap: f32) -> bool {
    let eff_gap = gap.max(0.0);
    let x = f32::from(pos.x);
    let y = f32::from(pos.y);
    let top = f32::from(a.top()).min(f32::from(b.top())) - 2.0;
    let bottom = f32::from(a.bottom()).max(f32::from(b.bottom())) + 2.0;
    if y < top || y > bottom {
        return false;
    }
    let b_right_of_a = f32::from(b.left()) >= f32::from(a.right()) - 2.0
        && f32::from(b.left()) - f32::from(a.right()) <= eff_gap + 4.0
        && x >= f32::from(a.right()) - 2.0
        && x <= f32::from(b.left()) + 2.0;
    let a_right_of_b = f32::from(a.left()) >= f32::from(b.right()) - 2.0
        && f32::from(a.left()) - f32::from(b.right()) <= eff_gap + 4.0
        && x >= f32::from(b.right()) - 2.0
        && x <= f32::from(a.left()) + 2.0;
    b_right_of_a || a_right_of_b
}

fn estimate_submenu_height(count: usize, scale: f32) -> f32 {
    let body = if count == 0 { 42.0 } else { count as f32 * (MENU_ROW_H + 2.0) + 10.0 };
    ((SUBMENU_HEADER_H + 1.0 + body).min(SECTION_SUBMENU_MAX_H)) * scale
}

fn submenu_header_label(level_idx: usize, nodes: &[SectionNode]) -> &'static str {
    let first_level = nodes.first().map(|n| n.level);
    match (level_idx, first_level) {
        (0, Some(0)) => "Chapters",
        (0, Some(_)) => "Sections",
        (0, None) => "Sections",
        (1, Some(1)) => "Sections",
        (1, _) => "Subsections",
        (_, Some(2)) => "Subsections",
        _ => "Subsubsections",
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ReviewStatus {
    Idle,
    Reviewing,
    Reviewed,
    Error,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum ModelSubmenu {
    Provider,
    Model,
}

struct ModelMenuState {
    open_sub: Option<ModelSubmenu>,
    sub_hovered: bool,
    sub_anchor: Option<Point<Pixels>>,
    opened_at: Option<Instant>,
    cooldown_until: Option<Instant>,
    active_level: usize,
    root_selected: usize,
    sub_selected: usize,
    opened_by_keyboard: bool,
    kbd_mouse_origin: Option<Point<Pixels>>,
    last_mouse_pos: Option<Point<Pixels>>,
}

impl ModelMenuState {
    fn new() -> Self {
        Self {
            open_sub: None,
            sub_hovered: false,
            sub_anchor: None,
            opened_at: None,
            cooldown_until: None,
            active_level: 0,
            root_selected: 0,
            sub_selected: 0,
            opened_by_keyboard: false,
            kbd_mouse_origin: None,
            last_mouse_pos: None,
        }
    }

    fn in_cooldown(&self) -> bool {
        self.cooldown_until.is_some_and(|t| Instant::now() < t)
    }

    fn in_open_grace(&self) -> bool {
        self.opened_at.is_some_and(|t| t.elapsed() < SUBMENU_OPEN_GRACE)
    }
}

#[derive(Clone)]
struct SavedFileFeedback {
    issues: Vec<ProofreadIssue>,
    highlights: Vec<LatexHighlight>,
    status: ReviewStatus,
    error: Option<String>,
    essay: Option<(String, bool)>,
    topic: Option<ProofreadTopic>,
    sources_status: ReviewStatus,
    sources_error: Option<String>,
    sources_note: Option<String>,
    claims_checked: usize,
}

pub struct LatexWorkState {
    pub project_id: String,
    pub root_path: String,
    pub relative_path: String,
    pub bib_file: Option<String>,
    pub editor: Option<Entity<LatexEditor>>,
    pub image_preview: Option<std::path::PathBuf>,
    pub open_error: Option<String>,
    pub binary_file: bool,
    pub selection_menu: Option<Point<Pixels>>,
    pub pending_save: Option<(String, String, String, u64)>,
    pub section_registry: sections::SectionRegistry,
    _save_timer: Option<Task<()>>,
    _subscription: Option<Subscription>,
    file_feedback: HashMap<String, SavedFileFeedback>,
}

pub struct WorkState {
    editor: Option<Entity<DraftEditor>>,
    /// The project the editor shows.
    project: Option<String>,
    latex: Option<LatexWorkState>,
    draft_selection_menu: Option<Point<Pixels>>,
    selection_menu_hovered: bool,
    section_picker: Option<SectionPickerState>,
    editor_pane_bounds: Rc<Cell<Option<Bounds<Pixels>>>>,
    popup_bounds: Rc<Cell<Option<Bounds<Pixels>>>>,
    ref_btn_bounds: Rc<Cell<Option<Bounds<Pixels>>>>,
    active_trigger_bounds: [Rc<Cell<Option<Bounds<Pixels>>>>; 2],
    section_level_bounds: [Rc<Cell<Option<Bounds<Pixels>>>>; 3],
    selection_filter: Option<Entity<InputState>>,
    _selection_filter_sub: Option<Subscription>,
    selection_menu_spawned_above: Option<bool>,
    selection_menu_active_idx: usize,
    selection_menu_reset_active: bool,
    selection_menu_needs_scroll_init: bool,
    selection_menu_scroll_to_active: bool,
    selection_menu_scroll: ScrollHandle,
    section_level_scrolls: [ScrollHandle; 3],
    selection_kbd_active: bool,
    selection_kbd_mouse_origin: Option<Point<Pixels>>,
    last_mouse_pos: Option<Point<Pixels>>,
    restore_editor_focus: bool,
    issues: Vec<ProofreadIssue>,
    status: ReviewStatus,
    error: Option<String>,
    /// The issue picked in the panel or the draft.
    active: Option<String>,
    filter: Option<IssueType>,
    /// The essay the draft was compared with, and whether it was cut short.
    essay: Option<(String, bool)>,
    topic: Option<ProofreadTopic>,
    /// "Check sources": its own run beside the review's, and what it found.
    sources_status: ReviewStatus,
    sources_error: Option<String>,
    sources_note: Option<String>,
    claims_checked: usize,
    /// The finding whose citation is being saved.
    citing: Option<String>,
    model_menu: Option<ModelMenuState>,
    model_root_bounds: Rc<Cell<Option<Bounds<Pixels>>>>,
    model_sub_bounds: Rc<Cell<Option<Bounds<Pixels>>>>,
    model_trigger_bounds: [Rc<Cell<Option<Bounds<Pixels>>>>; 2],
    model_sub_scroll: ScrollHandle,
    editor_theme_menu: bool,
    feedback_scroll: ScrollHandle,
    /// The draft waiting to be saved: project id and ProseMirror JSON.
    pending_save: Option<(String, Value)>,
    _save_timer: Option<Task<()>>,
    _review: Option<Task<()>>,
    _sources: Option<Task<()>>,
    _cite: Option<Task<()>>,
    _subscription: Option<Subscription>,
}

impl Default for WorkState {
    fn default() -> Self {
        Self {
            editor: None,
            project: None,
            latex: None,
            draft_selection_menu: None,
            selection_menu_hovered: false,
            section_picker: None,
            editor_pane_bounds: Rc::new(Cell::new(None)),
            popup_bounds: Rc::new(Cell::new(None)),
            ref_btn_bounds: Rc::new(Cell::new(None)),
            active_trigger_bounds: [Rc::new(Cell::new(None)), Rc::new(Cell::new(None))],
            section_level_bounds: [Rc::new(Cell::new(None)), Rc::new(Cell::new(None)), Rc::new(Cell::new(None))],
            selection_filter: None,
            _selection_filter_sub: None,
            selection_menu_spawned_above: None,
            selection_menu_active_idx: 0,
            selection_menu_reset_active: true,
            selection_menu_needs_scroll_init: true,
            selection_menu_scroll_to_active: false,
            selection_menu_scroll: ScrollHandle::new(),
            section_level_scrolls: [ScrollHandle::new(), ScrollHandle::new(), ScrollHandle::new()],
            selection_kbd_active: false,
            selection_kbd_mouse_origin: None,
            last_mouse_pos: None,
            restore_editor_focus: false,
            issues: Vec::new(),
            status: ReviewStatus::Idle,
            error: None,
            active: None,
            filter: None,
            essay: None,
            topic: None,
            sources_status: ReviewStatus::Idle,
            sources_error: None,
            sources_note: None,
            claims_checked: 0,
            citing: None,
            model_menu: None,
            model_root_bounds: Rc::new(Cell::new(None)),
            model_sub_bounds: Rc::new(Cell::new(None)),
            model_trigger_bounds: [Rc::new(Cell::new(None)), Rc::new(Cell::new(None))],
            model_sub_scroll: ScrollHandle::new(),
            editor_theme_menu: false,
            feedback_scroll: ScrollHandle::new(),
            pending_save: None,
            _save_timer: None,
            _review: None,
            _sources: None,
            _cite: None,
            _subscription: None,
        }
    }
}

impl WorkState {
    pub fn menu_open(&self) -> bool {
        self.model_menu.is_some() || self.editor_theme_menu
    }

    pub fn close_model_menu(&mut self) {
        self.model_menu = None;
        self.model_root_bounds.set(None);
        self.model_sub_bounds.set(None);
        for slot in &self.model_trigger_bounds {
            slot.set(None);
        }
    }

    pub fn close_menu(&mut self) {
        self.close_model_menu();
        self.editor_theme_menu = false;
    }

    /// Issues still highlighted in the draft (edits clear stale ones), in draft order.
    fn open_issues(&self, state: &EditorState) -> Vec<ProofreadIssue> {
        state.highlights.iter().filter_map(|h| self.issues.iter().find(|issue| issue.id == h.id)).cloned().collect()
    }

    fn open_latex_issues(&self, highlights: &[LatexHighlight]) -> Vec<ProofreadIssue> {
        highlights.iter().filter_map(|h| self.issues.iter().find(|issue| issue.id == h.id)).cloned().collect()
    }

    /// A review or a source check is running: the draft is read-only until it returns.
    fn busy(&self) -> bool {
        self.status == ReviewStatus::Reviewing || self.sources_status == ReviewStatus::Reviewing
    }

    /// Ids of the source check's findings, which a review leaves in place (and the reverse).
    fn source_ids(&self) -> std::collections::HashSet<String> {
        self.issues.iter().filter(|i| i.source.is_some()).map(|i| i.id.clone()).collect()
    }
}

/// `ISSUE_LABELS`: the label, its plural and the badge's mark.
fn issue_label(kind: IssueType) -> (&'static str, &'static str, &'static str) {
    match kind {
        IssueType::Spelling => ("Spelling", "Spelling", "Aa"),
        IssueType::Grammar => ("Grammar", "Grammar", "G"),
        IssueType::Claim => ("Claim", "Claims", "!"),
        IssueType::Style => ("Style", "Style", "S"),
        IssueType::Source => ("Source", "Sources", "[ ]"),
    }
}

fn issue_legend(kind: IssueType) -> &'static str {
    match kind {
        IssueType::Spelling => "Misspelled words",
        IssueType::Grammar => "Grammatical errors",
        IssueType::Claim => "False or unsupported claims, or ones that contradict your essay",
        IssueType::Style => "Unclear or off-tone wording",
        IssueType::Source => "Claims your sources back up, ready to cite (Check sources)",
    }
}

/// One line, cut to `length` characters with an ellipsis.
pub fn truncate(text: &str, length: usize) -> String {
    let single: String = text.split_whitespace().collect::<Vec<_>>().join(" ");
    if single.chars().count() > length {
        format!("{}…", single.chars().take(length - 1).collect::<String>())
    } else {
        single
    }
}

impl CowriterApp {
    pub fn active_latex_file(&self) -> Option<&str> {
        let latex = self.work.latex.as_ref()?;
        if !self.sidebar.is_latex_project {
            return None;
        }
        (!latex.relative_path.is_empty()).then_some(latex.relative_path.as_str())
    }

    pub fn dirty_latex_file(&self) -> Option<&str> {
        let latex = self.work.latex.as_ref()?;
        if latex.pending_save.is_some() {
            return Some(latex.relative_path.as_str());
        }
        None
    }

    pub fn latex_tab_status(&self) -> Option<TabStatus> {
        self.dirty_latex_file().map(|_| TabStatus { tone: TabTone::Unsaved, count: None, label: "unsaved".into() })
    }

    pub fn work_has_selection_menu(&self) -> bool {
        if self.sidebar.is_latex_project {
            self.work.latex.as_ref().is_some_and(|l| l.selection_menu.is_some()) || self.work.section_picker.is_some()
        } else {
            self.work.draft_selection_menu.is_some()
        }
    }

    fn clear_section_bounds(&self) {
        for slot in &self.work.section_level_bounds {
            slot.set(None);
        }
        for slot in &self.work.active_trigger_bounds {
            slot.set(None);
        }
    }

    fn reset_selection_menu_state(&mut self) {
        self.work.selection_menu_hovered = false;
        self.work.section_picker = None;
        self.work.selection_filter = None;
        self.work._selection_filter_sub = None;
        self.work.selection_menu_spawned_above = None;
        self.work.selection_menu_active_idx = 0;
        self.work.selection_menu_reset_active = true;
        self.work.selection_menu_needs_scroll_init = true;
        self.work.selection_menu_scroll_to_active = false;
        self.work.selection_kbd_active = false;
        self.work.selection_kbd_mouse_origin = None;
        self.work.last_mouse_pos = None;
        self.work.popup_bounds.set(None);
        self.work.ref_btn_bounds.set(None);
        self.clear_section_bounds();
    }

    pub fn close_selection_menu(&mut self, cx: &mut Context<Self>) {
        self.reset_selection_menu_state();
        self.work.restore_editor_focus = true;
        if let Some(latex) = &mut self.work.latex {
            latex.selection_menu = None;
            if let Some(editor) = latex.editor.clone() {
                editor.update(cx, |e, cx| e.clear_selection_menu(cx));
            }
        }
        self.work.draft_selection_menu = None;
        if let Some(editor) = self.work.editor.clone() {
            editor.update(cx, |e, cx| e.clear_selection_menu(cx));
        }
        cx.notify();
    }

    fn save_current_latex_feedback(&mut self, cx: &App) {
        let Some(latex) = &mut self.work.latex else { return };
        if latex.relative_path.is_empty() {
            return;
        }
        let highlights = latex.editor.as_ref().map(|e| e.read(cx).state.highlights.clone()).unwrap_or_default();
        latex.file_feedback.insert(
            latex.relative_path.clone(),
            SavedFileFeedback {
                issues: self.work.issues.clone(),
                highlights,
                status: self.work.status,
                error: self.work.error.clone(),
                essay: self.work.essay.clone(),
                topic: self.work.topic.clone(),
                sources_status: self.work.sources_status,
                sources_error: self.work.sources_error.clone(),
                sources_note: self.work.sources_note.clone(),
                claims_checked: self.work.claims_checked,
            },
        );
    }

    fn restore_latex_feedback(&mut self, relative_path: &str) -> Vec<LatexHighlight> {
        let saved = self.work.latex.as_ref().and_then(|l| l.file_feedback.get(relative_path)).cloned();
        if let Some(saved) = saved {
            self.work.issues = saved.issues;
            self.work.status = saved.status;
            self.work.error = saved.error;
            self.work.essay = saved.essay;
            self.work.topic = saved.topic;
            self.work.sources_status = saved.sources_status;
            self.work.sources_error = saved.sources_error;
            self.work.sources_note = saved.sources_note;
            self.work.claims_checked = saved.claims_checked;
            self.work.active = None;
            saved.highlights
        } else {
            self.work.issues.clear();
            self.work.status = ReviewStatus::Idle;
            self.work.error = None;
            self.work.essay = None;
            self.work.topic = None;
            self.work.sources_status = ReviewStatus::Idle;
            self.work.sources_error = None;
            self.work.sources_note = None;
            self.work.claims_checked = 0;
            self.work.active = None;
            Vec::new()
        }
    }

    fn expand_parents(&mut self, relative_path: &str) {
        if let Some(kind) = self.sidebar.manuscript_groups.group_for_path(relative_path) {
            self.sidebar.expanded_groups.insert(kind);
        }
    }

    pub fn active_latex_bib_file(&self) -> Option<String> {
        if let Some(bib) = self.work.latex.as_ref().and_then(|l| l.bib_file.clone()) {
            return Some(bib);
        }
        let root = self.selected_project()?.path.as_deref()?.trim();
        if root.is_empty() {
            return None;
        }
        crate::project_fs::find_or_create_bib_file(root).ok().map(|(rel, _)| rel)
    }

    fn ensure_latex_state(&mut self, window: &mut Window, cx: &mut Context<Self>) -> bool {
        let Some(project) = self.selected_project().cloned() else { return false };
        let Some(root_path) = project.path.clone().filter(|p| !p.trim().is_empty()) else { return false };
        let needs_init =
            self.work.latex.as_ref().is_none_or(|l| l.project_id != project.id || l.root_path != root_path);
        if needs_init {
            self.flush_latex_save(cx);
            let bib_result = crate::project_fs::find_or_create_bib_file(&root_path).ok();
            let (bib_file, bib_created) = match bib_result {
                Some((rel, created)) => (Some(rel), created),
                None => (None, false),
            };
            self.work.project = Some(project.id.clone());
            self.work.latex = Some(LatexWorkState {
                project_id: project.id,
                root_path: root_path.clone(),
                relative_path: String::new(),
                bib_file,
                editor: None,
                image_preview: None,
                open_error: None,
                binary_file: false,
                selection_menu: None,
                pending_save: None,
                section_registry: sections::SectionRegistry::from_project(&root_path),
                _save_timer: None,
                _subscription: None,
                file_feedback: HashMap::new(),
            });
            if bib_created {
                self.refresh_project_files(cx);
            }
            self.work.issues.clear();
            self.work.status = ReviewStatus::Idle;
            self.work.error = None;
            self.work.sources_status = ReviewStatus::Idle;
            self.work.sources_error = None;
            self.work.sources_note = None;
            self.work.claims_checked = 0;
            self.work.active = None;
            if let Ok(Some(main)) = crate::project_fs::find_main_latex_file(&root_path) {
                self.expand_parents(&main);
                self.open_latex_file(main, window, cx);
            }
        }
        self.work.latex.is_some()
    }

    pub fn open_latex_file(&mut self, relative_path: String, window: &mut Window, cx: &mut Context<Self>) {
        if !self.ensure_latex_state(window, cx) {
            return;
        }
        let already_open = self
            .work
            .latex
            .as_ref()
            .is_some_and(|l| l.relative_path == relative_path && (l.editor.is_some() || l.image_preview.is_some()));
        if already_open {
            return;
        }
        self.flush_latex_save(cx);
        self.save_current_latex_feedback(cx);
        let root_path = self.work.latex.as_ref().map(|l| l.root_path.clone()).unwrap_or_default();
        self.expand_parents(&relative_path);
        let restored = self.restore_latex_feedback(&relative_path);
        if crate::project_fs::is_image_file(&relative_path) {
            match crate::project_fs::resolve_project_image_path(&root_path, &relative_path) {
                Ok(full_path) => {
                    if let Some(latex) = &mut self.work.latex {
                        latex.relative_path = relative_path;
                        latex.editor = None;
                        latex.image_preview = Some(full_path);
                        latex.open_error = None;
                        latex.binary_file = false;
                        latex.selection_menu = None;
                        latex._subscription = None;
                    }
                }
                Err(error) => {
                    if let Some(latex) = &mut self.work.latex {
                        latex.relative_path = relative_path;
                        latex.editor = None;
                        latex.image_preview = None;
                        latex.open_error = Some(error);
                        latex.binary_file = false;
                        latex.selection_menu = None;
                        latex._subscription = None;
                    }
                }
            }
            cx.notify();
            return;
        }
        if !crate::project_fs::is_text_editable(&relative_path) {
            match crate::project_fs::read_project_file(&root_path, &relative_path) {
                Ok(content) => {
                    let rp = root_path.clone();
                    let rel_copy = relative_path.clone();
                    let editor = cx.new(|cx| {
                        let mut e = LatexEditor::new(content, false, rp, rel_copy, cx);
                        e.state.highlights = restored;
                        e
                    });
                    let sub = cx.subscribe_in(&editor, window, Self::on_latex_event);
                    if let Some(latex) = &mut self.work.latex {
                        latex.relative_path = relative_path;
                        latex.editor = Some(editor);
                        latex.image_preview = None;
                        latex.open_error = None;
                        latex.binary_file = false;
                        latex.selection_menu = None;
                        latex._subscription = Some(sub);
                    }
                }
                Err(error) => {
                    let binary = error.contains("Binary") || error.contains("UTF-8");
                    if let Some(latex) = &mut self.work.latex {
                        latex.relative_path = relative_path;
                        latex.editor = None;
                        latex.image_preview = None;
                        latex.open_error = Some(error);
                        latex.binary_file = binary;
                        latex.selection_menu = None;
                        latex._subscription = None;
                    }
                }
            }
            cx.notify();
            return;
        }
        match crate::project_fs::read_project_file(&root_path, &relative_path) {
            Ok(content) => {
                let is_tex = crate::project_fs::is_tex_file(&relative_path);
                let rp = root_path.clone();
                let rel_copy = relative_path.clone();
                let reg_text = is_tex.then(|| content.clone());
                let editor = cx.new(|cx| {
                    let mut e = LatexEditor::new(content, is_tex, rp, rel_copy, cx);
                    e.state.highlights = restored;
                    e
                });
                let sub = cx.subscribe_in(&editor, window, Self::on_latex_event);
                if let Some(latex) = &mut self.work.latex {
                    if let Some(text) = reg_text {
                        latex.section_registry.update_file(&relative_path, &text);
                        latex.section_registry.set_active_file(&relative_path);
                    }
                    latex.relative_path = relative_path;
                    latex.editor = Some(editor);
                    latex.image_preview = None;
                    latex.open_error = None;
                    latex.binary_file = false;
                    latex.selection_menu = None;
                    latex._subscription = Some(sub);
                }
            }
            Err(error) => {
                let binary = error.contains("Binary") || error.contains("UTF-8");
                if let Some(latex) = &mut self.work.latex {
                    latex.relative_path = relative_path;
                    latex.editor = None;
                    latex.image_preview = None;
                    latex.open_error = Some(error);
                    latex.binary_file = binary;
                    latex.selection_menu = None;
                    latex._subscription = None;
                }
            }
        }
        cx.notify();
    }

    pub fn handle_latex_entry_deleted(&mut self, relative_path: &str, window: &mut Window, cx: &mut Context<Self>) {
        let Some(latex) = &mut self.work.latex else { return };
        let prefix = format!("{relative_path}/");
        latex.file_feedback.retain(|k, _| k != relative_path && !k.starts_with(&prefix));
        latex.section_registry.remove_path(relative_path);
        let root = latex.root_path.clone();
        let deleted_bib = latex.bib_file.as_deref().is_some_and(|bib| bib == relative_path || bib.starts_with(&prefix));
        if latex.relative_path == relative_path || latex.relative_path.starts_with(&prefix) {
            latex.pending_save = None;
            latex._save_timer = None;
            latex.relative_path.clear();
            latex.editor = None;
            latex.image_preview = None;
            latex.open_error = None;
            latex.selection_menu = None;
            if let Ok(Some(main)) = crate::project_fs::find_main_latex_file(&root) {
                self.open_latex_file(main, window, cx);
            }
        }
        if deleted_bib {
            let resolved = crate::project_fs::find_or_create_bib_file(&root).ok();
            let created = resolved.as_ref().is_some_and(|(_, c)| *c);
            if let Some(latex) = &mut self.work.latex {
                latex.bib_file = resolved.map(|(rel, _)| rel);
            }
            if created {
                self.refresh_project_files(cx);
            }
        }
    }

    fn on_latex_event(
        &mut self,
        editor: &Entity<LatexEditor>,
        event: &LatexEditorEvent,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        match event {
            LatexEditorEvent::Changed => {
                let content = editor.read(cx).state.text.clone();
                let version = editor.read(cx).state.version;
                let updated_roots = if let Some(latex) = &mut self.work.latex {
                    let changed = latex.section_registry.update_file(&latex.relative_path, &content);
                    latex.pending_save = Some((latex.root_path.clone(), latex.relative_path.clone(), content, version));
                    latex._save_timer = Some(cx.spawn(async move |this, cx| {
                        cx.background_executor().timer(DRAFT_SAVE_DELAY).await;
                        this.update(cx, |this, cx| this.flush_latex_save(cx)).ok();
                    }));
                    changed.then(|| latex.section_registry.sections().to_vec())
                } else {
                    None
                };
                if let Some(roots) = updated_roots
                    && let Some(picker) = self.work.section_picker.as_mut()
                {
                    picker.roots = roots;
                }
                cx.notify();
            }
            LatexEditorEvent::SaveRequested => {
                let content = editor.read(cx).state.text.clone();
                let version = editor.read(cx).state.version;
                if let Some(latex) = &mut self.work.latex
                    && !latex.relative_path.is_empty()
                {
                    latex.pending_save = Some((latex.root_path.clone(), latex.relative_path.clone(), content, version));
                }
                self.flush_latex_save(cx);
            }
            LatexEditorEvent::HighlightsChanged => {
                if self
                    .work
                    .active
                    .as_ref()
                    .is_some_and(|id| !editor.read(cx).state.highlights.iter().any(|h| &h.id == id))
                {
                    self.work.active = None;
                }
                cx.notify();
            }
            LatexEditorEvent::IssueClicked(id) => {
                let kind = self.work.issues.iter().find(|issue| &issue.id == id).map(|issue| issue.kind);
                if self.work.filter.is_some() && kind != self.work.filter {
                    self.work.filter = None;
                }
                self.focus_issue(Some(id.clone()), cx);
            }
            LatexEditorEvent::SelectionMenuChanged(pos) => {
                self.reset_selection_menu_state();
                if let Some(latex) = &mut self.work.latex {
                    latex.selection_menu = *pos;
                }
                cx.notify();
            }
            LatexEditorEvent::RefEditRequested { source_range, current_label, position } => {
                self.reset_selection_menu_state();
                if let Some(latex) = &mut self.work.latex {
                    latex.selection_menu = None;
                }
                let roots = self.load_project_sections();
                let initial_row =
                    roots.iter().position(|n| sections::node_contains_label(n, current_label)).unwrap_or(0);
                let mode = SectionMenuMode::ReplaceRef {
                    source_range: source_range.clone(),
                    current_label: current_label.clone(),
                    anchor: *position,
                };
                let mut picker = SectionPickerState::new(mode, roots, true);
                picker.selected_row[0] = initial_row;
                self.work.section_picker = Some(picker);
                window.focus(&self.selection_menu_focus, cx);
                cx.notify();
            }
            LatexEditorEvent::OpenFile(rel) => {
                self.open_latex_file(rel.clone(), window, cx);
            }
            LatexEditorEvent::ModeChanged => cx.notify(),
            LatexEditorEvent::ReferenceClicked(reference) => {
                let Some(root_path) = self.work.latex.as_ref().map(|l| l.root_path.clone()) else { return };
                match reference {
                    crate::latex::parser::VisualReferenceKind::Cite { key, note } => {
                        let visible_docs = self.docs.visible();
                        let mut bib_paths = Vec::new();
                        if let Some(active_bib) = self.active_latex_bib_file() {
                            bib_paths.push(active_bib);
                        }
                        if let Ok(all_bibs) = crate::project_fs::list_bib_files(&root_path) {
                            for rel in all_bibs {
                                if !bib_paths.contains(&rel) {
                                    bib_paths.push(rel);
                                }
                            }
                        }
                        let active_rel = self.work.latex.as_ref().map(|l| l.relative_path.as_str());
                        let mut bib_sources = Vec::with_capacity(bib_paths.len());
                        for rel in bib_paths {
                            let content = if active_rel == Some(rel.as_str()) {
                                Some(editor.read(cx).state.text.clone())
                            } else {
                                crate::project_fs::read_project_file(&root_path, &rel).ok()
                            };
                            if let Some(text) = content {
                                bib_sources.push((rel, text));
                            }
                        }
                        match crate::latex::bib::resolve_citation(
                            key,
                            note.as_deref(),
                            &self.citations.citations,
                            &visible_docs,
                            &bib_sources,
                        ) {
                            Some(crate::latex::bib::ResolvedCitation::Document { document_id, page }) => {
                                self.open_source(document_id, page, window, cx);
                            }
                            Some(crate::latex::bib::ResolvedCitation::BibEntry { relative_path, offset }) => {
                                self.open_latex_file(relative_path, window, cx);
                                self.with_latex_editor(cx, |ed, cx| ed.reveal_near(offset, cx));
                            }
                            None => {}
                        }
                    }
                    crate::latex::parser::VisualReferenceKind::Ref { label } => {
                        let text = editor.read(cx).state.text.clone();
                        if let Some(offset) = crate::project_fs::find_label_in_source(&text, label) {
                            editor.update(cx, |ed, cx| ed.reveal_near(offset, cx));
                        } else if let Some((rel_path, offset)) =
                            crate::project_fs::find_label_in_project(&root_path, label)
                        {
                            self.open_latex_file(rel_path, window, cx);
                            self.with_latex_editor(cx, |ed, cx| ed.reveal_near(offset, cx));
                        }
                    }
                }
            }
        }
    }

    pub fn flush_latex_save(&mut self, cx: &mut Context<Self>) {
        let Some(latex) = &mut self.work.latex else { return };
        latex._save_timer = None;
        let Some((root, rel, content, version)) = latex.pending_save.take() else { return };
        let editor = latex.editor.clone();
        let rel_check = rel.clone();
        let task =
            cx.background_executor().spawn(async move { crate::project_fs::write_project_file(&root, &rel, &content) });
        cx.spawn(async move |this, cx| {
            let result = task.await;
            this.update(cx, |this, cx| {
                match result {
                    Ok(()) => {
                        if let Some(e) = editor
                            && this.work.latex.as_ref().is_some_and(|l| l.relative_path == rel_check)
                        {
                            e.update(cx, |ed, _| ed.state.mark_saved(version));
                        }
                    }
                    Err(error) => {
                        this.error = Some(format!("Could not save '{rel_check}': {error}"));
                    }
                }
                cx.notify();
            })
            .ok();
        })
        .detach();
    }

    pub fn flush_latex_save_now(&mut self) {
        let Some(latex) = &mut self.work.latex else { return };
        latex._save_timer = None;
        if let Some((root, rel, content, _)) = latex.pending_save.take() {
            crate::project_fs::write_project_file(&root, &rel, &content).ok();
        }
    }

    pub(crate) fn with_latex_editor(
        &mut self,
        cx: &mut Context<Self>,
        change: impl FnOnce(&mut LatexEditor, &mut Context<LatexEditor>),
    ) {
        if let Some(editor) = self.work.latex.as_ref().and_then(|l| l.editor.clone()) {
            editor.update(cx, change);
        }
    }

    /// The editor for the open project, made from its saved draft when the project changes.
    fn work_editor(&mut self, window: &mut Window, cx: &mut Context<Self>) -> Option<Entity<DraftEditor>> {
        let project = self.selected_project()?.clone();
        if self.work.project.as_deref() != Some(project.id.as_str()) || self.work.editor.is_none() {
            self.flush_draft_save(cx);
            let state = EditorState::new(json::load(project.draft.as_ref()));
            let editor = cx.new(|cx| DraftEditor::new(state, cx));
            let subscription = cx.subscribe_in(&editor, window, Self::on_draft_event);
            self.work = WorkState {
                editor: Some(editor.clone()),
                project: Some(project.id),
                _subscription: Some(subscription),
                ..WorkState::default()
            };
        }
        self.work.editor.clone()
    }

    fn on_draft_event(
        &mut self,
        editor: &Entity<DraftEditor>,
        event: &DraftEvent,
        _: &mut Window,
        cx: &mut Context<Self>,
    ) {
        match event {
            DraftEvent::Changed => {
                let Some(project_id) = self.work.project.clone() else { return };
                let draft = json::save(&editor.read(cx).state.doc);
                if let Some(project) = self.projects.items.iter_mut().find(|p| p.id == project_id) {
                    project.draft = Some(draft.clone());
                }
                self.work.pending_save = Some((project_id, draft));
                self.work._save_timer = Some(cx.spawn(async move |this, cx| {
                    cx.background_executor().timer(DRAFT_SAVE_DELAY).await;
                    this.update(cx, |this, cx| this.flush_draft_save(cx)).ok();
                }));
                cx.notify();
            }
            DraftEvent::HighlightsChanged => {
                if self
                    .work
                    .active
                    .as_ref()
                    .is_some_and(|id| !editor.read(cx).state.highlights.iter().any(|h| &h.id == id))
                {
                    self.work.active = None;
                }
                cx.notify();
            }
            DraftEvent::IssueClicked(id) => {
                let kind = self.work.issues.iter().find(|issue| &issue.id == id).map(|issue| issue.kind);
                if self.work.filter.is_some() && kind != self.work.filter {
                    self.work.filter = None;
                }
                self.focus_issue(Some(id.clone()), cx);
            }
            DraftEvent::SelectionMenuChanged(pos) => {
                self.reset_selection_menu_state();
                self.work.draft_selection_menu = *pos;
                cx.notify();
            }
        }
    }

    /// Saves the waiting draft now, in the background.
    pub fn flush_draft_save(&mut self, cx: &mut Context<Self>) {
        self.work._save_timer = None;
        let Some((project_id, draft)) = self.work.pending_save.take() else { return };
        let client = self.client.clone();
        let task = cx.background_executor().spawn(async move { client.save_draft(&project_id, Some(&draft)) });
        cx.spawn(async move |this, cx| {
            if let Err(error) = task.await {
                this.update(cx, |this, cx| {
                    this.error = Some(format!("Could not save the draft: {error}"));
                    cx.notify();
                })
                .ok();
            }
        })
        .detach();
    }

    /// Saves the waiting draft before the window goes (nothing would finish after).
    pub fn flush_draft_save_now(&mut self) {
        self.work._save_timer = None;
        if let Some((project_id, draft)) = self.work.pending_save.take() {
            self.client.save_draft(&project_id, Some(&draft)).ok();
        }
    }

    fn with_editor(
        &mut self,
        cx: &mut Context<Self>,
        change: impl FnOnce(&mut DraftEditor, &mut Context<DraftEditor>),
    ) {
        if let Some(editor) = self.work.editor.clone() {
            editor.update(cx, change);
        }
    }

    /// Marks an issue in the draft and the panel (`focusIssue`).
    fn focus_issue(&mut self, id: Option<String>, cx: &mut Context<Self>) {
        self.work.active = id.clone();
        if self.sidebar.is_latex_project {
            self.with_latex_editor(cx, |editor, cx| editor.update_state(cx, |state| state.active = id));
        } else {
            self.with_editor(cx, |editor, cx| editor.update_state(cx, |state| state.active = id));
        }
        if let Some(index) = self.visible_issue_index(cx) {
            self.work.feedback_scroll.scroll_to_item(index);
        }
        cx.notify();
    }

    fn visible_issue_index(&self, cx: &Context<Self>) -> Option<usize> {
        let active = self.work.active.as_ref()?;
        let issues = if self.sidebar.is_latex_project {
            let editor = self.work.latex.as_ref()?.editor.as_ref()?.read(cx);
            self.work.open_latex_issues(&editor.state.highlights)
        } else {
            let editor = self.work.editor.as_ref()?.read(cx);
            self.work.open_issues(&editor.state)
        };
        issues
            .iter()
            .filter(|issue| self.work.filter.is_none_or(|f| f == issue.kind))
            .position(|issue| &issue.id == active)
    }

    /// A card was picked: mark its issue and bring it into view in the draft.
    fn select_issue(&mut self, id: String, cx: &mut Context<Self>) {
        self.focus_issue(Some(id.clone()), cx);
        if self.sidebar.is_latex_project {
            self.with_latex_editor(cx, |editor, cx| {
                if let Some((from, _)) = editor.state.highlight_range(&id) {
                    editor.reveal(from, cx);
                }
            });
        } else {
            self.with_editor(cx, |editor, cx| {
                if let Some((from, _)) = editor.state.highlight_range(&id) {
                    editor.reveal(from, cx);
                }
            });
        }
    }

    fn hover_issue(&mut self, id: Option<String>, cx: &mut Context<Self>) {
        let shown = id.or_else(|| self.work.active.clone());
        if self.sidebar.is_latex_project {
            self.with_latex_editor(cx, |editor, cx| {
                if editor.state.active != shown {
                    editor.update_state(cx, |state| state.active = shown);
                }
            });
        } else {
            self.with_editor(cx, |editor, cx| {
                if editor.state.active != shown {
                    editor.update_state(cx, |state| state.active = shown);
                }
            });
        }
    }

    fn review_latex_range(&mut self, scope: Option<Range<usize>>, cx: &mut Context<Self>) {
        let Some((connection_id, provider, model)) = self.model_target() else { return };
        let Some(editor) = self.work.latex.as_ref().and_then(|l| l.editor.clone()) else { return };
        let Some(project_id) = self.work.latex.as_ref().map(|l| l.project_id.clone()) else { return };
        if self.work.busy() {
            return;
        }
        self.work.close_model_menu();
        self.close_selection_menu(cx);
        let source = editor.read(cx).state.text.clone();
        let prose = match &scope {
            Some(range) => latex_prose::extract_range(&source, range.clone()),
            None => latex_prose::extract_document(&source),
        };
        if prose.text.trim().is_empty() {
            self.work.status = ReviewStatus::Error;
            self.work.error = Some("Write or select some text before asking for a review.".into());
            cx.notify();
            return;
        }
        self.work.status = ReviewStatus::Reviewing;
        self.work.error = None;
        self.work.active = None;
        editor.update(cx, |editor, cx| editor.update_state(cx, |state| state.read_only = true));
        let request = ProofreadRequest { project_id, connection_id, provider, model, text: prose.text.clone() };
        let client = self.client.clone();
        let task = cx.background_executor().spawn(async move { client.proofread(&request) });
        self.work._review = Some(cx.spawn(async move |this, cx| {
            let result = task.await;
            this.update(cx, |this, cx| {
                if this.work.latex.as_ref().and_then(|l| l.editor.as_ref()) != Some(&editor) {
                    return;
                }
                match result {
                    Ok(result) => {
                        let ranges: Vec<_> = result
                            .issues
                            .iter()
                            .filter_map(|issue| {
                                let (from, to) = prose.map_utf16_range(issue.start, issue.end)?;
                                Some((issue.id.clone(), issue.kind, from, to))
                            })
                            .collect();
                        let sources = this.work.source_ids();
                        let removed_ids: std::collections::HashSet<String> = editor
                            .read(cx)
                            .state
                            .highlights
                            .iter()
                            .filter(|h| {
                                !sources.contains(&h.id)
                                    && scope.as_ref().is_none_or(|r| h.end > r.start && h.start < r.end)
                            })
                            .map(|h| h.id.clone())
                            .collect();
                        this.work.issues.retain(|i| !removed_ids.contains(&i.id));
                        this.work
                            .issues
                            .extend(result.issues.into_iter().filter(|i| ranges.iter().any(|r| r.0 == i.id)));
                        this.work.essay = result.essay_file.map(|file| (file, result.essay_truncated));
                        this.work.topic = result.topic;
                        this.work.status = ReviewStatus::Reviewed;
                        editor.update(cx, |editor, cx| {
                            editor.update_state(cx, |state| {
                                state.read_only = false;
                                state.merge_highlights(|h| removed_ids.contains(&h.id), ranges);
                            })
                        });
                    }
                    Err(error) => {
                        this.work.status = ReviewStatus::Error;
                        let text = error.to_string();
                        this.work.error =
                            Some(if text.is_empty() { "Could not review the document.".into() } else { text });
                        editor.update(cx, |editor, cx| editor.update_state(cx, |state| state.read_only = false));
                    }
                }
                cx.notify();
            })
            .ok();
        }));
        cx.notify();
    }

    fn check_latex_sources_range(&mut self, scope: Option<Range<usize>>, cx: &mut Context<Self>) {
        let Some((connection_id, provider, model)) = self.model_target() else { return };
        let Some(editor) = self.work.latex.as_ref().and_then(|l| l.editor.clone()) else { return };
        let Some(project_id) = self.work.latex.as_ref().map(|l| l.project_id.clone()) else { return };
        if self.work.busy() {
            return;
        }
        self.work.close_model_menu();
        self.close_selection_menu(cx);
        let source = editor.read(cx).state.text.clone();
        let prose = match &scope {
            Some(range) => latex_prose::extract_range_for_corroboration(&source, range.clone()),
            None => latex_prose::extract_document_for_corroboration(&source),
        };
        if prose.text.trim().is_empty() {
            self.work.sources_status = ReviewStatus::Error;
            self.work.sources_error = Some("Write or select some text before checking it against your sources.".into());
            cx.notify();
            return;
        }
        self.work.sources_status = ReviewStatus::Reviewing;
        self.work.sources_error = None;
        self.work.active = None;
        editor.update(cx, |editor, cx| editor.update_state(cx, |state| state.read_only = true));
        let request = ProofreadRequest { project_id, connection_id, provider, model, text: prose.text.clone() };
        let client = self.client.clone();
        let task = cx.background_executor().spawn(async move { client.corroborate(&request) });
        self.work._sources = Some(cx.spawn(async move |this, cx| {
            let result = task.await;
            this.update(cx, |this, cx| {
                if this.work.latex.as_ref().and_then(|l| l.editor.as_ref()) != Some(&editor) {
                    return;
                }
                match result {
                    Ok(result) => {
                        let ranges: Vec<_> = result
                            .issues
                            .iter()
                            .filter_map(|issue| {
                                let (from, to) = prose.map_utf16_range(issue.start, issue.end)?;
                                Some((issue.id.clone(), issue.kind, from, to))
                            })
                            .collect();
                        let previous = this.work.source_ids();
                        let removed_ids: std::collections::HashSet<String> = editor
                            .read(cx)
                            .state
                            .highlights
                            .iter()
                            .filter(|h| {
                                previous.contains(&h.id)
                                    && scope.as_ref().is_none_or(|r| h.end > r.start && h.start < r.end)
                            })
                            .map(|h| h.id.clone())
                            .collect();
                        this.work.issues.retain(|i| !removed_ids.contains(&i.id));
                        this.work
                            .issues
                            .extend(result.issues.into_iter().filter(|i| ranges.iter().any(|r| r.0 == i.id)));
                        this.work.sources_note = result.note;
                        this.work.claims_checked = result.claims_checked;
                        this.work.sources_status = ReviewStatus::Reviewed;
                        this.renumber_source_issues();
                        editor.update(cx, |editor, cx| {
                            editor.update_state(cx, |state| {
                                state.read_only = false;
                                state.merge_highlights(|h| removed_ids.contains(&h.id), ranges);
                            })
                        });
                    }
                    Err(error) => {
                        this.work.sources_status = ReviewStatus::Error;
                        let text = error.to_string();
                        this.work.sources_error = Some(if text.is_empty() {
                            "Could not check claims against your sources.".into()
                        } else {
                            text
                        });
                        editor.update(cx, |editor, cx| editor.update_state(cx, |state| state.read_only = false));
                    }
                }
                cx.notify();
            })
            .ok();
        }));
        cx.notify();
    }

    fn review_draft_selection(&mut self, cx: &mut Context<Self>) {
        let Some((connection_id, provider, model)) = self.model_target() else { return };
        let (Some(editor), Some(project_id)) = (self.work.editor.clone(), self.work.project.clone()) else { return };
        if self.work.busy() {
            return;
        }
        let (from, to) = editor.read(cx).state.selection();
        if from == to {
            return;
        }
        self.work.close_model_menu();
        self.close_selection_menu(cx);
        let draft = DraftText::from_range(&editor.read(cx).state.doc, from, to);
        if draft.text.trim().is_empty() {
            return;
        }
        self.work.status = ReviewStatus::Reviewing;
        self.work.error = None;
        self.work.active = None;
        editor.update(cx, |editor, cx| editor.update_state(cx, |state| state.read_only = true));
        let request = ProofreadRequest { project_id, connection_id, provider, model, text: draft.text.clone() };
        let client = self.client.clone();
        let task = cx.background_executor().spawn(async move { client.proofread(&request) });
        self.work._review = Some(cx.spawn(async move |this, cx| {
            let result = task.await;
            this.update(cx, |this, cx| {
                if this.work.editor.as_ref() != Some(&editor) {
                    return;
                }
                match result {
                    Ok(result) => {
                        let ranges: Vec<_> = result
                            .issues
                            .iter()
                            .filter_map(|issue| {
                                let (f, t) = draft.range(issue.start, issue.end)?;
                                Some((issue.id.clone(), issue.kind, f, t))
                            })
                            .collect();
                        let sel_start = crate::draft::text::to_linear(&editor.read(cx).state.doc, from);
                        let sel_end = crate::draft::text::to_linear(&editor.read(cx).state.doc, to);
                        let sources = this.work.source_ids();
                        let removed: std::collections::HashSet<String> = editor
                            .read(cx)
                            .state
                            .highlights
                            .iter()
                            .filter(|h| !sources.contains(&h.id) && h.end > sel_start && h.start < sel_end)
                            .map(|h| h.id.clone())
                            .collect();
                        this.work.issues.retain(|i| !removed.contains(&i.id));
                        this.work
                            .issues
                            .extend(result.issues.into_iter().filter(|i| ranges.iter().any(|r| r.0 == i.id)));
                        this.work.essay = result.essay_file.map(|file| (file, result.essay_truncated));
                        this.work.topic = result.topic;
                        this.work.status = ReviewStatus::Reviewed;
                        editor.update(cx, |editor, cx| {
                            editor.update_state(cx, |state| {
                                state.read_only = false;
                                state.merge_highlights(|h| removed.contains(&h.id), ranges);
                            })
                        });
                    }
                    Err(error) => {
                        this.work.status = ReviewStatus::Error;
                        this.work.error = Some(error.to_string());
                        editor.update(cx, |editor, cx| editor.update_state(cx, |state| state.read_only = false));
                    }
                }
                cx.notify();
            })
            .ok();
        }));
        cx.notify();
    }

    fn check_draft_sources_selection(&mut self, cx: &mut Context<Self>) {
        let Some((connection_id, provider, model)) = self.model_target() else { return };
        let (Some(editor), Some(project_id)) = (self.work.editor.clone(), self.work.project.clone()) else { return };
        if self.work.busy() {
            return;
        }
        let (from, to) = editor.read(cx).state.selection();
        if from == to {
            return;
        }
        self.work.close_model_menu();
        self.close_selection_menu(cx);
        let draft = DraftText::from_range(&editor.read(cx).state.doc, from, to);
        if draft.text.trim().is_empty() {
            return;
        }
        self.work.sources_status = ReviewStatus::Reviewing;
        self.work.sources_error = None;
        self.work.active = None;
        editor.update(cx, |editor, cx| editor.update_state(cx, |state| state.read_only = true));
        let request = ProofreadRequest { project_id, connection_id, provider, model, text: draft.text.clone() };
        let client = self.client.clone();
        let task = cx.background_executor().spawn(async move { client.corroborate(&request) });
        self.work._sources = Some(cx.spawn(async move |this, cx| {
            let result = task.await;
            this.update(cx, |this, cx| {
                if this.work.editor.as_ref() != Some(&editor) {
                    return;
                }
                match result {
                    Ok(result) => {
                        let ranges: Vec<_> = result
                            .issues
                            .iter()
                            .filter_map(|issue| {
                                let (f, t) = draft.range(issue.start, issue.end)?;
                                Some((issue.id.clone(), issue.kind, f, t))
                            })
                            .collect();
                        let sel_start = crate::draft::text::to_linear(&editor.read(cx).state.doc, from);
                        let sel_end = crate::draft::text::to_linear(&editor.read(cx).state.doc, to);
                        let previous = this.work.source_ids();
                        let removed: std::collections::HashSet<String> = editor
                            .read(cx)
                            .state
                            .highlights
                            .iter()
                            .filter(|h| previous.contains(&h.id) && h.end > sel_start && h.start < sel_end)
                            .map(|h| h.id.clone())
                            .collect();
                        this.work.issues.retain(|i| !removed.contains(&i.id));
                        this.work
                            .issues
                            .extend(result.issues.into_iter().filter(|i| ranges.iter().any(|r| r.0 == i.id)));
                        this.work.sources_note = result.note;
                        this.work.claims_checked = result.claims_checked;
                        this.work.sources_status = ReviewStatus::Reviewed;
                        this.renumber_source_issues();
                        editor.update(cx, |editor, cx| {
                            editor.update_state(cx, |state| {
                                state.read_only = false;
                                state.merge_highlights(|h| removed.contains(&h.id), ranges);
                            })
                        });
                    }
                    Err(error) => {
                        this.work.sources_status = ReviewStatus::Error;
                        this.work.sources_error = Some(error.to_string());
                        editor.update(cx, |editor, cx| editor.update_state(cx, |state| state.read_only = false));
                    }
                }
                cx.notify();
            })
            .ok();
        }));
        cx.notify();
    }

    fn ask_chat_about_selection(&mut self, text: String, window: &mut Window, cx: &mut Context<Self>) {
        self.close_selection_menu(cx);
        self.work.restore_editor_focus = false;
        let quoted = text.lines().map(|line| format!("> {line}")).collect::<Vec<_>>().join("\n");
        let prompt = format!("{quoted}\n\n");
        self.chat.composer.update(cx, |composer, cx| {
            composer.set_value(prompt, window, cx);
            composer.focus(window, cx);
        });
        self.active_view = ProjectView::Chat;
        cx.notify();
    }

    fn dispatch_selection_action(&mut self, id: SelectionActionId, window: &mut Window, cx: &mut Context<Self>) {
        if self.sidebar.is_latex_project {
            let Some(editor) = self.work.latex.as_ref().and_then(|l| l.editor.clone()) else { return };
            let (s, e) = editor.read(cx).state.selection();
            if s >= e {
                return;
            }
            match id {
                SelectionActionId::ReviewSelection => self.review_latex_range(Some(s..e), cx),
                SelectionActionId::CheckSourcesSelection => self.check_latex_sources_range(Some(s..e), cx),
                SelectionActionId::AskChatSelection => {
                    let selected = editor.read(cx).state.selected_text().to_owned();
                    self.ask_chat_about_selection(selected, window, cx);
                }
            }
        } else {
            let Some(editor) = self.work.editor.clone() else { return };
            if editor.read(cx).state.is_collapsed() {
                return;
            }
            match id {
                SelectionActionId::ReviewSelection => self.review_draft_selection(cx),
                SelectionActionId::CheckSourcesSelection => self.check_draft_sources_selection(cx),
                SelectionActionId::AskChatSelection => {
                    let selected = editor.read(cx).state.selected_text();
                    self.ask_chat_about_selection(selected, window, cx);
                }
            }
        }
    }

    fn review_draft(&mut self, cx: &mut Context<Self>) {
        let Some((connection_id, provider, model)) = self.model_target() else { return };
        let (Some(editor), Some(project_id)) = (self.work.editor.clone(), self.work.project.clone()) else { return };
        if self.work.busy() {
            return;
        }
        self.work.close_model_menu();
        let draft = editor.read(cx).state.draft_text();
        if draft.text.trim().is_empty() {
            self.work.status = ReviewStatus::Error;
            self.work.error = Some("Write something before asking for a review.".into());
            cx.notify();
            return;
        }
        self.work.status = ReviewStatus::Reviewing;
        self.work.error = None;
        self.work.active = None;
        // Offsets refer to this exact text, so edits are paused until the review returns.
        editor.update(cx, |editor, cx| editor.update_state(cx, |state| state.read_only = true));
        let request = ProofreadRequest { project_id, connection_id, provider, model, text: draft.text.clone() };
        let client = self.client.clone();
        let task = cx.background_executor().spawn(async move { client.proofread(&request) });
        self.work._review = Some(cx.spawn(async move |this, cx| {
            let result = task.await;
            this.update(cx, |this, cx| {
                // The project changed meanwhile: this editor is gone.
                if this.work.editor.as_ref() != Some(&editor) {
                    return;
                }
                match result {
                    Ok(result) => {
                        let ranges: Vec<_> = result
                            .issues
                            .iter()
                            .filter_map(|issue| {
                                let (from, to) = draft.range(issue.start, issue.end)?;
                                Some((issue.id.clone(), issue.kind, from, to))
                            })
                            .collect();
                        // The source check's findings stay; the last review's go.
                        let sources = this.work.source_ids();
                        this.work.issues.retain(|i| i.source.is_some());
                        this.work
                            .issues
                            .extend(result.issues.into_iter().filter(|i| ranges.iter().any(|r| r.0 == i.id)));
                        this.work.essay = result.essay_file.map(|file| (file, result.essay_truncated));
                        this.work.topic = result.topic;
                        this.work.status = ReviewStatus::Reviewed;
                        editor.update(cx, |editor, cx| {
                            editor.update_state(cx, |state| {
                                state.read_only = false;
                                state.merge_highlights(|h| !sources.contains(&h.id), ranges);
                            })
                        });
                    }
                    Err(error) => {
                        this.work.status = ReviewStatus::Error;
                        let text = error.to_string();
                        this.work.error =
                            Some(if text.is_empty() { "Could not review the draft.".into() } else { text });
                        editor.update(cx, |editor, cx| editor.update_state(cx, |state| state.read_only = false));
                    }
                }
                cx.notify();
            })
            .ok();
        }));
        cx.notify();
    }

    /// Whether the open project has a source ready to search.
    fn has_ready_sources(&self) -> bool {
        self.docs.project_id() == self.work.project.as_deref()
            && self.docs.documents.iter().any(|d| d.index_status == crate::api::DocumentIndexStatus::Ready)
    }

    /// "Check sources": finds the draft's claims that the project's sources back up or contradict.
    fn check_sources(&mut self, cx: &mut Context<Self>) {
        let Some((connection_id, provider, model)) = self.model_target() else { return };
        let (Some(editor), Some(project_id)) = (self.work.editor.clone(), self.work.project.clone()) else { return };
        if self.work.busy() {
            return;
        }
        self.work.close_model_menu();
        let draft = editor.read(cx).state.draft_text();
        if draft.text.trim().is_empty() {
            self.work.sources_status = ReviewStatus::Error;
            self.work.sources_error = Some("Write something before checking it against your sources.".into());
            cx.notify();
            return;
        }
        self.work.sources_status = ReviewStatus::Reviewing;
        self.work.sources_error = None;
        self.work.active = None;
        // Offsets refer to this exact text, so edits are paused until the check returns.
        editor.update(cx, |editor, cx| editor.update_state(cx, |state| state.read_only = true));
        let request = ProofreadRequest { project_id, connection_id, provider, model, text: draft.text.clone() };
        let client = self.client.clone();
        let task = cx.background_executor().spawn(async move { client.corroborate(&request) });
        self.work._sources = Some(cx.spawn(async move |this, cx| {
            let result = task.await;
            this.update(cx, |this, cx| {
                if this.work.editor.as_ref() != Some(&editor) {
                    return;
                }
                match result {
                    Ok(result) => {
                        let ranges: Vec<_> = result
                            .issues
                            .iter()
                            .filter_map(|issue| {
                                let (from, to) = draft.range(issue.start, issue.end)?;
                                Some((issue.id.clone(), issue.kind, from, to))
                            })
                            .collect();
                        // The review's issues stay; the last check's findings go.
                        let previous = this.work.source_ids();
                        this.work.issues.retain(|i| i.source.is_none());
                        this.work
                            .issues
                            .extend(result.issues.into_iter().filter(|i| ranges.iter().any(|r| r.0 == i.id)));
                        this.work.sources_note = result.note;
                        this.work.claims_checked = result.claims_checked;
                        this.work.sources_status = ReviewStatus::Reviewed;
                        this.renumber_source_issues();
                        editor.update(cx, |editor, cx| {
                            editor.update_state(cx, |state| {
                                state.read_only = false;
                                state.merge_highlights(|h| previous.contains(&h.id), ranges);
                            })
                        });
                    }
                    Err(error) => {
                        this.work.sources_status = ReviewStatus::Error;
                        let text = error.to_string();
                        this.work.sources_error = Some(if text.is_empty() {
                            "Could not check the draft against your sources.".into()
                        } else {
                            text
                        });
                        editor.update(cx, |editor, cx| editor.update_state(cx, |state| state.read_only = false));
                    }
                }
                cx.notify();
            })
            .ok();
        }));
        cx.notify();
    }

    /// Keeps the "Cite as [n]" of supported claims in step with the project's citations.
    pub fn renumber_source_issues(&mut self) {
        if self.citations.project_id() == self.work.project.as_deref() {
            crate::citations::renumber(&mut self.work.issues, &self.citations.citations);
        }
    }

    /// Saves a supported claim's citation, then puts its `[n]` after the claim in the draft.
    fn cite_issue(&mut self, id: String, cx: &mut Context<Self>) {
        if self.work.citing.is_some() {
            return;
        }
        let Some(project_id) = self.work.project.clone() else { return };
        let Some(issue) = self.work.issues.iter().find(|i| i.id == id).cloned() else { return };
        let Some(source) = issue.source.clone().filter(|s| s.verdict == Verdict::Supports) else { return };
        self.work.citing = Some(id.clone());
        let input = NewCitation {
            document_id: source.document_id,
            claim: issue.quote.clone(),
            passage: Some(source.passage.clone()).filter(|p| !p.is_empty()),
            chunk_id: source.chunk_id,
            page: source.page,
        };
        let client = self.client.clone();
        let pid = project_id.clone();
        let task = cx.background_executor().spawn(async move { client.create_citation(&pid, &input) });
        self.work._cite = Some(cx.spawn(async move |this, cx| {
            let result = task.await;
            this.update(cx, |this, cx| {
                this.work.citing = None;
                match result {
                    Ok(citation) => {
                        if this.sidebar.is_latex_project {
                            let cite_key = citation.cite_key.clone().or_else(|| {
                                this.citations
                                    .citations
                                    .iter()
                                    .find(|c| c.document_id == citation.document_id && c.cite_key.is_some())
                                    .and_then(|c| c.cite_key.clone())
                            });
                            if this.work.latex.as_ref().is_some_and(|l| l.project_id == project_id) {
                                this.with_latex_editor(cx, |editor, cx| {
                                    editor.command(cx, |state| {
                                        state.insert_citation_for_highlight(&id, citation.number, cite_key.as_deref())
                                    })
                                });
                            }
                            if let Some(bib_rel) = citation.bib_file.clone() {
                                let reload_target = if let Some(latex) = &mut this.work.latex {
                                    latex.bib_file = Some(bib_rel.clone());
                                    if latex.relative_path == bib_rel {
                                        latex.pending_save = None;
                                        latex._save_timer = None;
                                        Some((latex.root_path.clone(), latex.editor.clone()))
                                    } else {
                                        None
                                    }
                                } else {
                                    None
                                };
                                if let Some((root, Some(editor))) = reload_target
                                    && let Ok(content) = crate::project_fs::read_project_file(&root, &bib_rel)
                                {
                                    editor.update(cx, |ed, cx| ed.reload_from_disk(content, cx));
                                }
                                if citation.bib_registered {
                                    this.refresh_project_files(cx);
                                }
                            }
                        } else if this.work.project.as_deref() == Some(project_id.as_str()) {
                            this.with_editor(cx, |editor, cx| {
                                editor.command(cx, |state| state.insert_citation_for_highlight(&id, citation.number))
                            });
                        }
                        this.citation_added(&project_id, citation);
                    }
                    Err(error) => this.error = Some(format!("Could not save the citation: {error}")),
                }
                cx.notify();
            })
            .ok();
        }));
        cx.notify();
    }

    pub fn render_work(&mut self, window: &mut Window, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        if self.sidebar.is_latex_project {
            self.ensure_latex_state(window, cx);
            if !self.work_has_selection_menu()
                && std::mem::take(&mut self.work.restore_editor_focus)
                && let Some(ed) = self.work.latex.as_ref().and_then(|l| l.editor.clone())
            {
                ed.update(cx, |e, cx| e.focus(window, cx));
            }
            let latex_editor = self.work.latex.as_ref().and_then(|l| l.editor.clone());
            let open_issues = latex_editor
                .as_ref()
                .map(|e| self.work.open_latex_issues(&e.read(cx).state.highlights))
                .unwrap_or_default();
            let menu = self.work.latex.as_ref().and_then(|l| l.selection_menu).and_then(|pt| {
                let chars = latex_editor.as_ref().map_or(0, |e| e.read(cx).state.selected_text().chars().count());
                (chars > 0).then_some((pt, chars))
            });
            let toolbar = self.render_latex_toolbar(latex_editor.as_ref(), &palette, window, cx);
            let body: AnyElement = if let Some(editor) = latex_editor {
                editor.into_any_element()
            } else if let Some(img_path) = self.work.latex.as_ref().and_then(|l| l.image_preview.clone()) {
                let rel = self.work.latex.as_ref().map(|l| l.relative_path.clone()).unwrap_or_default();
                div()
                    .flex_1()
                    .min_h_0()
                    .flex()
                    .flex_col()
                    .items_center()
                    .justify_center()
                    .gap(r(12.))
                    .p(r(24.))
                    .child(
                        gpui_kit::img(img_path)
                            .flex_1()
                            .min_h_0()
                            .max_w_full()
                            .max_h_full()
                            .object_fit(gpui_kit::ObjectFit::Contain)
                            .rounded(r(8.)),
                    )
                    .child(
                        div()
                            .flex_none()
                            .font_family(mono_font(cx))
                            .text_size(r(12.))
                            .text_color(palette.text_3)
                            .child(rel),
                    )
                    .into_any_element()
            } else if let Some(err) = self.work.latex.as_ref().and_then(|l| l.open_error.clone()) {
                let rel = self.work.latex.as_ref().map(|l| l.relative_path.clone()).unwrap_or_default();
                let binary = self.work.latex.as_ref().is_some_and(|l| l.binary_file);
                div()
                    .flex_1()
                    .flex()
                    .flex_col()
                    .items_center()
                    .justify_center()
                    .gap(r(8.))
                    .px(r(24.))
                    .text_center()
                    .child(
                        div()
                            .font_family(mono_font(cx))
                            .text_size(r(13.))
                            .font_weight(FontWeight::SEMIBOLD)
                            .text_color(palette.text)
                            .child(rel),
                    )
                    .child(
                        div()
                            .text_size(r(12.5))
                            .text_color(if binary { palette.text_3 } else { palette.danger })
                            .child(err),
                    )
                    .into_any_element()
            } else {
                div()
                    .flex_1()
                    .flex()
                    .items_center()
                    .justify_center()
                    .text_size(r(13.))
                    .text_color(palette.text_3)
                    .child("Select a file from the Manuscript sidebar to edit.")
                    .into_any_element()
            };
            let scale = window.rem_size() / px(16.);
            let reduce_motion = cx.reduce_motion();
            let (area_left, area_top, area_right, area_bottom) = self.editor_menu_area(window);
            if let Some(picker) = self.work.section_picker.as_mut() {
                picker.settle_push();
                if picker.base_left.is_none() {
                    let anchor_b = match picker.mode {
                        SectionMenuMode::InsertAside => self.work.popup_bounds.get(),
                        SectionMenuMode::ReplaceRef { .. } => self.work.section_level_bounds[0].get(),
                    };
                    if let Some(b) = anchor_b {
                        picker.base_left = Some(f32::from(b.left()));
                        picker.base_right = Some(f32::from(b.right()));
                        picker.base_top = Some(f32::from(b.top()));
                    }
                }
                if let (Some(base_left), Some(base_right), Some(base_top)) =
                    (picker.base_left, picker.base_right, picker.base_top)
                {
                    let sub_w = SECTION_SUBMENU_W * scale;
                    let gap = SECTION_SUBMENU_GAP * scale;
                    let margin = SECTION_SUBMENU_MARGIN * scale;
                    let sub_h = estimate_submenu_height(picker.newest_submenu_count(), scale);
                    let first_item_center_y = (SUBMENU_HEADER_H + 1.0 + 5.0 + MENU_ROW_H * 0.5) * scale;
                    let (target_x, target_y) = sections::compute_cascade_shift(sections::CascadeShiftInput {
                        base_left,
                        base_right,
                        base_top,
                        open_submenus: picker.open_submenus(),
                        sub_w,
                        gap,
                        area_left,
                        area_top,
                        area_right,
                        area_bottom,
                        margin,
                        mouse: picker.overflow_mouse.map(|p| (f32::from(p.x), f32::from(p.y))),
                        first_item_center_y,
                        submenu_h: sub_h,
                    });
                    if (target_x - picker.push_x).abs() > 0.5 || (target_y - picker.shift_y).abs() > 0.5 {
                        picker.animate_shift_to(target_x, target_y, reduce_motion);
                    }
                }
                if picker.is_pushing() {
                    window.request_animation_frame();
                }
            }
            let menu_el = menu.map(|(pt, chars)| self.render_selection_menu(pt, chars, &palette, window, cx));
            let submenu_els = self.render_section_submenus(&palette, window, cx);
            return div()
                .track_focus(&self.selection_menu_focus)
                .relative()
                .flex_1()
                .min_h_0()
                .flex()
                .on_mouse_move(cx.listener(Self::on_work_mouse_move))
                .child(
                    div()
                        .relative()
                        .flex_1()
                        .min_w_0()
                        .flex()
                        .flex_col()
                        .rounded(r(10.))
                        .border_1()
                        .border_color(palette.border_soft)
                        .bg(palette.bg)
                        .overflow_hidden()
                        .child(bounds_probe(self.work.editor_pane_bounds.clone()))
                        .child(toolbar)
                        .child(body),
                )
                .child(self.render_feedback(open_issues, &palette, cx))
                .when_some(menu_el, |this, el| this.child(el))
                .children(submenu_els)
                .into_any_element();
        }
        let Some(editor) = self.work_editor(window, cx) else { return div().into_any_element() };
        if !self.work_has_selection_menu() && std::mem::take(&mut self.work.restore_editor_focus) {
            editor.update(cx, |e, cx| e.focus(window, cx));
        }
        let open_issues = self.work.open_issues(&editor.read(cx).state);
        let menu = self.work.draft_selection_menu.and_then(|pt| {
            let chars = editor.read(cx).state.selected_text().chars().count();
            (chars > 0).then_some((pt, chars))
        });
        let menu_el = menu.map(|(pt, chars)| self.render_selection_menu(pt, chars, &palette, window, cx));
        div()
            .track_focus(&self.selection_menu_focus)
            .relative()
            .flex_1()
            .min_h_0()
            .flex()
            .on_mouse_move(cx.listener(Self::on_work_mouse_move))
            .child(
                div()
                    .relative()
                    .flex_1()
                    .min_w_0()
                    .flex()
                    .flex_col()
                    .rounded(r(10.))
                    .border_1()
                    .border_color(palette.border_soft)
                    .bg(palette.bg)
                    .overflow_hidden()
                    .child(bounds_probe(self.work.editor_pane_bounds.clone()))
                    .child(self.render_draft_toolbar(&editor, window, cx))
                    .child(editor.clone()),
            )
            .child(self.render_feedback(open_issues, &palette, cx))
            .when_some(menu_el, |this, el| this.child(el))
            .into_any_element()
    }

    fn editor_menu_area(&self, window: &Window) -> (f32, f32, f32, f32) {
        if let Some(b) = self.work.editor_pane_bounds.get() {
            (f32::from(b.left()), f32::from(b.top()), f32::from(b.right()), f32::from(b.bottom()))
        } else {
            let vp = window.viewport_size();
            (0.0, 0.0, f32::from(vp.width), f32::from(vp.height))
        }
    }

    fn ensure_selection_filter(&mut self, window: &mut Window, cx: &mut Context<Self>) -> Entity<InputState> {
        if let Some(input) = self.work.selection_filter.clone() {
            return input;
        }
        let input = cx.new(|cx| InputState::new(window, cx).placeholder("Search actions…"));
        let sub = cx.subscribe_in(&input, window, |this, _, event: &InputEvent, _, cx| {
            if matches!(event, InputEvent::Change) {
                this.work.selection_menu_reset_active = true;
                this.work.selection_menu_needs_scroll_init = true;
                cx.notify();
            }
        });
        input.update(cx, |s, cx| s.focus(window, cx));
        self.work.selection_filter = Some(input.clone());
        self.work._selection_filter_sub = Some(sub);
        input
    }

    fn load_project_sections(&self) -> Vec<SectionNode> {
        self.work.latex.as_ref().map(|l| l.section_registry.sections().to_vec()).unwrap_or_default()
    }

    fn open_section_level1_keyboard(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        let popup_b = self.work.popup_bounds.get();
        if self.work.section_picker.is_none() {
            let roots = self.load_project_sections();
            self.work.section_picker = Some(SectionPickerState::new(SectionMenuMode::InsertAside, roots, false));
        }
        let mouse_origin = window.mouse_position();
        if let Some(picker) = self.work.section_picker.as_mut() {
            if picker.base_left.is_none()
                && let Some(b) = popup_b
            {
                picker.base_left = Some(f32::from(b.left()));
                picker.base_right = Some(f32::from(b.right()));
                picker.base_top = Some(f32::from(b.top()));
            }
            picker.level1_open = true;
            picker.active_level = 1;
            picker.selected_row[0] = 0;
            picker.opened_by_keyboard = true;
            picker.overflow_mouse = None;
            picker.opened_at[0] = Some(Instant::now());
            picker.reopen_cooldown_until[0] = None;
        }
        self.work.selection_kbd_active = true;
        self.work.selection_kbd_mouse_origin = Some(mouse_origin);
        window.focus(&self.selection_menu_focus, cx);
        self.work.section_level_scrolls[0].scroll_to_item(0);
        self.retarget_stack_push(window, cx);
        cx.notify();
    }

    fn current_popup_selected_chars(&self, cx: &App) -> usize {
        if self.sidebar.is_latex_project {
            self.work
                .latex
                .as_ref()
                .and_then(|l| l.editor.as_ref())
                .map_or(0, |e| e.read(cx).state.selected_text().chars().count())
        } else {
            self.work.editor.as_ref().map_or(0, |e| e.read(cx).state.selected_text().chars().count())
        }
    }

    fn active_visual_latex_editor(&self, cx: &App) -> Option<Entity<LatexEditor>> {
        self.sidebar.is_latex_project.then(|| self.work.latex.as_ref().and_then(|l| l.editor.clone())).flatten().filter(
            |ed| {
                let state = ed.read(cx);
                state.is_tex && state.mode == LatexViewMode::Visual
            },
        )
    }

    fn build_popup_rows(
        &self,
        query: &str,
        selected_chars: usize,
        spawned_above: bool,
        cx: &App,
    ) -> (Vec<PopupMenuItem>, Vec<PopupListRow>) {
        let matches_query = |label: &str, cat: &str| {
            query.is_empty() || label.to_lowercase().contains(query) || cat.to_lowercase().contains(query)
        };
        let visual_latex_ed = self.active_visual_latex_editor(cx);
        let mod_hint = if cfg!(target_os = "macos") { "⌘" } else { "Ctrl " };

        let mut ref_items: Vec<PopupMenuItem> = Vec::new();
        let mut fmt_items: Vec<PopupMenuItem> = Vec::new();
        if let Some(ed) = visual_latex_ed {
            if matches_query("Reference section", "reference") {
                ref_items.push(PopupMenuItem::ReferenceSection);
            }
            let active_fmt = ed.read(cx).state.active_visual_state();
            let fmt_buttons: [(LatexFormatButton, Option<String>); 9] = [
                (("Bold", "B", active_fmt.bold, |s| s.toggle_wrap("\\textbf{", "}")), Some(format!("{mod_hint}B"))),
                (("Italic", "I", active_fmt.italic, |s| s.toggle_wrap("\\textit{", "}")), Some(format!("{mod_hint}I"))),
                (("Underline", "U", active_fmt.underline, |s| s.toggle_wrap("\\underline{", "}")), None),
                (("Heading 1", "H1", active_fmt.heading_level == Some(1), |s| s.set_heading_level(1)), None),
                (("Heading 2", "H2", active_fmt.heading_level == Some(2), |s| s.set_heading_level(2)), None),
                (("Heading 3", "H3", active_fmt.heading_level == Some(3), |s| s.set_heading_level(3)), None),
                (("Bulleted list", "•", active_fmt.bullet_list, |s| s.insert_list("itemize")), None),
                (("Numbered list", "1.", active_fmt.ordered_list, |s| s.insert_list("enumerate")), None),
                (("Inline math", "∑", false, |s| s.toggle_wrap("$", "$")), Some(format!("{mod_hint}M"))),
            ];
            for ((label, glyph, pressed, cmd), shortcut) in fmt_buttons {
                if matches_query(label, "styling") {
                    fmt_items.push(PopupMenuItem::LatexFormat { label, glyph, pressed, cmd, shortcut });
                }
            }
        }

        let ctx = SelectionActionContext {
            has_model: self.model_target().is_some(),
            has_ready_sources: self.has_ready_sources(),
            busy: self.work.busy(),
            selected_chars,
        };
        let action_items: Vec<PopupMenuItem> = selection_actions::selection_actions(&ctx)
            .into_iter()
            .filter(|spec| matches_query(spec.label, "feedback review"))
            .map(PopupMenuItem::Action)
            .collect();

        let mut items: Vec<PopupMenuItem> = Vec::new();
        let mut rows: Vec<PopupListRow> = Vec::new();
        if !spawned_above {
            for (header, bucket) in [("Reference", ref_items), ("Styling", fmt_items), ("Feedback", action_items)] {
                if bucket.is_empty() {
                    continue;
                }
                if query.is_empty() {
                    rows.push(PopupListRow::Header(header));
                }
                for item in bucket {
                    let idx = items.len();
                    rows.push(PopupListRow::Item(idx, item.clone()));
                    items.push(item);
                }
            }
        } else if !query.is_empty() {
            let mut combined: Vec<PopupMenuItem> = Vec::new();
            combined.extend(ref_items);
            combined.extend(fmt_items);
            combined.extend(action_items);
            combined.reverse();
            for item in combined {
                let idx = items.len();
                rows.push(PopupListRow::Item(idx, item.clone()));
                items.push(item);
            }
        } else {
            for (header, mut bucket) in [("Feedback", action_items), ("Styling", fmt_items), ("Reference", ref_items)] {
                if bucket.is_empty() {
                    continue;
                }
                bucket.reverse();
                rows.push(PopupListRow::Header(header));
                for item in bucket {
                    let idx = items.len();
                    rows.push(PopupListRow::Item(idx, item.clone()));
                    items.push(item);
                }
            }
        }
        (items, rows)
    }

    pub fn handle_selection_menu_keystroke(
        &mut self,
        event: &gpui_kit::KeystrokeEvent,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) -> bool {
        if !self.work_has_selection_menu()
            || self.settings.is_some()
            || self.new_project.is_some()
            || self.confirm.is_some()
        {
            return false;
        }
        let mods = event.keystroke.modifiers;
        if mods.control || mods.platform || mods.alt {
            return false;
        }
        let key = event.keystroke.key.as_str();
        if key == "escape" {
            self.close_selection_menu(cx);
            return true;
        }
        let active_level = self.work.section_picker.as_ref().filter(|p| p.level1_open).map_or(0, |p| p.active_level);
        let mouse_origin = window.mouse_position();

        if active_level == 0 {
            let query = self
                .work
                .selection_filter
                .as_ref()
                .map(|f| f.read(cx).value().trim().to_lowercase())
                .unwrap_or_default();
            let selected_chars = self.current_popup_selected_chars(cx);
            let spawned_above = self.work.selection_menu_spawned_above.unwrap_or(false);
            let (items, _) = self.build_popup_rows(&query, selected_chars, spawned_above, cx);
            match key {
                "up" => {
                    if !items.is_empty() {
                        self.work.selection_menu_active_idx = self.work.selection_menu_active_idx.saturating_sub(1);
                        self.work.selection_menu_scroll_to_active = true;
                        self.work.selection_kbd_active = true;
                        self.work.selection_kbd_mouse_origin = Some(mouse_origin);
                        cx.notify();
                    }
                    true
                }
                "down" => {
                    if !items.is_empty() {
                        self.work.selection_menu_active_idx =
                            (self.work.selection_menu_active_idx + 1).min(items.len() - 1);
                        self.work.selection_menu_scroll_to_active = true;
                        self.work.selection_kbd_active = true;
                        self.work.selection_kbd_mouse_origin = Some(mouse_origin);
                        cx.notify();
                    }
                    true
                }
                "right" => {
                    if matches!(items.get(self.work.selection_menu_active_idx), Some(PopupMenuItem::ReferenceSection)) {
                        self.open_section_level1_keyboard(window, cx);
                        true
                    } else {
                        false
                    }
                }
                "enter" => {
                    match items.get(self.work.selection_menu_active_idx).cloned() {
                        Some(PopupMenuItem::ReferenceSection) => {
                            self.open_section_level1_keyboard(window, cx);
                        }
                        Some(PopupMenuItem::LatexFormat { cmd, .. }) => {
                            if let Some(ed) = self.active_visual_latex_editor(cx) {
                                ed.update(cx, |e, cx| e.command_keeping_selection_menu(cx, cmd));
                            }
                            if let Some(f) = self.work.selection_filter.clone() {
                                f.update(cx, |s, cx| s.focus(window, cx));
                            }
                        }
                        Some(PopupMenuItem::Action(spec)) if spec.enabled => {
                            self.dispatch_selection_action(spec.id, window, cx);
                        }
                        _ => {}
                    }
                    true
                }
                _ => false,
            }
        } else {
            let mut do_retarget = false;
            let mut refocus_filter = false;
            let mut apply_node: Option<SectionNode> = None;
            let mut scroll_level: Option<(usize, usize)> = None;
            let mut clear_l2_l3 = false;
            let mut clear_l3 = false;
            let mut clear_all = false;
            let mut mark_kbd = false;
            let mut changed = false;

            if let Some(picker) = self.work.section_picker.as_mut() {
                match key {
                    "up" => {
                        let lvl = active_level - 1;
                        picker.selected_row[lvl] = picker.selected_row[lvl].saturating_sub(1);
                        scroll_level = Some((lvl, picker.selected_row[lvl]));
                        mark_kbd = true;
                        changed = true;
                    }
                    "down" => {
                        let lvl = active_level - 1;
                        let len = match active_level {
                            1 => picker.roots.len(),
                            2 => picker.hovered_l1.and_then(|i| picker.roots.get(i)).map_or(0, |n| n.children.len()),
                            _ => picker
                                .hovered_l1
                                .and_then(|i| picker.roots.get(i))
                                .and_then(|n| picker.hovered_l2.and_then(|j| n.children.get(j)))
                                .map_or(0, |n| n.children.len()),
                        };
                        if len > 0 {
                            picker.selected_row[lvl] = (picker.selected_row[lvl] + 1).min(len - 1);
                            scroll_level = Some((lvl, picker.selected_row[lvl]));
                            changed = true;
                        }
                        mark_kbd = true;
                    }
                    "right" => {
                        mark_kbd = true;
                        if active_level == 1 {
                            let row = picker.selected_row[0];
                            if picker.roots.get(row).is_some_and(|n| !n.children.is_empty()) {
                                picker.hovered_l1 = Some(row);
                                picker.hovered_l2 = None;
                                picker.level2_anchor = None;
                                picker.level3_anchor = None;
                                picker.active_level = 2;
                                picker.selected_row[1] = 0;
                                picker.opened_by_keyboard = true;
                                picker.overflow_mouse = None;
                                picker.opened_at[1] = Some(Instant::now());
                                picker.reopen_cooldown_until[1] = None;
                                clear_l2_l3 = true;
                                scroll_level = Some((1, 0));
                                do_retarget = true;
                                changed = true;
                            }
                        } else if active_level == 2 {
                            let row = picker.selected_row[1];
                            let has_grand = picker
                                .hovered_l1
                                .and_then(|i| picker.roots.get(i))
                                .and_then(|n| n.children.get(row))
                                .is_some_and(|n| !n.children.is_empty());
                            if has_grand {
                                picker.hovered_l2 = Some(row);
                                picker.level3_anchor = None;
                                picker.active_level = 3;
                                picker.selected_row[2] = 0;
                                picker.opened_by_keyboard = true;
                                picker.overflow_mouse = None;
                                picker.opened_at[2] = Some(Instant::now());
                                picker.reopen_cooldown_until[2] = None;
                                clear_l3 = true;
                                scroll_level = Some((2, 0));
                                do_retarget = true;
                                changed = true;
                            }
                        }
                    }
                    "left" => {
                        mark_kbd = true;
                        if active_level == 3 {
                            picker.hovered_l2 = None;
                            picker.level_hovered[2] = false;
                            picker.level3_anchor = None;
                            picker.opened_at[2] = None;
                            picker.active_level = 2;
                            clear_l3 = true;
                            do_retarget = true;
                            changed = true;
                        } else if active_level == 2 {
                            picker.hovered_l1 = None;
                            picker.hovered_l2 = None;
                            picker.level_hovered[1] = false;
                            picker.level_hovered[2] = false;
                            picker.level2_anchor = None;
                            picker.level3_anchor = None;
                            picker.opened_at[1] = None;
                            picker.opened_at[2] = None;
                            picker.active_level = 1;
                            clear_l2_l3 = true;
                            do_retarget = true;
                            changed = true;
                        } else if active_level == 1 && matches!(picker.mode, SectionMenuMode::InsertAside) {
                            picker.level1_open = false;
                            picker.level_hovered = [false; 3];
                            picker.level1_anchor = None;
                            picker.overflow_mouse = None;
                            picker.opened_at = [None; 3];
                            picker.active_level = 0;
                            clear_all = true;
                            do_retarget = true;
                            refocus_filter = true;
                            changed = true;
                        }
                    }
                    "enter" => {
                        apply_node = match active_level {
                            1 => picker.roots.get(picker.selected_row[0]).cloned(),
                            2 => picker
                                .hovered_l1
                                .and_then(|i| picker.roots.get(i))
                                .and_then(|n| n.children.get(picker.selected_row[1]))
                                .cloned(),
                            _ => picker
                                .hovered_l1
                                .and_then(|i| picker.roots.get(i))
                                .and_then(|n| picker.hovered_l2.and_then(|j| n.children.get(j)))
                                .and_then(|n| n.children.get(picker.selected_row[2]))
                                .cloned(),
                        };
                    }
                    _ => {}
                }
            }

            if clear_all {
                self.clear_section_bounds();
            } else if clear_l2_l3 {
                self.work.section_level_bounds[1].set(None);
                self.work.section_level_bounds[2].set(None);
                self.work.active_trigger_bounds[0].set(None);
                self.work.active_trigger_bounds[1].set(None);
            } else if clear_l3 {
                self.work.section_level_bounds[2].set(None);
                self.work.active_trigger_bounds[1].set(None);
            }
            if mark_kbd {
                self.work.selection_kbd_active = true;
                self.work.selection_kbd_mouse_origin = Some(mouse_origin);
            }
            if let Some((lvl, row)) = scroll_level {
                self.work.section_level_scrolls[lvl].scroll_to_item(row);
            }
            if let Some(node) = apply_node {
                self.apply_section_reference(node, window, cx);
                return true;
            }
            if do_retarget {
                self.retarget_stack_push(window, cx);
            }
            if refocus_filter && let Some(f) = self.work.selection_filter.clone() {
                f.update(cx, |s, cx| s.focus(window, cx));
            }
            if changed {
                cx.notify();
            }
            true
        }
    }

    fn retarget_stack_push(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        let scale = window.rem_size() / px(16.);
        let reduce_motion = cx.reduce_motion();
        let (area_left, area_top, area_right, area_bottom) = self.editor_menu_area(window);
        if let Some(picker) = self.work.section_picker.as_mut()
            && let (Some(base_left), Some(base_right), Some(base_top)) =
                (picker.base_left, picker.base_right, picker.base_top)
        {
            let sub_w = SECTION_SUBMENU_W * scale;
            let gap = SECTION_SUBMENU_GAP * scale;
            let margin = SECTION_SUBMENU_MARGIN * scale;
            let sub_h = estimate_submenu_height(picker.newest_submenu_count(), scale);
            let first_item_center_y = (SUBMENU_HEADER_H + 1.0 + 5.0 + MENU_ROW_H * 0.5) * scale;
            let (target_x, target_y) = sections::compute_cascade_shift(sections::CascadeShiftInput {
                base_left,
                base_right,
                base_top,
                open_submenus: picker.open_submenus(),
                sub_w,
                gap,
                area_left,
                area_top,
                area_right,
                area_bottom,
                margin,
                mouse: picker.overflow_mouse.map(|p| (f32::from(p.x), f32::from(p.y))),
                first_item_center_y,
                submenu_h: sub_h,
            });
            picker.animate_shift_to(target_x, target_y, reduce_motion);
        }
    }

    fn is_aiming_at_open_child(
        &self,
        cursor: Point<Pixels>,
        prev_cursor: Option<Point<Pixels>>,
        parent_level: usize,
    ) -> bool {
        let Some(picker) = self.work.section_picker.as_ref() else {
            return false;
        };
        if picker.level_hovered[parent_level] {
            return false;
        }
        if let Some(prev) = prev_cursor
            && f32::from(cursor.x) < f32::from(prev.x) - 0.5
        {
            return false;
        }
        let (is_open, anchor, bounds_opt) = match parent_level {
            0 => (picker.level1_open, picker.level1_anchor, self.work.section_level_bounds[0].get()),
            1 => (picker.hovered_l1.is_some(), picker.level2_anchor, self.work.section_level_bounds[1].get()),
            2 => (picker.hovered_l2.is_some(), picker.level3_anchor, self.work.section_level_bounds[2].get()),
            _ => return false,
        };
        if !is_open {
            return false;
        }
        let (Some(anchor), Some(b)) = (anchor, bounds_opt) else {
            return false;
        };
        sections::is_in_aim_corridor(
            (f32::from(cursor.x), f32::from(cursor.y)),
            (f32::from(anchor.x), f32::from(anchor.y)),
            f32::from(b.left()),
            f32::from(b.top()),
            f32::from(b.right()),
            f32::from(b.bottom()),
            SubmenuSide::Right,
        )
    }

    fn is_aiming_at_model_sub(&self, cursor: Point<Pixels>, prev_cursor: Option<Point<Pixels>>) -> bool {
        let Some(menu) = self.work.model_menu.as_ref() else {
            return false;
        };
        if menu.sub_hovered || menu.open_sub.is_none() {
            return false;
        }
        let (Some(anchor), Some(root_b), Some(sub_b)) =
            (menu.sub_anchor, self.work.model_root_bounds.get(), self.work.model_sub_bounds.get())
        else {
            return false;
        };
        let side =
            if f32::from(sub_b.left()) < f32::from(root_b.left()) { SubmenuSide::Left } else { SubmenuSide::Right };
        if let Some(prev) = prev_cursor {
            let moving_away = match side {
                SubmenuSide::Left => f32::from(cursor.x) > f32::from(prev.x) + 0.5,
                SubmenuSide::Right => f32::from(cursor.x) < f32::from(prev.x) - 0.5,
            };
            if moving_away {
                return false;
            }
        }
        sections::is_in_aim_corridor(
            (f32::from(cursor.x), f32::from(cursor.y)),
            (f32::from(anchor.x), f32::from(anchor.y)),
            f32::from(sub_b.left()),
            f32::from(sub_b.top()),
            f32::from(sub_b.right()),
            f32::from(sub_b.bottom()),
            side,
        )
    }

    fn on_model_menu_mouse_move(&mut self, event: &MouseMoveEvent, cx: &mut Context<Self>) {
        let pos = event.position;
        let Some(open_sub) = self.work.model_menu.as_ref().and_then(|m| m.open_sub) else {
            return;
        };
        let trig_idx = usize::from(open_sub == ModelSubmenu::Model);
        let root_b = self.work.model_root_bounds.get();
        let sub_b = self.work.model_sub_bounds.get();
        let trig_b = self.work.model_trigger_bounds[trig_idx].get();
        let in_root = root_b.is_some_and(|b| point_in_padded_bounds(pos, b, 2.0));
        let in_sub = sub_b.is_some_and(|b| point_in_padded_bounds(pos, b, 2.0));
        let in_trig = trig_b.is_some_and(|b| point_in_padded_bounds(pos, b, 4.0));

        let prev_pos = if let Some(menu) = self.work.model_menu.as_mut() {
            if menu.opened_by_keyboard && menu.kbd_mouse_origin.is_some() {
                if let Some(origin) = menu.kbd_mouse_origin {
                    let dist = (f32::from(pos.x) - f32::from(origin.x)).hypot(f32::from(pos.y) - f32::from(origin.y));
                    if dist <= 6.0 {
                        return;
                    }
                }
                menu.kbd_mouse_origin = None;
            }
            let prev = menu.last_mouse_pos.replace(pos);
            if in_sub {
                menu.sub_hovered = true;
                menu.opened_by_keyboard = false;
            } else if in_root {
                menu.opened_by_keyboard = false;
            }
            prev
        } else {
            return;
        };

        let aim = self.is_aiming_at_model_sub(pos, prev_pos);
        let mut closed = false;
        if let Some(menu) = self.work.model_menu.as_mut()
            && !menu.opened_by_keyboard
            && sub_b.is_some()
            && !in_sub
            && (menu.sub_hovered || (!menu.in_open_grace() && !in_trig && !aim))
        {
            menu.open_sub = None;
            menu.sub_hovered = false;
            menu.sub_anchor = None;
            menu.opened_at = None;
            menu.cooldown_until = Some(Instant::now() + SUBMENU_REOPEN_COOLDOWN);
            menu.active_level = 0;
            self.work.model_sub_bounds.set(None);
            closed = true;
        }
        if closed {
            cx.notify();
        }
    }

    pub fn handle_model_menu_keystroke(
        &mut self,
        event: &gpui_kit::KeystrokeEvent,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) -> bool {
        if self.work.model_menu.is_none()
            || self.settings.is_some()
            || self.new_project.is_some()
            || self.confirm.is_some()
        {
            return false;
        }
        let mods = event.keystroke.modifiers;
        if mods.control || mods.platform || mods.alt {
            return false;
        }
        let key = event.keystroke.key.as_str();
        if key == "escape" {
            self.work.close_model_menu();
            cx.notify();
            return true;
        }
        let mouse_origin = window.mouse_position();
        let active_level = self.work.model_menu.as_ref().map_or(0, |m| m.active_level);
        if active_level == 0 {
            match key {
                "up" => {
                    if let Some(menu) = self.work.model_menu.as_mut() {
                        menu.root_selected = menu.root_selected.saturating_sub(1);
                        cx.notify();
                    }
                    true
                }
                "down" => {
                    if let Some(menu) = self.work.model_menu.as_mut() {
                        menu.root_selected = (menu.root_selected + 1).min(1);
                        cx.notify();
                    }
                    true
                }
                "right" | "enter" => {
                    let connections =
                        crate::chat_model::chat_connections(&self.models.providers, &self.models.connections);
                    let active_conn = self.active_connection_id();
                    let selected_model_id = self.selected_model_id().map(str::to_owned);
                    let groups = crate::providers::group_models(&self.models.models, selected_model_id.as_deref());
                    let Some(menu) = self.work.model_menu.as_mut() else {
                        return true;
                    };
                    let sub = if menu.root_selected == 0 { ModelSubmenu::Provider } else { ModelSubmenu::Model };
                    let initial_idx = match sub {
                        ModelSubmenu::Provider => {
                            connections.iter().position(|c| Some(c.id) == active_conn).unwrap_or(0)
                        }
                        ModelSubmenu::Model => groups
                            .shown
                            .iter()
                            .position(|m| selected_model_id.as_deref() == Some(m.id.as_str()))
                            .unwrap_or(0),
                    };
                    menu.open_sub = Some(sub);
                    menu.sub_hovered = false;
                    menu.sub_anchor = None;
                    menu.opened_at = Some(Instant::now());
                    menu.cooldown_until = None;
                    menu.active_level = 1;
                    menu.sub_selected = initial_idx;
                    menu.opened_by_keyboard = true;
                    menu.kbd_mouse_origin = Some(mouse_origin);
                    self.work.model_sub_bounds.set(None);
                    self.work.model_sub_scroll.scroll_to_item(initial_idx);
                    cx.notify();
                    true
                }
                _ => false,
            }
        } else {
            let open_sub = self.work.model_menu.as_ref().and_then(|m| m.open_sub);
            let connections = crate::chat_model::chat_connections(&self.models.providers, &self.models.connections);
            let selected_model_id = self.selected_model_id().map(str::to_owned);
            let groups = crate::providers::group_models(&self.models.models, selected_model_id.as_deref());
            match key {
                "up" => {
                    let mut scroll_idx = None;
                    if let Some(menu) = self.work.model_menu.as_mut() {
                        menu.sub_selected = menu.sub_selected.saturating_sub(1);
                        menu.opened_by_keyboard = true;
                        menu.kbd_mouse_origin = Some(mouse_origin);
                        scroll_idx = Some(menu.sub_selected);
                    }
                    if let Some(idx) = scroll_idx {
                        self.work.model_sub_scroll.scroll_to_item(idx);
                    }
                    cx.notify();
                    true
                }
                "down" => {
                    let len = match open_sub {
                        Some(ModelSubmenu::Provider) => connections.len(),
                        Some(ModelSubmenu::Model) => groups.shown.len(),
                        None => 0,
                    };
                    let mut scroll_idx = None;
                    if let Some(menu) = self.work.model_menu.as_mut() {
                        if len > 0 {
                            menu.sub_selected = (menu.sub_selected + 1).min(len - 1);
                            scroll_idx = Some(menu.sub_selected);
                        }
                        menu.opened_by_keyboard = true;
                        menu.kbd_mouse_origin = Some(mouse_origin);
                    }
                    if let Some(idx) = scroll_idx {
                        self.work.model_sub_scroll.scroll_to_item(idx);
                    }
                    cx.notify();
                    true
                }
                "left" => {
                    if let Some(menu) = self.work.model_menu.as_mut() {
                        menu.open_sub = None;
                        menu.sub_hovered = false;
                        menu.sub_anchor = None;
                        menu.opened_at = None;
                        menu.active_level = 0;
                        self.work.model_sub_bounds.set(None);
                    }
                    cx.notify();
                    true
                }
                "enter" => {
                    let idx = self.work.model_menu.as_ref().map_or(0, |m| m.sub_selected);
                    match open_sub {
                        Some(ModelSubmenu::Provider) => {
                            if let Some(conn) = connections.get(idx) {
                                let id = conn.id;
                                self.select_connection(id, cx);
                                if let Some(menu) = self.work.model_menu.as_mut() {
                                    menu.open_sub = Some(ModelSubmenu::Model);
                                    menu.root_selected = 1;
                                    menu.sub_selected = 0;
                                    menu.sub_hovered = false;
                                    menu.opened_at = Some(Instant::now());
                                    menu.cooldown_until = None;
                                    menu.opened_by_keyboard = true;
                                    menu.kbd_mouse_origin = Some(mouse_origin);
                                }
                                self.work.model_sub_bounds.set(None);
                                self.work.model_sub_scroll.scroll_to_item(0);
                                cx.notify();
                            }
                        }
                        Some(ModelSubmenu::Model) => {
                            if let Some(model) = groups.shown.get(idx) {
                                let id = model.id.clone();
                                self.select_model(id, cx);
                                self.work.close_model_menu();
                                cx.notify();
                            }
                        }
                        None => {}
                    }
                    true
                }
                _ => false,
            }
        }
    }

    fn on_work_mouse_move(&mut self, event: &MouseMoveEvent, window: &mut Window, cx: &mut Context<Self>) {
        if self.work.model_menu.is_some() {
            self.on_model_menu_mouse_move(event, cx);
        }
        if !self.work_has_selection_menu() {
            return;
        }
        let pos = event.position;
        if self.work.selection_kbd_active {
            if let Some(origin) = self.work.selection_kbd_mouse_origin {
                let dist = (f32::from(pos.x) - f32::from(origin.x)).hypot(f32::from(pos.y) - f32::from(origin.y));
                if dist <= 6.0 {
                    return;
                }
            }
            self.work.selection_kbd_active = false;
            self.work.selection_kbd_mouse_origin = None;
        }
        let prev_pos = self.work.last_mouse_pos.replace(pos);
        if self.work.section_picker.as_ref().is_some_and(SectionPickerState::is_pushing) {
            return;
        }
        let popup_b = self.work.popup_bounds.get();
        let ref_b = self.work.ref_btn_bounds.get();
        let l1_b = self
            .work
            .section_picker
            .as_ref()
            .filter(|p| p.level1_open)
            .and_then(|_| self.work.section_level_bounds[0].get());
        let l2_b = self
            .work
            .section_picker
            .as_ref()
            .filter(|p| p.hovered_l1.is_some())
            .and_then(|_| self.work.section_level_bounds[1].get());
        let l3_b = self
            .work
            .section_picker
            .as_ref()
            .filter(|p| p.hovered_l2.is_some())
            .and_then(|_| self.work.section_level_bounds[2].get());

        let in_popup = popup_b.is_some_and(|b| point_in_padded_bounds(pos, b, 2.0));
        let in_l1 = l1_b.is_some_and(|b| point_in_padded_bounds(pos, b, 2.0));
        let in_l2 = l2_b.is_some_and(|b| point_in_padded_bounds(pos, b, 2.0));
        let in_l3 = l3_b.is_some_and(|b| point_in_padded_bounds(pos, b, 2.0));
        let in_any = in_popup || in_l1 || in_l2 || in_l3;

        if in_any {
            self.work.selection_menu_hovered = true;
            if let Some(picker) = self.work.section_picker.as_mut() {
                picker.opened_by_keyboard = false;
            }
        }
        if (in_l1 || in_l2 || in_l3)
            && self.work.selection_filter.as_ref().is_some_and(|f| f.read(cx).focus_handle(cx).is_focused(window))
        {
            window.focus(&self.selection_menu_focus, cx);
        } else if in_popup
            && !in_l1
            && !in_l2
            && !in_l3
            && !self.work.section_picker.as_ref().is_some_and(|p| p.level1_open)
            && let Some(f) = self.work.selection_filter.clone()
            && !f.read(cx).focus_handle(cx).is_focused(window)
        {
            f.update(cx, |s, cx| s.focus(window, cx));
        }

        let gap = SECTION_SUBMENU_GAP * (window.rem_size() / px(16.));
        let bridge0 = matches!(
            (popup_b, l1_b),
            (Some(a), Some(b)) if point_in_menu_bridge(pos, a, b, gap)
        );
        let bridge1 = matches!(
            (l1_b, l2_b),
            (Some(a), Some(b)) if point_in_menu_bridge(pos, a, b, gap)
        );
        let bridge2 = matches!(
            (l2_b, l3_b),
            (Some(a), Some(b)) if point_in_menu_bridge(pos, a, b, gap)
        );

        let aim0 = self.is_aiming_at_open_child(pos, prev_pos, 0);
        let aim1 = self.is_aiming_at_open_child(pos, prev_pos, 1);
        let aim2 = self.is_aiming_at_open_child(pos, prev_pos, 2);
        let trig0 = self.work.active_trigger_bounds[0].get().is_some_and(|b| point_in_padded_bounds(pos, b, 4.0));
        let trig1 = self.work.active_trigger_bounds[1].get().is_some_and(|b| point_in_padded_bounds(pos, b, 4.0));

        let mut closed_any = false;
        let mut refocus_filter = false;
        let now = Instant::now();
        if let Some(picker) = self.work.section_picker.as_mut() {
            if in_l1 {
                picker.level_hovered[0] = true;
            }
            if in_l2 {
                picker.level_hovered[1] = true;
            }
            if in_l3 {
                picker.level_hovered[2] = true;
            }

            if !picker.opened_by_keyboard {
                if picker.hovered_l2.is_some()
                    && l3_b.is_some()
                    && !in_l3
                    && (picker.level_hovered[2] || (!picker.in_open_grace(2) && !trig1 && !aim2 && !bridge2))
                {
                    picker.hovered_l2 = None;
                    picker.level_hovered[2] = false;
                    picker.level3_anchor = None;
                    picker.opened_at[2] = None;
                    picker.reopen_cooldown_until[2] = Some(now + SUBMENU_REOPEN_COOLDOWN);
                    if picker.active_level == 3 {
                        picker.active_level = 2;
                    }
                    self.work.section_level_bounds[2].set(None);
                    self.work.active_trigger_bounds[1].set(None);
                    closed_any = true;
                }

                if picker.hovered_l1.is_some()
                    && picker.hovered_l2.is_none()
                    && l2_b.is_some()
                    && !in_l2
                    && (picker.level_hovered[1] || (!picker.in_open_grace(1) && !trig0 && !aim1 && !bridge1))
                {
                    picker.hovered_l1 = None;
                    picker.level_hovered[1] = false;
                    picker.level2_anchor = None;
                    picker.opened_at[1] = None;
                    picker.reopen_cooldown_until[1] = Some(now + SUBMENU_REOPEN_COOLDOWN);
                    if picker.active_level >= 2 {
                        picker.active_level = 1;
                    }
                    self.work.section_level_bounds[1].set(None);
                    self.work.active_trigger_bounds[0].set(None);
                    closed_any = true;
                }

                if matches!(picker.mode, SectionMenuMode::InsertAside)
                    && picker.level1_open
                    && picker.hovered_l1.is_none()
                    && l1_b.is_some()
                    && !in_l1
                    && (picker.level_hovered[0]
                        || (!picker.in_open_grace(0)
                            && !ref_b.is_some_and(|b| point_in_padded_bounds(pos, b, 3.0))
                            && !aim0
                            && !bridge0))
                {
                    picker.level1_open = false;
                    picker.level_hovered[0] = false;
                    picker.level1_anchor = None;
                    picker.overflow_mouse = None;
                    picker.opened_at[0] = None;
                    picker.reopen_cooldown_until[0] = Some(now + SUBMENU_REOPEN_COOLDOWN);
                    picker.active_level = 0;
                    self.work.section_level_bounds[0].set(None);
                    if in_popup {
                        refocus_filter = true;
                    }
                    closed_any = true;
                }
            }
        }
        if refocus_filter && let Some(f) = self.work.selection_filter.clone() {
            f.update(cx, |s, cx| s.focus(window, cx));
        }
        if closed_any {
            self.retarget_stack_push(window, cx);
            cx.notify();
        }
        if in_any || bridge0 || bridge1 || bridge2 || aim0 || aim1 || aim2 {
            return;
        }
        if self.work.selection_menu_hovered && !self.work.section_picker.as_ref().is_some_and(|p| p.opened_by_keyboard)
        {
            self.close_selection_menu(cx);
        }
    }

    fn apply_section_reference(&mut self, node: SectionNode, window: &mut Window, cx: &mut Context<Self>) {
        let Some((root_path, active_rel, ed)) = self
            .work
            .latex
            .as_ref()
            .and_then(|l| l.editor.clone().map(|ed| (l.root_path.clone(), l.relative_path.clone(), ed)))
        else {
            self.close_selection_menu(cx);
            return;
        };
        let mode = self.work.section_picker.as_ref().map(|p| p.mode.clone()).unwrap_or(SectionMenuMode::InsertAside);
        let (label, same_file_label_insert) = if let Some(existing_label) = node.label {
            (existing_label, None)
        } else {
            let existing = self.work.latex.as_ref().map(|l| l.section_registry.all_labels()).unwrap_or_default();
            let new_label = sections::slugify_label(node.level, &node.title, &existing);
            let insertion = sections::label_insertion_text(&new_label);
            if node.relative_path == active_rel {
                (new_label, Some((node.heading_end_offset, insertion)))
            } else {
                let Ok(mut src) = crate::project_fs::read_project_file(&root_path, &node.relative_path) else {
                    self.close_selection_menu(cx);
                    return;
                };
                let at = src.floor_char_boundary(node.heading_end_offset.min(src.len()));
                src.insert_str(at, &insertion);
                if crate::project_fs::write_project_file(&root_path, &node.relative_path, &src).is_err() {
                    self.close_selection_menu(cx);
                    return;
                }
                if let Some(latex) = &mut self.work.latex {
                    latex.section_registry.update_file(&node.relative_path, &src);
                }
                (new_label, None)
            }
        };
        match mode {
            SectionMenuMode::InsertAside => {
                let (sel_start, sel_end) = ed.read(cx).state.selection();
                ed.update(cx, |e, cx| {
                    e.insert_or_replace_ref(same_file_label_insert, sel_start..sel_end, false, &label, cx);
                    e.focus(window, cx);
                });
            }
            SectionMenuMode::ReplaceRef { source_range, .. } => {
                ed.update(cx, |e, cx| {
                    e.insert_or_replace_ref(same_file_label_insert, source_range, true, &label, cx);
                    e.focus(window, cx);
                });
            }
        }
        self.close_selection_menu(cx);
    }

    fn render_section_level(
        &self,
        spec: SectionLevelSpec<'_>,
        palette: &Palette,
        cx: &mut Context<Self>,
    ) -> AnyElement {
        let SectionLevelSpec {
            level_idx,
            nodes,
            active_child,
            kbd_selected,
            current_ref_label,
            pos,
            anchor_top_left,
            snap_to_window,
            header_label,
        } = spec;
        let palette = *palette;
        let rows: Vec<AnyElement> = if nodes.is_empty() {
            vec![
                div()
                    .px(r(10.))
                    .py(r(10.))
                    .text_size(r(13.))
                    .text_color(palette.text_3)
                    .child("No sections found")
                    .into_any_element(),
            ]
        } else {
            nodes
                .iter()
                .enumerate()
                .map(|(idx, node)| {
                    let has_children = !node.children.is_empty() && level_idx < 2;
                    let is_expanded = active_child == Some(idx);
                    let is_kbd_selected = kbd_selected == Some(idx);
                    let is_exact_ref = current_ref_label.is_some() && node.label.as_deref() == current_ref_label;
                    let contains_ref =
                        !is_exact_ref && current_ref_label.is_some_and(|lbl| sections::node_contains_label(node, lbl));
                    let node_for_click = node.clone();
                    let node_for_arrow = node.clone();
                    let num = node.number.clone();
                    let title = node.title.clone();
                    let main_btn = div()
                        .id(SharedString::from(format!("sec-ref-l{level_idx}-{idx}")))
                        .flex_1()
                        .min_w_0()
                        .h_full()
                        .px(r(10.))
                        .flex()
                        .items_center()
                        .gap(r(10.))
                        .cursor_pointer()
                        .rounded(r(7.))
                        .on_click(cx.listener(move |this, _, window, cx| {
                            this.apply_section_reference(node_for_click.clone(), window, cx);
                        }))
                        .when_some(num, |this, n| {
                            this.child(
                                div()
                                    .flex_none()
                                    .font_family(mono_font(cx))
                                    .text_size(r(12.))
                                    .text_color(palette.text_3)
                                    .child(n),
                            )
                        })
                        .child(
                            div()
                                .flex_1()
                                .min_w_0()
                                .truncate()
                                .text_size(r(13.5))
                                .font_weight(if is_exact_ref { FontWeight::SEMIBOLD } else { FontWeight::NORMAL })
                                .text_color(if is_exact_ref { palette.accent } else { palette.text })
                                .child(title),
                        )
                        .when(is_exact_ref || contains_ref, |this| {
                            this.child(div().flex_none().size(r(6.)).rounded_full().bg(if is_exact_ref {
                                palette.accent
                            } else {
                                fade(palette.accent, 0.45)
                            }))
                        });
                    div()
                        .id(SharedString::from(format!("sec-ref-row-l{level_idx}-{idx}")))
                        .w_full()
                        .h(r(MENU_ROW_H))
                        .flex()
                        .items_center()
                        .rounded(r(7.))
                        .when(is_expanded || is_exact_ref, |this| this.bg(fade(palette.active, 0.8)))
                        .when(is_kbd_selected && !(is_expanded || is_exact_ref), |this| this.bg(palette.hover))
                        .hover(move |s| s.bg(palette.hover))
                        .child(main_btn)
                        .when(has_children, |this| {
                            this.child(
                                div()
                                    .id(SharedString::from(format!("sec-ref-end-l{level_idx}-{idx}")))
                                    .relative()
                                    .w(r(32.))
                                    .h_full()
                                    .flex_none()
                                    .flex()
                                    .items_center()
                                    .justify_center()
                                    .rounded(r(7.))
                                    .text_size(r(13.))
                                    .text_color(if is_expanded { palette.text } else { palette.text_3 })
                                    .cursor_pointer()
                                    .hover(move |s| s.bg(palette.active).text_color(palette.text))
                                    .when(is_expanded && level_idx < 2, |this| {
                                        this.child(bounds_probe(self.work.active_trigger_bounds[level_idx].clone()))
                                    })
                                    .on_click(cx.listener(move |this, _, window, cx| {
                                        this.apply_section_reference(node_for_arrow.clone(), window, cx);
                                    }))
                                    .on_hover(cx.listener(move |this, hovered: &bool, window, cx| {
                                        if !*hovered {
                                            return;
                                        }
                                        let target_level = level_idx + 1;
                                        if this.work.section_picker.as_ref().is_some_and(|p| {
                                            let already_open = if level_idx == 0 {
                                                p.hovered_l1 == Some(idx)
                                            } else {
                                                p.hovered_l2 == Some(idx)
                                            };
                                            already_open || p.in_cooldown(target_level)
                                        }) {
                                            return;
                                        }
                                        let cursor = window.mouse_position();
                                        if this.is_aiming_at_open_child(cursor, this.work.last_mouse_pos, target_level)
                                        {
                                            return;
                                        }
                                        let Some(picker) = this.work.section_picker.as_mut() else {
                                            return;
                                        };
                                        picker.opened_by_keyboard = false;
                                        picker.overflow_mouse = Some(cursor);
                                        picker.opened_at[target_level] = Some(Instant::now());
                                        picker.reopen_cooldown_until[target_level] = None;
                                        picker.selected_row[target_level] = 0;
                                        picker.active_level = target_level + 1;
                                        if level_idx == 0 {
                                            picker.hovered_l1 = Some(idx);
                                            picker.level2_anchor = Some(cursor);
                                            picker.hovered_l2 = None;
                                            picker.level3_anchor = None;
                                            picker.level_hovered[1] = false;
                                            picker.level_hovered[2] = false;
                                            picker.opened_at[2] = None;
                                            this.work.section_level_bounds[1].set(None);
                                            this.work.section_level_bounds[2].set(None);
                                            this.work.active_trigger_bounds[1].set(None);
                                        } else {
                                            picker.hovered_l2 = Some(idx);
                                            picker.level3_anchor = Some(cursor);
                                            picker.level_hovered[2] = false;
                                            this.work.section_level_bounds[2].set(None);
                                        }
                                        this.retarget_stack_push(window, cx);
                                        cx.notify();
                                    }))
                                    .child("▸"),
                            )
                        })
                        .into_any_element()
                })
                .collect()
        };
        let card = div()
            .id(SharedString::from(format!("section-submenu-l{level_idx}")))
            .relative()
            .w(r(SECTION_SUBMENU_W))
            .max_h(r(SECTION_SUBMENU_MAX_H))
            .rounded(r(10.))
            .border_1()
            .border_color(palette.dialog_border)
            .bg(palette.elevated)
            .shadow_lg()
            .flex()
            .flex_col()
            .overflow_hidden()
            .occlude()
            .on_scroll(|_, _, cx| cx.stop_propagation())
            .on_mouse_move(cx.listener(Self::on_work_mouse_move))
            .on_mouse_down(MouseButton::Left, |_, _, cx| cx.stop_propagation())
            .child(bounds_probe(self.work.section_level_bounds[level_idx].clone()))
            .child(
                div()
                    .h(r(SUBMENU_HEADER_H))
                    .flex_none()
                    .px(r(12.))
                    .flex()
                    .items_center()
                    .border_b_1()
                    .border_color(palette.border_soft)
                    .text_size(r(12.5))
                    .text_color(palette.text_3)
                    .opacity(0.5)
                    .child(header_label),
            )
            .child(
                div()
                    .id(SharedString::from(format!("section-submenu-scroll-l{level_idx}")))
                    .flex_1()
                    .min_h_0()
                    .overflow_y_scroll()
                    .track_scroll(&self.work.section_level_scrolls[level_idx])
                    .p(r(5.))
                    .flex()
                    .flex_col()
                    .gap(r(2.))
                    .children(rows),
            );
        let anchor = if anchor_top_left { Anchor::TopLeft } else { Anchor::BottomLeft };
        let child_el = if snap_to_window {
            crate::motion::pop_in(SharedString::from(format!("section-submenu-in-l{level_idx}")), card)
                .into_any_element()
        } else {
            crate::motion::slide_in(
                SharedString::from(format!("section-submenu-in-l{level_idx}")),
                card,
                90,
                crate::motion::EASE_OUT_QUICK,
                -16.0,
                0.0,
            )
            .into_any_element()
        };
        let mut anchored_el = anchored().position(pos).anchor(anchor);
        if snap_to_window {
            anchored_el = anchored_el.snap_to_window_with_margin(px(SECTION_SUBMENU_MARGIN));
        }
        deferred(anchored_el.child(child_el)).with_priority(11 + level_idx).into_any_element()
    }

    fn render_section_submenus(&self, palette: &Palette, window: &Window, cx: &mut Context<Self>) -> Vec<AnyElement> {
        let Some(picker) = self.work.section_picker.as_ref() else {
            return Vec::new();
        };
        if !picker.level1_open {
            return Vec::new();
        }
        let current_ref_label = match &picker.mode {
            SectionMenuMode::InsertAside => None,
            SectionMenuMode::ReplaceRef { current_label, .. } => Some(current_label.as_str()),
        };
        let scale = window.rem_size() / px(16.);
        let sub_w = SECTION_SUBMENU_W * scale;
        let gap = SECTION_SUBMENU_GAP * scale;
        let margin = SECTION_SUBMENU_MARGIN * scale;
        let (push_x, shift_y) = picker.current_shift();
        let (area_left, area_top, area_right, area_bottom) = self.editor_menu_area(window);
        let mut l2_el = None;
        let mut l3_el = None;

        let l1_h = estimate_submenu_height(picker.roots.len(), scale);
        let (l1_pos, l1_top_left, l1_snap, x1, top_y) = match &picker.mode {
            SectionMenuMode::ReplaceRef { anchor, .. } => {
                if let (Some(base_left), Some(base_top)) = (picker.base_left, picker.base_top) {
                    let x = base_left - push_x;
                    let y = (base_top + shift_y)
                        .clamp(area_top + margin, (area_bottom - margin - l1_h).max(area_top + margin));
                    (point(px(x), px(y)), true, false, x, y)
                } else {
                    let (x, y, _) = sections::clamp_menu_origin(
                        f32::from(anchor.x),
                        f32::from(anchor.y),
                        sub_w,
                        l1_h,
                        area_left,
                        area_top,
                        area_right,
                        area_bottom,
                        margin,
                    );
                    (point(px(x), px(y)), true, false, x, y)
                }
            }
            SectionMenuMode::InsertAside => {
                let (base_right, base_top) = if let (Some(br), Some(bt)) = (picker.base_right, picker.base_top) {
                    (br, bt)
                } else if let Some(b) = self.work.popup_bounds.get() {
                    (f32::from(b.right()), f32::from(b.top()))
                } else {
                    (area_left + margin + POPUP_MENU_W * scale, area_top + margin)
                };
                let x = base_right - push_x + gap;
                let y =
                    (base_top + shift_y).clamp(area_top + margin, (area_bottom - margin - l1_h).max(area_top + margin));
                (point(px(x), px(y)), true, false, x, y)
            }
        };
        let l1_el = self.render_section_level(
            SectionLevelSpec {
                level_idx: 0,
                nodes: &picker.roots,
                active_child: picker.hovered_l1,
                kbd_selected: (picker.active_level == 1).then_some(picker.selected_row[0]),
                current_ref_label,
                pos: l1_pos,
                anchor_top_left: l1_top_left,
                snap_to_window: l1_snap,
                header_label: submenu_header_label(0, &picker.roots),
            },
            palette,
            cx,
        );

        if let Some(i1) = picker.hovered_l1
            && let Some(ch) = picker.roots.get(i1)
            && !ch.children.is_empty()
        {
            let l2_h = estimate_submenu_height(ch.children.len(), scale);
            let x2 = x1 + sub_w + gap;
            let y2 = top_y.clamp(area_top + margin, (area_bottom - margin - l2_h).max(area_top + margin));
            l2_el = Some(self.render_section_level(
                SectionLevelSpec {
                    level_idx: 1,
                    nodes: &ch.children,
                    active_child: picker.hovered_l2,
                    kbd_selected: (picker.active_level == 2).then_some(picker.selected_row[1]),
                    current_ref_label,
                    pos: point(px(x2), px(y2)),
                    anchor_top_left: true,
                    snap_to_window: false,
                    header_label: submenu_header_label(1, &ch.children),
                },
                palette,
                cx,
            ));

            if let Some(i2) = picker.hovered_l2
                && let Some(sec) = ch.children.get(i2)
                && !sec.children.is_empty()
            {
                let l3_h = estimate_submenu_height(sec.children.len(), scale);
                let x3 = x2 + sub_w + gap;
                let y3 = top_y.clamp(area_top + margin, (area_bottom - margin - l3_h).max(area_top + margin));
                l3_el = Some(self.render_section_level(
                    SectionLevelSpec {
                        level_idx: 2,
                        nodes: &sec.children,
                        active_child: None,
                        kbd_selected: (picker.active_level == 3).then_some(picker.selected_row[2]),
                        current_ref_label,
                        pos: point(px(x3), px(y3)),
                        anchor_top_left: true,
                        snap_to_window: false,
                        header_label: submenu_header_label(2, &sec.children),
                    },
                    palette,
                    cx,
                ));
            }
        }
        let mut out = Vec::with_capacity(3);
        out.push(l1_el);
        if let Some(el) = l2_el {
            out.push(el);
        }
        if let Some(el) = l3_el {
            out.push(el);
        }
        out
    }

    fn render_selection_menu(
        &mut self,
        pos: Point<Pixels>,
        selected_chars: usize,
        palette: &Palette,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) -> AnyElement {
        let palette = *palette;
        let filter = self.ensure_selection_filter(window, cx);
        let query = filter.read(cx).value().trim().to_lowercase();
        let scale = window.rem_size() / px(16.);
        let margin = SECTION_SUBMENU_MARGIN * scale;
        let (area_left, area_top, area_right, area_bottom) = self.editor_menu_area(window);
        let spawned_above = if let Some(v) = self.work.selection_menu_spawned_above {
            v
        } else {
            let (_, _, above) = sections::clamp_menu_origin(
                f32::from(pos.x),
                f32::from(pos.y),
                POPUP_MENU_W * scale,
                POPUP_MENU_MAX_H * scale,
                area_left,
                area_top,
                area_right,
                area_bottom,
                margin,
            );
            self.work.selection_menu_spawned_above = Some(above);
            above
        };

        let (items, rows) = self.build_popup_rows(&query, selected_chars, spawned_above, cx);
        if std::mem::take(&mut self.work.selection_menu_reset_active) {
            self.work.selection_menu_active_idx = if spawned_above { items.len().saturating_sub(1) } else { 0 };
        } else if !items.is_empty() {
            self.work.selection_menu_active_idx = self.work.selection_menu_active_idx.min(items.len() - 1);
        } else {
            self.work.selection_menu_active_idx = 0;
        }
        let active_idx = self.work.selection_menu_active_idx;
        let traveling_submenus = self.work.section_picker.as_ref().is_some_and(|p| {
            p.level1_open && (p.active_level > 0 || p.level_hovered[0] || p.level_hovered[1] || p.level_hovered[2])
        });
        let section_open = self.work.section_picker.as_ref().is_some_and(|p| p.level1_open);
        let visual_latex_ed = self.active_visual_latex_editor(cx);

        let category_header = |name: &'static str| {
            div()
                .px(r(10.))
                .pt(r(8.))
                .pb(r(3.))
                .text_size(r(11.))
                .font_weight(FontWeight::MEDIUM)
                .text_color(palette.text_3)
                .child(name)
                .into_any_element()
        };

        let mut list_items: Vec<AnyElement> = Vec::with_capacity(rows.len());
        let mut active_child_index: Option<usize> = None;
        let estimated_rows = rows.len().max(1);

        for row in rows {
            match row {
                PopupListRow::Header(name) => list_items.push(category_header(name)),
                PopupListRow::Item(idx, item) => {
                    let is_active = !traveling_submenus && idx == active_idx;
                    if is_active {
                        active_child_index = Some(list_items.len());
                    }
                    let el = match item {
                        PopupMenuItem::ReferenceSection => div()
                            .id("sel-fmt-ref-section")
                            .relative()
                            .w_full()
                            .h(r(MENU_ROW_H))
                            .px(r(10.))
                            .flex()
                            .items_center()
                            .gap(r(10.))
                            .rounded(r(7.))
                            .when(section_open, |this| this.bg(fade(palette.active, 0.85)))
                            .when(is_active && !section_open, |this| this.bg(palette.hover))
                            .cursor_pointer()
                            .hover(move |s| s.bg(palette.hover))
                            .child(bounds_probe(self.work.ref_btn_bounds.clone()))
                            .on_hover(cx.listener(|this, hovered: &bool, window, cx| {
                                if !*hovered {
                                    return;
                                }
                                if this.work.section_picker.as_ref().is_some_and(|p| p.level1_open || p.in_cooldown(0))
                                {
                                    return;
                                }
                                this.work.selection_menu_hovered = true;
                                let cursor = window.mouse_position();
                                let popup_b = this.work.popup_bounds.get();
                                if this.work.section_picker.is_none() {
                                    let roots = this.load_project_sections();
                                    this.work.section_picker =
                                        Some(SectionPickerState::new(SectionMenuMode::InsertAside, roots, false));
                                }
                                let Some(picker) = this.work.section_picker.as_mut() else {
                                    return;
                                };
                                if picker.base_left.is_none()
                                    && let Some(b) = popup_b
                                {
                                    picker.base_left = Some(f32::from(b.left()));
                                    picker.base_right = Some(f32::from(b.right()));
                                    picker.base_top = Some(f32::from(b.top()));
                                }
                                picker.level1_open = true;
                                picker.opened_by_keyboard = false;
                                picker.opened_at[0] = Some(Instant::now());
                                picker.reopen_cooldown_until[0] = None;
                                picker.active_level = 0;
                                picker.level1_anchor = Some(cursor);
                                picker.overflow_mouse = Some(cursor);
                                this.retarget_stack_push(window, cx);
                                cx.notify();
                            }))
                            .child(
                                div()
                                    .w(r(20.))
                                    .flex_none()
                                    .flex()
                                    .items_center()
                                    .justify_center()
                                    .text_size(r(14.5))
                                    .text_color(if section_open { palette.text } else { palette.text_2 })
                                    .child("§"),
                            )
                            .child(
                                div()
                                    .flex_1()
                                    .min_w_0()
                                    .truncate()
                                    .text_size(r(13.5))
                                    .text_color(palette.text)
                                    .child("Reference section"),
                            )
                            .child(
                                div()
                                    .flex_none()
                                    .text_size(r(12.))
                                    .text_color(if section_open { palette.text } else { palette.text_3 })
                                    .child("▸"),
                            )
                            .into_any_element(),
                        PopupMenuItem::LatexFormat { label, glyph, pressed, cmd, shortcut } => {
                            let ed_opt = visual_latex_ed.clone();
                            let filter_click = filter.clone();
                            div()
                                .id(SharedString::from(format!("sel-fmt-{label}")))
                                .w_full()
                                .h(r(MENU_ROW_H))
                                .px(r(10.))
                                .flex()
                                .items_center()
                                .gap(r(10.))
                                .rounded(r(7.))
                                .when(pressed, |this| this.bg(fade(palette.active, 0.85)))
                                .when(is_active && !pressed, |this| this.bg(palette.hover))
                                .cursor_pointer()
                                .hover(move |s| s.bg(if pressed { palette.active } else { palette.hover }))
                                .focus_ring()
                                .on_click(cx.listener(move |_, _, window, cx| {
                                    if let Some(ed) = ed_opt.as_ref() {
                                        ed.update(cx, |e, cx| e.command_keeping_selection_menu(cx, cmd));
                                    }
                                    filter_click.update(cx, |s, cx| s.focus(window, cx));
                                }))
                                .child(
                                    div()
                                        .w(r(20.))
                                        .flex_none()
                                        .flex()
                                        .items_center()
                                        .justify_center()
                                        .text_size(r(13.))
                                        .text_color(if pressed { palette.accent } else { palette.text_2 })
                                        .map(|this| match label {
                                            "Bold" | "Heading 1" | "Heading 2" | "Heading 3" => {
                                                this.font_weight(FontWeight::BOLD)
                                            }
                                            "Italic" => this.italic(),
                                            "Underline" => this.underline(),
                                            _ => this,
                                        })
                                        .child(glyph),
                                )
                                .child(
                                    div()
                                        .flex_1()
                                        .min_w_0()
                                        .truncate()
                                        .text_size(r(13.5))
                                        .text_color(palette.text)
                                        .child(label),
                                )
                                .when_some(shortcut, |this, sc| {
                                    this.child(
                                        div()
                                            .flex_none()
                                            .font_family(mono_font(cx))
                                            .text_size(r(11.))
                                            .text_color(palette.text_3)
                                            .child(sc),
                                    )
                                })
                                .into_any_element()
                        }
                        PopupMenuItem::Action(spec) => {
                            let id = spec.id;
                            let tip = spec.disabled_reason.unwrap_or(spec.description);
                            div()
                                .id(SharedString::from(format!("sel-action-{}", spec.label)))
                                .w_full()
                                .h(r(MENU_ROW_H))
                                .px(r(10.))
                                .flex()
                                .items_center()
                                .gap(r(10.))
                                .rounded(r(7.))
                                .text_size(r(13.5))
                                .text_color(if spec.enabled { palette.text } else { palette.text_3 })
                                .when(is_active, |this| this.bg(palette.hover))
                                .when(spec.enabled, |this| {
                                    this.cursor_pointer().hover(move |s| s.bg(palette.hover)).on_click(cx.listener(
                                        move |this, _, window, cx| this.dispatch_selection_action(id, window, cx),
                                    ))
                                })
                                .when(!spec.enabled, |this| this.opacity(0.55))
                                .tooltip(Tip::text(tip).build())
                                .child(div().w(r(20.)).flex_none().flex().items_center().justify_center().child(
                                    icon(spec.icon).size(14.5).color(if spec.enabled {
                                        palette.accent
                                    } else {
                                        palette.text_3
                                    }),
                                ))
                                .child(div().flex_1().min_w_0().truncate().child(spec.label))
                                .into_any_element()
                        }
                    };
                    list_items.push(el);
                }
            }
        }

        if list_items.is_empty() {
            list_items.push(
                div()
                    .px(r(10.))
                    .py(r(10.))
                    .text_size(r(13.))
                    .text_color(palette.text_3)
                    .child("No matching actions")
                    .into_any_element(),
            );
        }

        if std::mem::take(&mut self.work.selection_menu_needs_scroll_init) {
            if spawned_above {
                self.work.selection_menu_scroll.scroll_to_bottom();
            } else {
                self.work.selection_menu_scroll.scroll_to_item(0);
            }
        } else if std::mem::take(&mut self.work.selection_menu_scroll_to_active)
            && let Some(ci) = active_child_index
        {
            self.work.selection_menu_scroll.scroll_to_item(ci);
        }

        let search_bar = div()
            .h(r(SEARCH_BAR_H))
            .flex_none()
            .px(r(10.))
            .flex()
            .items_center()
            .when(!spawned_above, |this| this.border_b_1())
            .when(spawned_above, |this| this.border_t_1())
            .border_color(palette.border_soft)
            .when(traveling_submenus, |this| this.opacity(0.42))
            .child(Input::new(&filter).appearance(false).bordered(false).disabled(traveling_submenus));

        let scroll_list = div()
            .id("selection-menu-scroll")
            .flex_1()
            .min_h_0()
            .overflow_y_scroll()
            .track_scroll(&self.work.selection_menu_scroll)
            .p(r(5.))
            .flex()
            .flex_col()
            .gap(r(2.))
            .children(list_items);

        let bar = div()
            .id("selection-action-menu")
            .relative()
            .w(r(POPUP_MENU_W))
            .max_h(r(POPUP_MENU_MAX_H))
            .rounded(r(10.))
            .border_1()
            .border_color(palette.dialog_border)
            .bg(palette.elevated)
            .shadow_md()
            .flex()
            .flex_col()
            .overflow_hidden()
            .occlude()
            .on_scroll(|_, _, cx| cx.stop_propagation())
            .on_mouse_move(cx.listener(Self::on_work_mouse_move))
            .on_mouse_down(MouseButton::Left, |_, _, cx| cx.stop_propagation())
            .child(bounds_probe(self.work.popup_bounds.clone()))
            .map(|this| {
                if spawned_above {
                    this.child(scroll_list).child(search_bar)
                } else {
                    this.child(search_bar).child(scroll_list)
                }
            });

        let (anchor_pos, anchor_corner) = if let Some(picker) = self.work.section_picker.as_ref()
            && matches!(picker.mode, SectionMenuMode::InsertAside)
            && let (Some(base_left), Some(base_top)) = (picker.base_left, picker.base_top)
        {
            let (push_x, shift_y) = picker.current_shift();
            (point(px(base_left - push_x), px(base_top + shift_y)), Anchor::TopLeft)
        } else {
            let popup_h =
                (SEARCH_BAR_H + 1.0 + estimated_rows as f32 * (MENU_ROW_H + 2.0) + 10.0).min(POPUP_MENU_MAX_H) * scale;
            let (x, y, _) = sections::clamp_menu_origin(
                f32::from(pos.x),
                f32::from(pos.y),
                POPUP_MENU_W * scale,
                popup_h,
                area_left,
                area_top,
                area_right,
                area_bottom,
                margin,
            );
            if spawned_above {
                let bottom_y = f32::from(pos.y).clamp(area_top + margin + popup_h, area_bottom - margin);
                (point(px(x), px(bottom_y)), Anchor::BottomLeft)
            } else {
                (point(px(x), px(y)), Anchor::TopLeft)
            }
        };
        deferred(
            anchored()
                .position(anchor_pos)
                .anchor(anchor_corner)
                .child(crate::motion::pop_in("selection-menu-in", bar)),
        )
        .with_priority(10)
        .into_any_element()
    }

    fn render_latex_toolbar(
        &mut self,
        editor: Option<&Entity<LatexEditor>>,
        palette: &Palette,
        window: &Window,
        cx: &mut Context<Self>,
    ) -> AnyElement {
        let palette = *palette;
        let (mode, is_tex, words) = match editor {
            Some(e) => {
                let ed = e.read(cx);
                (ed.mode, ed.is_tex, ed.state.word_count())
            }
            None => (LatexViewMode::Source, false, 0),
        };
        let mode_btn = |id: &'static str, label: &'static str, target: LatexViewMode, enabled: bool| {
            let active = mode == target;
            let ed = editor.cloned();
            div()
                .id(id)
                .h(r(24.))
                .px(r(10.))
                .flex()
                .items_center()
                .rounded(r(RADIUS_SM))
                .text_size(r(11.5))
                .font_weight(if active { FontWeight::SEMIBOLD } else { FontWeight::MEDIUM })
                .map(|this| {
                    if active {
                        this.bg(palette.elevated).border_1().border_color(palette.border_soft).text_color(palette.text)
                    } else if enabled {
                        this.text_color(palette.text_2).cursor_pointer().hover(move |s| s.text_color(palette.text))
                    } else {
                        this.text_color(palette.text_3).opacity(0.5)
                    }
                })
                .when(!enabled, |this| this.tooltip(Tip::text("Visual mode is available for .tex files").build()))
                .when(enabled && ed.is_some(), |this| {
                    let ed = ed.unwrap();
                    this.focus_ring().on_click(cx.listener(move |_, _, _, cx| {
                        ed.update(cx, |e, cx| e.set_mode(target, cx));
                    }))
                })
                .child(label)
        };
        let mode_toggle = div()
            .p(r(2.))
            .flex()
            .gap(r(2.))
            .rounded(r(RADIUS_MD))
            .border_1()
            .border_color(palette.border_soft)
            .bg(palette.sidebar)
            .child(mode_btn("latex-mode-source", "Source", LatexViewMode::Source, true))
            .child(mode_btn("latex-mode-visual", "Visual", LatexViewMode::Visual, is_tex));

        let reviewing = self.work.status == ReviewStatus::Reviewing;
        let checking = self.work.sources_status == ReviewStatus::Reviewing;
        let busy = self.work.busy();
        let target = self.model_target();
        let has_sources = self.has_ready_sources();
        let can_review = target.is_some() && !busy && editor.is_some();
        let can_check = target.is_some() && has_sources && !busy && editor.is_some();
        let check_button =
            div()
                .id("latex-check-sources")
                .h(r(30.))
                .px(r(12.))
                .flex()
                .items_center()
                .gap(r(6.))
                .rounded_full()
                .border_1()
                .border_color(palette.border)
                .text_color(palette.text)
                .text_size(r(12.))
                .font_weight(FontWeight::MEDIUM)
                .map(|this| {
                    if can_check {
                        this.cursor_pointer().hover(move |s| s.bg(palette.hover))
                    } else {
                        this.opacity(0.5)
                    }
                })
                .when(can_check, |this| {
                    this.focus_ring().on_click(cx.listener(|this, _, _, cx| this.check_latex_sources_range(None, cx)))
                })
                .child(if checking {
                    status_glyph(StatusTone::Running, 12., palette.text_2)
                } else {
                    icon("cite").size(13.).color(palette.text_2).into_any_element()
                })
                .child(if checking { "Checking…" } else { "Check sources" });
        let review_button = div()
            .id("latex-review-doc")
            .h(r(30.))
            .px(r(14.))
            .flex()
            .items_center()
            .gap(r(7.))
            .rounded_full()
            .bg(palette.accent)
            .text_color(palette.accent_ink)
            .text_size(r(12.))
            .font_weight(FontWeight::SEMIBOLD)
            .map(|this| if can_review { this.cursor_pointer() } else { this.opacity(0.5) })
            .when(can_review, |this| {
                this.focus_ring().on_click(cx.listener(|this, _, _, cx| this.review_latex_range(None, cx)))
            })
            .when(reviewing, |this| this.child(status_glyph(StatusTone::Running, 12., palette.accent_ink)))
            .child(if reviewing { "Reviewing…" } else { "Review document" });

        div()
            .flex()
            .flex_wrap()
            .items_center()
            .gap_x(r(10.))
            .gap_y(r(8.))
            .px(r(16.))
            .py(r(8.))
            .border_b_1()
            .border_color(palette.border_soft)
            .child(mode_toggle)
            .child(
                div()
                    .text_size(r(11.))
                    .text_color(palette.text_3)
                    .child(format!("{words} {}", if words == 1 { "word" } else { "words" })),
            )
            .child(
                div()
                    .ml_auto()
                    .flex()
                    .items_center()
                    .gap(r(8.))
                    .child(self.render_editor_theme_selector(&palette, cx))
                    .child(self.render_model_selector(busy, &palette, window, cx))
                    .child(check_button)
                    .child(review_button),
            )
            .into_any_element()
    }

    fn render_draft_toolbar(
        &mut self,
        editor: &Entity<DraftEditor>,
        window: &Window,
        cx: &mut Context<Self>,
    ) -> AnyElement {
        let palette = *cx.palette();
        let state = &editor.read(cx).state;
        let marks = state.active_marks();
        let words = crate::draft::text::word_count(&state.doc);
        let buttons: [FormatButton; 6] = [
            ("Bold", "B", marks.contains(Marks::BOLD), |s| s.toggle_mark(Marks::BOLD)),
            ("Italic", "I", marks.contains(Marks::ITALIC), |s| s.toggle_mark(Marks::ITALIC)),
            ("Heading", "H", state.is_heading(2), |s| s.toggle_heading(2)),
            ("Bulleted list", "•", state.is_inside(ContainerKind::BulletList), |s| {
                s.toggle_list(ContainerKind::BulletList)
            }),
            ("Numbered list", "1.", state.is_inside(ContainerKind::OrderedList), |s| {
                s.toggle_list(ContainerKind::OrderedList)
            }),
            ("Quote", "”", state.is_inside(ContainerKind::Blockquote), |s| s.toggle_blockquote()),
        ];
        let format_buttons =
            div().flex().gap(r(2.)).children(buttons.into_iter().map(|(label, glyph, pressed, command)| {
                let editor = editor.clone();
                div()
                    .id(SharedString::from(format!("format-{label}")))
                    .min_w(r(30.))
                    .h(r(28.))
                    .px(r(7.))
                    .flex()
                    .items_center()
                    .justify_center()
                    .rounded(r(6.))
                    .cursor_pointer()
                    .text_size(r(13.))
                    .text_color(if pressed { palette.text } else { palette.text_2 })
                    .when(pressed, |this| this.bg(palette.active))
                    .hover(move |s| s.bg(if pressed { palette.active } else { palette.hover }).text_color(palette.text))
                    .map(|this| match label {
                        "Bold" => this.font_weight(FontWeight::BOLD),
                        "Italic" => this.italic(),
                        _ => this,
                    })
                    .tooltip(Tip::text(label).build())
                    .focus_ring()
                    .on_click(cx.listener(move |_, _, window, cx| {
                        editor.update(cx, |editor, cx| {
                            editor.command(cx, command);
                            editor.focus(window, cx);
                        });
                    }))
                    .child(glyph)
            }));
        let reviewing = self.work.status == ReviewStatus::Reviewing;
        let checking = self.work.sources_status == ReviewStatus::Reviewing;
        let busy = self.work.busy();
        let target = self.model_target();
        let model_label = target.as_ref().map(|(_, _, model)| {
            self.models.models.iter().find(|m| &m.id == model).and_then(|m| m.name.clone()).unwrap_or(model.clone())
        });
        let can_review = target.is_some() && !busy;
        let has_sources = self.has_ready_sources();
        let can_check = target.is_some() && has_sources && !busy;
        let check_tip = match &model_label {
            None => "Connect a provider and select a model first".to_owned(),
            Some(_) if !has_sources => "Add sources in the Documents tab first".to_owned(),
            Some(label) => format!("Find the claims your sources back up, with {label}"),
        };
        let check_button = div()
            .id("check-sources")
            .h(r(30.))
            .px(r(12.))
            .flex()
            .items_center()
            .gap(r(6.))
            .rounded_full()
            .border_1()
            .border_color(palette.border)
            .text_color(palette.text)
            .text_size(r(12.))
            .font_weight(FontWeight::MEDIUM)
            .tooltip(Tip::text(check_tip).build())
            .map(
                |this| {
                    if can_check {
                        this.cursor_pointer().hover(move |s| s.bg(palette.hover))
                    } else {
                        this.opacity(0.5)
                    }
                },
            )
            .when(can_check, |this| this.focus_ring().on_click(cx.listener(|this, _, _, cx| this.check_sources(cx))))
            .child(if checking {
                status_glyph(StatusTone::Running, 12., palette.text_2)
            } else {
                icon("cite").size(13.).color(palette.text_2).into_any_element()
            })
            .child(if checking { "Checking…" } else { "Check sources" });
        let review_tip = match &model_label {
            Some(label) => format!("Review with {label}"),
            None => "Connect a provider and select a model first".into(),
        };
        let review_button = div()
            .id("review-draft")
            .h(r(30.))
            .px(r(14.))
            .flex()
            .items_center()
            .gap(r(7.))
            .rounded_full()
            .bg(palette.accent)
            .text_color(palette.accent_ink)
            .text_size(r(12.))
            .font_weight(FontWeight::SEMIBOLD)
            .tooltip(Tip::text(review_tip).build())
            .map(|this| if can_review { this.cursor_pointer() } else { this.opacity(0.5) })
            .when(can_review, |this| this.focus_ring().on_click(cx.listener(|this, _, _, cx| this.review_draft(cx))))
            .when(reviewing, |this| this.child(status_glyph(StatusTone::Running, 12., palette.accent_ink)))
            .child(if reviewing { "Reviewing…" } else { "Review draft" });
        div()
            .flex()
            .flex_wrap()
            .items_center()
            .gap_x(r(12.))
            .gap_y(r(8.))
            .px(r(18.))
            .py(r(8.))
            .border_b_1()
            .border_color(palette.border_soft)
            .child(format_buttons)
            .child(
                div()
                    .text_size(r(11.))
                    .text_color(palette.text_3)
                    .child(format!("{words} {}", if words == 1 { "word" } else { "words" })),
            )
            .child(
                div()
                    .ml_auto()
                    .flex()
                    .items_center()
                    .gap(r(8.))
                    .child(self.render_editor_theme_selector(&palette, cx))
                    .child(self.render_model_selector(busy, &palette, window, cx))
                    .child(check_button)
                    .child(review_button),
            )
            .into_any_element()
    }

    fn render_editor_theme_selector(&self, palette: &Palette, cx: &mut Context<Self>) -> AnyElement {
        let palette = *palette;
        let current = self.editor_theme_choice();
        let current_preview = Palette::for_editor(current, palette);
        let open = self.work.editor_theme_menu;
        let trigger = div()
            .id("editor-theme-selector")
            .relative()
            .when(open, |this| this.child(bounds_probe(self.menu_trigger_bounds.clone())))
            .h(r(30.))
            .px(r(9.))
            .flex()
            .items_center()
            .gap(r(6.))
            .rounded(r(RADIUS_MD))
            .border_1()
            .border_color(palette.border_soft)
            .text_size(r(12.))
            .text_color(palette.text_2)
            .cursor_pointer()
            .hover(move |s| s.bg(palette.hover).text_color(palette.text))
            .when(!open, |this| this.tooltip(Tip::text("Editor colour scheme").build()))
            .focus_ring()
            .on_click(cx.listener(|this, _, _, cx| {
                this.work.close_model_menu();
                this.work.editor_theme_menu = !this.work.editor_theme_menu;
                cx.notify();
            }))
            .child(
                div()
                    .size(r(11.))
                    .rounded_full()
                    .bg(current_preview.bg)
                    .border_1()
                    .border_color(current_preview.border),
            )
            .child(current.short_label())
            .child(icon("chevron-down").size(12.));
        if !open {
            return div().relative().child(trigger).into_any_element();
        }
        let items = crate::theme::EditorThemeChoice::ALL.into_iter().map(|choice| {
            let preview = Palette::for_editor(choice, palette);
            let selected = choice == current;
            menu_item(SharedString::from(format!("editor-theme-opt-{}", choice.short_label())), &palette)
                .when(selected, |this| this.bg(fade(palette.active, 0.8)))
                .focus_ring()
                .on_click(cx.listener(move |this, _, window, cx| {
                    this.work.editor_theme_menu = false;
                    this.set_editor_theme(choice, window, cx);
                }))
                .child(div().size(r(12.)).rounded_full().bg(preview.bg).border_1().border_color(preview.border))
                .child(div().flex_1().child(choice.label()))
                .when(selected, |this| this.child(icon("check").size(14.).color(palette.accent)))
        });
        let panel = menu_panel(&palette, &self.menu_focus)
            .w(r(224.))
            .max_h(r(268.))
            .child(menu_header("Editor theme", &palette))
            .child(menu_scroll_list("editor-theme-scroll").children(items))
            .on_mouse_down_out(cx.listener(|this, event: &gpui_kit::MouseDownEvent, _, cx| {
                if this.menu_trigger_bounds.get().is_some_and(|b| point_in_padded_bounds(event.position, b, 2.0)) {
                    return;
                }
                this.work.editor_theme_menu = false;
                cx.notify();
            }));
        div()
            .relative()
            .child(trigger)
            .child(
                deferred(
                    anchored()
                        .anchor(Anchor::TopRight)
                        .snap_to_window()
                        .offset(gpui_kit::point(px(0.), px(4.)))
                        .child(crate::motion::pop_in("editor-theme-menu-in", panel)),
                )
                .with_priority(10),
            )
            .into_any_element()
    }

    fn render_model_selector(
        &self,
        disabled: bool,
        palette: &Palette,
        window: &Window,
        cx: &mut Context<Self>,
    ) -> AnyElement {
        let palette = *palette;
        let connections = crate::chat_model::chat_connections(&self.models.providers, &self.models.connections);
        let provider_name = |provider_id: &str| {
            self.models
                .providers
                .iter()
                .find(|p| p.id == provider_id)
                .map_or(provider_id.to_owned(), |p| p.name.clone())
        };
        let selected = self.selected_model_id().map(str::to_owned);
        let selected_model = selected.as_ref().and_then(|id| self.models.models.iter().find(|m| &m.id == id));
        let loading = self.model_loading();
        let model_label = selected_model
            .map(|m| m.name.clone().unwrap_or(m.id.clone()))
            .unwrap_or_else(|| if loading { "Loading models...".into() } else { "Select model".into() });
        let no_providers = connections.is_empty();
        let is_open = self.work.model_menu.is_some();
        let trigger =
            div()
                .id("model-selector")
                .relative()
                .when(is_open, |this| this.child(bounds_probe(self.menu_trigger_bounds.clone())))
                .h(r(30.))
                .max_w(r(220.))
                .px(r(10.))
                .flex()
                .items_center()
                .gap(r(6.))
                .rounded(r(RADIUS_MD))
                .border_1()
                .border_color(palette.border_soft)
                .text_size(r(12.))
                .text_color(palette.text_2)
                .map(|this| {
                    if disabled {
                        this.opacity(0.55)
                    } else {
                        this.cursor_pointer().hover(move |s| s.bg(palette.hover))
                    }
                })
                .when(!is_open, |this| {
                    this.tooltip(
                        Tip::text(if no_providers {
                            "Open settings to connect a provider".into()
                        } else {
                            model_label.clone()
                        })
                        .build(),
                    )
                })
                .when(!disabled, |this| {
                    this.focus_ring().on_click(cx.listener(move |this, _, _, cx| {
                        if no_providers {
                            this.open_settings(cx);
                            return;
                        }
                        this.work.editor_theme_menu = false;
                        if this.work.model_menu.is_some() {
                            this.work.close_model_menu();
                        } else {
                            this.work.model_menu = Some(ModelMenuState::new());
                        }
                        cx.notify();
                    }))
                })
                .child(div().min_w_0().truncate().child(if no_providers {
                    "Set up provider".into()
                } else {
                    model_label.clone()
                }))
                .child(icon("chevron-down").size(12.));
        let Some(menu) = self.work.model_menu.as_ref() else {
            return div().relative().child(trigger).into_any_element();
        };

        let open_sub = menu.open_sub;
        let active_level = menu.active_level;
        let root_selected = menu.root_selected;
        let sub_selected = menu.sub_selected;
        let active_conn = self.active_connection_id();
        let groups = crate::providers::group_models(&self.models.models, selected.as_deref());
        let active_provider_idx = connections.iter().position(|c| Some(c.id) == active_conn).unwrap_or(0);
        let active_model_idx =
            groups.shown.iter().position(|m| selected.as_deref() == Some(m.id.as_str())).unwrap_or(0);
        let provider_label =
            self.active_connection().map(|c| provider_name(&c.provider_id)).unwrap_or_else(|| "Select".into());

        let root_row = |id: &'static str,
                        idx: usize,
                        label: &'static str,
                        value: String,
                        sub: ModelSubmenu,
                        init_sub_idx: usize| {
            let is_expanded = open_sub == Some(sub);
            let is_kbd = active_level == 0 && root_selected == idx;
            menu_item(id, &palette)
                .relative()
                .when(is_expanded, |this| this.bg(fade(palette.active, 0.85)))
                .when(is_kbd && !is_expanded, |this| this.bg(palette.hover))
                .focus_ring()
                .child(bounds_probe(self.work.model_trigger_bounds[idx].clone()))
                .on_hover(cx.listener(move |this, hovered: &bool, window, cx| {
                    if !*hovered {
                        return;
                    }
                    let cursor = window.mouse_position();
                    if this.work.model_menu.as_ref().is_some_and(|m| m.open_sub == Some(sub) || m.in_cooldown()) {
                        return;
                    }
                    let prev_pos = this.work.model_menu.as_ref().and_then(|m| m.last_mouse_pos);
                    if this.is_aiming_at_model_sub(cursor, prev_pos) {
                        return;
                    }
                    if let Some(menu) = this.work.model_menu.as_mut() {
                        menu.open_sub = Some(sub);
                        menu.sub_hovered = false;
                        menu.sub_anchor = Some(cursor);
                        menu.opened_at = Some(Instant::now());
                        menu.cooldown_until = None;
                        menu.opened_by_keyboard = false;
                        menu.root_selected = idx;
                        menu.sub_selected = init_sub_idx;
                        menu.active_level = 0;
                    }
                    this.work.model_sub_bounds.set(None);
                    cx.notify();
                }))
                .on_click(cx.listener(move |this, _, _, cx| {
                    if let Some(menu) = this.work.model_menu.as_mut() {
                        menu.open_sub = Some(sub);
                        menu.sub_hovered = false;
                        menu.opened_at = Some(Instant::now());
                        menu.cooldown_until = None;
                        menu.active_level = 1;
                        menu.root_selected = idx;
                        menu.sub_selected = init_sub_idx;
                    }
                    this.work.model_sub_bounds.set(None);
                    this.work.model_sub_scroll.scroll_to_item(init_sub_idx);
                    cx.notify();
                }))
                .child(div().flex_none().child(label))
                .child(
                    div()
                        .flex_1()
                        .min_w_0()
                        .truncate()
                        .text_right()
                        .text_size(r(12.))
                        .text_color(palette.text_3)
                        .child(value),
                )
                .child(
                    div()
                        .flex_none()
                        .text_size(r(12.))
                        .text_color(if is_expanded { palette.text } else { palette.text_3 })
                        .child("▸"),
                )
        };

        let root_panel = menu_panel(&palette, &self.menu_focus)
            .relative()
            .w(r(260.))
            .on_mouse_move(cx.listener(Self::on_work_mouse_move))
            .on_mouse_down_out(cx.listener(|this, event: &gpui_kit::MouseDownEvent, _, cx| {
                if this.work.model_sub_bounds.get().is_some_and(|b| point_in_padded_bounds(event.position, b, 2.0))
                    || this.menu_trigger_bounds.get().is_some_and(|b| point_in_padded_bounds(event.position, b, 2.0))
                {
                    return;
                }
                this.work.close_model_menu();
                cx.notify();
            }))
            .child(bounds_probe(self.work.model_root_bounds.clone()))
            .child(menu_header("Review model", &palette))
            .child(
                menu_scroll_list("model-menu-root-scroll")
                    .child(root_row(
                        "model-menu-provider",
                        0,
                        "Provider",
                        provider_label,
                        ModelSubmenu::Provider,
                        active_provider_idx,
                    ))
                    .child(root_row(
                        "model-menu-model",
                        1,
                        "Model",
                        model_label,
                        ModelSubmenu::Model,
                        active_model_idx,
                    )),
            );

        let submenu_el = open_sub.map(|sub| {
            let scale = window.rem_size() / px(16.);
            let sub_w = 264.0 * scale;
            let overlap = SECTION_SUBMENU_GAP * scale;
            let margin = SECTION_SUBMENU_MARGIN * scale;
            let vp = window.viewport_size();
            let sub_rows_count = match sub {
                ModelSubmenu::Provider => connections.len().max(1),
                ModelSubmenu::Model => groups.shown.len().max(1),
            };
            let sub_h = estimate_submenu_height(sub_rows_count, scale);
            let (root_left, root_right, root_top) = if let Some(b) = self.work.model_root_bounds.get() {
                (f32::from(b.left()), f32::from(b.right()), f32::from(b.top()))
            } else {
                let right = (f32::from(vp.width) - margin).max(margin + 260.0 * scale);
                (right - 260.0 * scale, right, 48.0 * scale)
            };
            let side = sections::choose_submenu_side(
                root_left,
                root_right,
                sub_w,
                overlap,
                f32::from(vp.width),
                margin,
                false,
            );
            let sub_x = match side {
                SubmenuSide::Left => (root_left - sub_w - overlap).max(margin),
                SubmenuSide::Right => (root_right + overlap).min((f32::from(vp.width) - margin - sub_w).max(margin)),
            };
            let sub_y = root_top.clamp(margin, (f32::from(vp.height) - margin - sub_h).max(margin));

            let mut list = menu_scroll_list("model-menu-sub-scroll").track_scroll(&self.work.model_sub_scroll);
            let status =
                |text: String, color| div().px(r(10.)).py(r(8.)).text_size(r(12.5)).text_color(color).child(text);
            match sub {
                ModelSubmenu::Provider => {
                    if connections.is_empty() {
                        list = list.child(status("No providers connected".into(), palette.text_3));
                    }
                    for (idx, connection) in connections.iter().enumerate() {
                        let id = connection.id;
                        let is_active = active_conn == Some(id);
                        let is_kbd = active_level == 1 && sub_selected == idx;
                        list = list.child(
                            div()
                                .id(SharedString::from(format!("model-menu-connection-{id}")))
                                .min_h(r(44.))
                                .py(r(6.))
                                .px(r(10.))
                                .flex()
                                .items_center()
                                .gap(r(10.))
                                .rounded(r(7.))
                                .when(is_active, |this| this.bg(fade(palette.active, 0.8)))
                                .when(is_kbd && !is_active, |this| this.bg(palette.hover))
                                .cursor_pointer()
                                .hover(move |s| s.bg(palette.hover))
                                .focus_ring()
                                .on_click(cx.listener(move |this, _, _, cx| {
                                    this.select_connection(id, cx);
                                    if let Some(menu) = this.work.model_menu.as_mut() {
                                        menu.open_sub = Some(ModelSubmenu::Model);
                                        menu.root_selected = 1;
                                        menu.sub_selected = 0;
                                        menu.sub_hovered = false;
                                        menu.opened_at = Some(Instant::now());
                                        menu.cooldown_until = None;
                                    }
                                    this.work.model_sub_bounds.set(None);
                                    this.work.model_sub_scroll.scroll_to_item(0);
                                    cx.notify();
                                }))
                                .child(
                                    div()
                                        .flex_1()
                                        .min_w_0()
                                        .flex()
                                        .flex_col()
                                        .child(
                                            div()
                                                .text_size(r(13.5))
                                                .font_weight(FontWeight::SEMIBOLD)
                                                .text_color(palette.text)
                                                .child(provider_name(&connection.provider_id)),
                                        )
                                        .child(
                                            div()
                                                .text_size(r(11.5))
                                                .text_color(palette.text_3)
                                                .truncate()
                                                .child(connection.account_label.clone()),
                                        ),
                                )
                                .when(is_active, |this| this.child(icon("check").size(14.).color(palette.accent))),
                        );
                    }
                }
                ModelSubmenu::Model => {
                    if loading {
                        list = list.child(status("Loading models...".into(), palette.text_3));
                    } else if let Some(error) = &self.models.models_error {
                        list = list.child(status(error.clone(), palette.danger));
                    }
                    if !loading && self.models.models_error.is_none() {
                        if self.models.models.is_empty() {
                            list = list.child(status("No models available".into(), palette.text_3));
                        } else if groups.shown.is_empty() {
                            list = list.child(status("No model here can use tools".into(), palette.text_3));
                        }
                    }
                    if !loading {
                        for (idx, model) in groups.shown.iter().copied().enumerate() {
                            let id = model.id.clone();
                            let checked = selected.as_deref() == Some(id.as_str());
                            let is_kbd = active_level == 1 && sub_selected == idx;
                            list = list.child(
                                menu_item(SharedString::from(format!("model-menu-model-{id}")), &palette)
                                    .when(checked, |this| this.bg(fade(palette.active, 0.8)))
                                    .when(is_kbd && !checked, |this| this.bg(palette.hover))
                                    .focus_ring()
                                    .on_click(cx.listener({
                                        let id = id.clone();
                                        move |this, _, _, cx| {
                                            this.select_model(id.clone(), cx);
                                            this.work.close_model_menu();
                                            cx.notify();
                                        }
                                    }))
                                    .child(div().flex_1().min_w_0().truncate().child(model.name.clone().unwrap_or(id)))
                                    .when(checked, |this| this.child(icon("check").size(14.).color(palette.accent))),
                            );
                        }
                        if !groups.folded.is_empty() {
                            let count = groups.folded.len();
                            let text = if count == 1 {
                                "1 model can't use tools".to_owned()
                            } else {
                                format!("{count} models can't use tools")
                            };
                            list = list.child(status(text, palette.text_3).text_size(r(11.5)));
                        }
                    }
                }
            }

            let sub_panel = div()
                .id("model-menu-sub")
                .relative()
                .w(r(264.))
                .max_h(r(SECTION_SUBMENU_MAX_H))
                .rounded(r(10.))
                .border_1()
                .border_color(palette.dialog_border)
                .bg(palette.elevated)
                .shadow_lg()
                .flex()
                .flex_col()
                .overflow_hidden()
                .occlude()
                .on_scroll(|_, _, cx| cx.stop_propagation())
                .on_mouse_move(cx.listener(Self::on_work_mouse_move))
                .on_mouse_down(MouseButton::Left, |_, _, cx| cx.stop_propagation())
                .on_mouse_down_out(cx.listener(|this, event: &gpui_kit::MouseDownEvent, _, cx| {
                    if this.work.model_root_bounds.get().is_some_and(|b| point_in_padded_bounds(event.position, b, 2.0))
                        || this
                            .menu_trigger_bounds
                            .get()
                            .is_some_and(|b| point_in_padded_bounds(event.position, b, 2.0))
                    {
                        return;
                    }
                    this.work.close_model_menu();
                    cx.notify();
                }))
                .child(bounds_probe(self.work.model_sub_bounds.clone()))
                .child(menu_header(if sub == ModelSubmenu::Provider { "Provider" } else { "Model" }, &palette))
                .child(list);

            let slide_from_x = if side == SubmenuSide::Left { 16.0 } else { -16.0 };
            deferred(anchored().position(point(px(sub_x), px(sub_y))).anchor(Anchor::TopLeft).child(
                crate::motion::slide_in(
                    "model-submenu-in",
                    sub_panel,
                    90,
                    crate::motion::EASE_OUT_QUICK,
                    slide_from_x,
                    0.0,
                ),
            ))
            .with_priority(11)
        });

        div()
            .relative()
            .child(trigger)
            .child(
                div().absolute().top(r(34.)).right_0().child(
                    deferred(
                        anchored()
                            .anchor(gpui_kit::Anchor::TopRight)
                            .snap_to_window_with_margin(px(8.))
                            .child(crate::motion::pop_in("model-menu-in", root_panel)),
                    )
                    .with_priority(10),
                ),
            )
            .children(submenu_el)
            .into_any_element()
    }

    fn render_feedback(
        &mut self,
        issues: Vec<ProofreadIssue>,
        palette: &Palette,
        cx: &mut Context<Self>,
    ) -> AnyElement {
        let palette = *palette;
        let work = &self.work;
        let status = work.status;
        let sources_status = work.sources_status;
        let reviewed = status == ReviewStatus::Reviewed || sources_status == ReviewStatus::Reviewed;
        let filter = work.filter;
        let count = |kind: IssueType| issues.iter().filter(|i| i.kind == kind).count();
        let colors = |kind: IssueType| match kind {
            IssueType::Spelling => palette.spelling,
            IssueType::Grammar => palette.grammar,
            IssueType::Claim => palette.claim,
            IssueType::Style => palette.style,
            IssueType::Source => palette.source,
        };

        let chip = |id: String, label: String, number: usize, active: bool, swatch: Option<gpui_kit::Hsla>| {
            div()
                .id(SharedString::from(id))
                .h(r(24.))
                .px(r(9.))
                .flex()
                .items_center()
                .gap(r(5.))
                .rounded_full()
                .border_1()
                .border_color(if active { palette.text_3 } else { palette.border_soft })
                .when(active, |this| this.bg(palette.active))
                .text_size(r(11.))
                .text_color(if active { palette.text } else { palette.text_2 })
                .cursor_pointer()
                .when_some(swatch, |this, color| this.child(div().size(r(8.)).rounded_full().bg(color)))
                .child(label)
                .child(div().text_color(palette.text_3).child(number.to_string()))
        };
        let mut filters = div().flex().flex_wrap().gap(r(6.)).px(r(16.)).pb(r(10.)).child(
            chip("filter-all".into(), "All".into(), issues.len(), filter.is_none(), None).focus_ring().on_click(
                cx.listener(|this, _, _, cx| {
                    this.work.filter = None;
                    cx.notify();
                }),
            ),
        );
        for kind in IssueType::ALL {
            let (_, plural, _) = issue_label(kind);
            filters = filters.child(
                chip(
                    format!("filter-{plural}"),
                    plural.into(),
                    count(kind),
                    filter == Some(kind),
                    Some(colors(kind).ink),
                )
                .focus_ring()
                .on_click(cx.listener(move |this, _, _, cx| {
                    this.work.filter = if this.work.filter == Some(kind) { None } else { Some(kind) };
                    cx.notify();
                })),
            );
        }

        let context_line = |content: AnyElement| {
            div().mx(r(16.)).mb(r(10.)).text_size(r(11.)).line_height(r(16.)).text_color(palette.text_3).child(content)
        };
        let mut context = Vec::new();
        if status == ReviewStatus::Reviewed {
            if let Some((file, truncated)) = &work.essay {
                context.push(
                    context_line(
                        div()
                            .flex()
                            .flex_wrap()
                            .gap(r(3.))
                            .child("Compared with")
                            .child(
                                div()
                                    .font_family(mono_font(cx))
                                    .text_size(r(10.5))
                                    .text_color(palette.text_2)
                                    .child(file.clone()),
                            )
                            .when(*truncated, |this| this.child("(only the first part fit; the rest was not checked)"))
                            .into_any_element(),
                    )
                    .into_any_element(),
                );
                if let Some(topic) = work.topic.as_ref().filter(|t| !t.on_topic) {
                    let explanation = if topic.explanation.is_empty() {
                        "This draft doesn't seem to be about your essay's topic.".to_owned()
                    } else {
                        topic.explanation.clone()
                    };
                    context.push(
                        div()
                            .mx(r(16.))
                            .mb(r(10.))
                            .px(r(10.))
                            .py(r(8.))
                            .rounded(r(RADIUS_MD))
                            .border_1()
                            .border_color(palette.claim.ink)
                            .bg(palette.claim.background)
                            .text_size(r(12.))
                            .line_height(r(17.))
                            .text_color(palette.text_2)
                            .child(
                                div()
                                    .mb(r(2.))
                                    .font_weight(FontWeight::SEMIBOLD)
                                    .text_color(palette.text)
                                    .child("Off topic"),
                            )
                            .child(explanation)
                            .into_any_element(),
                    );
                }
            } else if self.selected_project().is_some_and(|p| p.path.is_some()) {
                context.push(
                    context_line(
                        "No LaTeX essay found in the project folder, so the draft was not compared with one."
                            .into_any_element(),
                    )
                    .into_any_element(),
                );
            }
        }

        if sources_status == ReviewStatus::Reviewed {
            let checked = match work.claims_checked {
                0 => "No claims to check against your sources were found.".to_owned(),
                1 => "Checked 1 claim against your sources.".to_owned(),
                n => format!("Checked {n} claims against your sources."),
            };
            context.push(context_line(checked.into_any_element()).into_any_element());
            if let Some(note) = &work.sources_note {
                context.push(context_line(note.clone().into_any_element()).into_any_element());
            }
        }

        let empty = |content: Vec<AnyElement>| {
            div()
                .flex()
                .flex_col()
                .items_center()
                .gap(r(10.))
                .px(r(8.))
                .py(r(28.))
                .text_size(r(12.))
                .line_height(r(18.))
                .text_color(palette.text_3)
                .text_center()
                .children(content)
                .into_any_element()
        };
        let mut list: Vec<AnyElement> = Vec::new();
        let error_box = |text: String| {
            div()
                .mb(r(8.))
                .px(r(12.))
                .py(r(9.))
                .rounded(r(RADIUS_MD))
                .border_1()
                .border_color(fade(palette.danger, 0.45))
                .bg(fade(palette.danger, 0.1))
                .text_size(r(12.))
                .text_color(palette.danger)
                .child(text)
                .into_any_element()
        };
        if status == ReviewStatus::Error {
            list.push(error_box(work.error.clone().unwrap_or_default()));
        }
        if sources_status == ReviewStatus::Error {
            list.push(error_box(work.sources_error.clone().unwrap_or_default()));
        }
        if status == ReviewStatus::Reviewing || sources_status == ReviewStatus::Reviewing {
            let message = if status == ReviewStatus::Reviewing {
                "Reviewing your draft…"
            } else {
                "Checking your claims against your sources…"
            };
            list.push(empty(vec![status_glyph(StatusTone::Running, 14., palette.text_3), message.into_any_element()]));
        } else if !reviewed && list.is_empty() {
            let legend = IssueType::ALL.into_iter().map(|kind| {
                let c = colors(kind);
                div()
                    .w_full()
                    .flex()
                    .items_start()
                    .gap(r(8.))
                    .text_left()
                    .child(
                        div()
                            .flex_none()
                            .px(r(3.))
                            .bg(c.background)
                            .border_b_2()
                            .border_color(c.ink)
                            .text_color(palette.text)
                            .child(issue_label(kind).0.to_lowercase()),
                    )
                    .child(div().flex_1().min_w_0().child(issue_legend(kind)))
            });
            list.push(empty(vec![
                div()
                    .flex()
                    .flex_wrap()
                    .justify_center()
                    .gap(r(4.))
                    .child("Select")
                    .child(div().font_weight(FontWeight::BOLD).text_color(palette.text_2).child("Review draft"))
                    .child("to proofread your writing, or")
                    .child(div().font_weight(FontWeight::BOLD).text_color(palette.text_2).child("Check sources"))
                    .child("to find the claims your sources back up.")
                    .into_any_element(),
                div().w_full().mt(r(6.)).flex().flex_col().gap(r(8.)).children(legend).into_any_element(),
            ]));
        } else if reviewed && issues.is_empty() {
            list.push(empty(vec!["No open issues. Edit and check again any time.".into_any_element()]));
        }
        let visible: Vec<&ProofreadIssue> = issues.iter().filter(|i| filter.is_none_or(|f| f == i.kind)).collect();
        if reviewed && !issues.is_empty() && visible.is_empty() {
            list.push(empty(vec!["No issues of this type.".into_any_element()]));
        }
        let cards: Vec<AnyElement> =
            visible.into_iter().map(|issue| self.render_issue_card(issue, &palette, colors(issue.kind), cx)).collect();

        div()
            .w(r(320.))
            .flex_none()
            .flex()
            .flex_col()
            .min_h_0()
            .bg(palette.sidebar)
            .child(
                div()
                    .flex()
                    .items_baseline()
                    .justify_between()
                    .px(r(16.))
                    .pt(r(14.))
                    .pb(r(8.))
                    .child(
                        div()
                            .text_size(r(13.))
                            .font_weight(FontWeight::SEMIBOLD)
                            .text_color(palette.text)
                            .child("Feedback"),
                    )
                    .when(reviewed, |this| {
                        this.child(
                            div().text_size(r(11.)).text_color(palette.text_3).child(format!("{} open", issues.len())),
                        )
                    }),
            )
            .child(filters)
            .children(context)
            .child(
                div()
                    .id("feedback-list")
                    .flex_1()
                    .min_h_0()
                    .overflow_y_scroll()
                    .track_scroll(&self.work.feedback_scroll)
                    .px(r(12.))
                    .pt(r(4.))
                    .pb(r(24.))
                    .children(list)
                    .child(div().flex().flex_col().gap(r(8.)).children(cards)),
            )
            .into_any_element()
    }

    fn render_issue_card(
        &self,
        issue: &ProofreadIssue,
        palette: &Palette,
        colors: crate::theme::IssueColors,
        cx: &mut Context<Self>,
    ) -> AnyElement {
        let palette = *palette;
        let active = self.work.active.as_deref() == Some(issue.id.as_str());
        let (label, _, mark) = issue_label(issue.kind);
        let id = issue.id.clone();
        let small_button = |key: &str, text: SharedString, primary: bool| {
            div()
                .id(SharedString::from(format!("{key}-{id}")))
                .h(r(24.))
                .px(r(10.))
                .flex()
                .items_center()
                .rounded(r(6.))
                .text_size(r(11.5))
                .cursor_pointer()
                .map(|this| {
                    if primary {
                        this.bg(palette.accent).text_color(palette.accent_ink).font_weight(FontWeight::SEMIBOLD)
                    } else {
                        this.border_1()
                            .border_color(palette.border)
                            .text_color(palette.text_2)
                            .hover(move |s| s.bg(palette.active).text_color(palette.text))
                    }
                })
                .child(text)
        };
        let suggestion = issue.suggestion.clone();
        let source = issue.source.clone();
        let citing = self.work.citing.as_deref() == Some(id.as_str());
        let source_name = source.as_ref().map(|source| {
            let name = self
                .docs
                .documents
                .iter()
                .find(|d| d.id == source.document_id)
                .map(crate::sources::source_citation)
                .unwrap_or_else(|| source.filename.clone());
            match source.page {
                Some(page) => format!("{name}, page {page}"),
                None => name,
            }
        });
        let card = div()
            .id(SharedString::from(format!("issue-{id}")))
            .relative()
            .pl(r(14.))
            .pr(r(12.))
            .pt(r(11.))
            .pb(r(10.))
            .rounded(r(RADIUS_MD))
            .overflow_hidden()
            .border_1()
            .border_color(if active { palette.border } else { palette.border_soft })
            .bg(if active { palette.hover } else { palette.elevated })
            .cursor_pointer()
            .hover(move |s| s.bg(palette.hover).border_color(palette.border))
            // The issue's colour down the left edge (`border-left: 3px`).
            .child(div().absolute().left_0().top_0().bottom_0().w(r(3.)).bg(colors.ink))
            .on_hover(cx.listener({
                let id = id.clone();
                move |this, hovered: &bool, _, cx| this.hover_issue(hovered.then(|| id.clone()), cx)
            }))
            .focus_ring()
            .on_click(cx.listener({
                let id = id.clone();
                move |this, _, _, cx| this.select_issue(id.clone(), cx)
            }));
        card.child(
            div()
                .flex()
                .items_center()
                .gap(r(5.))
                .text_size(r(10.5))
                .font_weight(FontWeight::BOLD)
                .text_color(colors.ink)
                .child(
                    div()
                        .min_w(r(17.))
                        .h(r(17.))
                        .px(r(3.))
                        .flex()
                        .items_center()
                        .justify_center()
                        .rounded(r(4.))
                        .bg(colors.background)
                        .text_size(r(9.5))
                        .child(mark),
                )
                .child(label.to_uppercase()),
        )
        .child(
            div()
                .mt(r(7.))
                .mb(r(6.))
                .text_size(r(12.5))
                .line_height(r(18.))
                .text_color(palette.text)
                .child(format!("“{}”", truncate(&issue.quote, 160))),
        )
        .when(!issue.explanation.is_empty(), |this| {
            this.child(
                div()
                    .mb(r(6.))
                    .text_size(r(12.))
                    .line_height(r(18.))
                    .text_color(palette.text_2)
                    .child(issue.explanation.clone()),
            )
        })
        .when_some(source.clone().zip(source_name), |this, (source, name)| {
            let heading = match source.verdict {
                Verdict::Supports => "SUPPORTED BY",
                Verdict::Contradicts => "CONTRADICTED BY",
            };
            this.child(
                div()
                    .mb(r(6.))
                    .px(r(8.))
                    .py(r(6.))
                    .rounded(r(6.))
                    .bg(palette.bg)
                    .flex()
                    .flex_col()
                    .gap(r(3.))
                    .text_size(r(12.))
                    .line_height(r(17.))
                    .child(div().text_size(r(10.)).text_color(palette.text_3).child(heading))
                    .child(div().font_weight(FontWeight::SEMIBOLD).text_color(palette.text).child(name))
                    .when(!source.passage.is_empty(), |this| {
                        this.child(div().text_color(palette.text_2).child(truncate(&source.passage, 280)))
                    }),
            )
        })
        .when_some(suggestion.clone(), |this, suggestion| {
            this.child(
                div()
                    .mb(r(6.))
                    .px(r(8.))
                    .py(r(6.))
                    .rounded(r(6.))
                    .bg(palette.bg)
                    .flex()
                    .flex_col()
                    .gap(r(2.))
                    .text_size(r(12.))
                    .line_height(r(17.))
                    .text_color(palette.text)
                    .child(div().text_size(r(10.)).text_color(palette.text_3).child("SUGGESTION"))
                    .child(if suggestion.is_empty() {
                        div().italic().child("Remove this text")
                    } else {
                        div().child(suggestion)
                    }),
            )
        })
        .child(
            div()
                .flex()
                .justify_end()
                .gap(r(6.))
                .when_some(source, |this, source| {
                    let document_id = source.document_id;
                    let page = source.page.and_then(|page| u32::try_from(page).ok());
                    this.child(small_button("open-source", "Open source".into(), false).focus_ring().on_click(
                        cx.listener(move |this, _, window, cx| {
                            cx.stop_propagation();
                            this.open_source(document_id, page, window, cx);
                        }),
                    ))
                    .when_some(
                        source.number.filter(|_| source.verdict == Verdict::Supports),
                        |this, number| {
                            let id = id.clone();
                            let label = if citing {
                                "Citing…".to_owned()
                            } else if self.sidebar.is_latex_project {
                                "Cite".to_owned()
                            } else {
                                format!("Cite as [{number}]")
                            };
                            this.child(
                                small_button("cite", label.into(), true)
                                    .when(citing, |this| this.opacity(0.6))
                                    .focus_ring()
                                    .on_click(cx.listener(move |this, _, _, cx| {
                                        cx.stop_propagation();
                                        this.cite_issue(id.clone(), cx);
                                    })),
                            )
                        },
                    )
                })
                .when_some(suggestion, |this, suggestion| {
                    let id = id.clone();
                    this.child(small_button("apply", "Apply".into(), true).focus_ring().on_click(cx.listener(
                        move |this, _, _, cx| {
                            cx.stop_propagation();
                            let id = id.clone();
                            let suggestion = suggestion.clone();
                            if this.sidebar.is_latex_project {
                                this.with_latex_editor(cx, |editor, cx| {
                                    editor.command(cx, |s| s.apply_suggestion(&id, &suggestion))
                                });
                            } else {
                                this.with_editor(cx, |editor, cx| {
                                    editor.command(cx, |s| s.apply_suggestion(&id, &suggestion))
                                });
                            }
                        },
                    )))
                })
                .child(small_button("dismiss", "Dismiss".into(), false).focus_ring().on_click(cx.listener({
                    let id = id.clone();
                    move |this, _, _, cx| {
                        cx.stop_propagation();
                        let id = id.clone();
                        if this.sidebar.is_latex_project {
                            this.with_latex_editor(cx, |editor, cx| {
                                editor.update_state(cx, |s| s.remove_highlight(&id))
                            });
                        } else {
                            this.with_editor(cx, |editor, cx| editor.update_state(cx, |s| s.remove_highlight(&id)));
                        }
                    }
                }))),
        )
        .into_any_element()
    }
}

const SCROLL_CORNER_TRANSITION_PX: f32 = 32.0;

fn smoothstep01(t: f32) -> f32 {
    let t = t.clamp(0.0, 1.0);
    t * t * (3.0 - 2.0 * t)
}

pub(super) fn scroll_edge_corner_radii(scroll_y: f32, max_y: f32, has_layout: bool) -> (f32, f32) {
    if !has_layout {
        return (RADIUS_CONTROL, 0.0);
    }
    let eps = 0.5;
    let max_y = max_y.max(0.0);
    if max_y <= eps {
        return (RADIUS_CONTROL, RADIUS_CONTROL);
    }
    let scroll_y = scroll_y.clamp(0.0, max_y);
    let span = SCROLL_CORNER_TRANSITION_PX.min(max_y);
    let top_t = 1.0 - (scroll_y / span).clamp(0.0, 1.0);
    let bottom_t = 1.0 - ((max_y - scroll_y) / span).clamp(0.0, 1.0);
    (RADIUS_CONTROL * smoothstep01(top_t), RADIUS_CONTROL * smoothstep01(bottom_t))
}

pub(super) fn scroll_handle_corner_radii(scroll: &ScrollHandle) -> (f32, f32) {
    let has_layout = f32::from(scroll.bounds().size.height) > 0.0;
    let scroll_y = -f32::from(scroll.offset().y);
    let max_y = f32::from(scroll.max_offset().y);
    scroll_edge_corner_radii(scroll_y, max_y, has_layout)
}

pub(super) fn corner_radii_differ(a: (f32, f32), b: (f32, f32)) -> bool {
    (a.0 - b.0).abs() > 0.05 || (a.1 - b.1).abs() > 0.05
}

#[cfg(test)]
mod tests {
    use super::scroll_edge_corner_radii;
    use crate::theme::RADIUS_CONTROL;

    #[test]
    fn scroll_edge_corner_radii_transitions_smoothly() {
        assert_eq!(scroll_edge_corner_radii(0.0, 0.0, false), (RADIUS_CONTROL, 0.0));
        assert_eq!(scroll_edge_corner_radii(0.0, 0.0, true), (RADIUS_CONTROL, RADIUS_CONTROL));
        assert_eq!(scroll_edge_corner_radii(0.0, 0.4, true), (RADIUS_CONTROL, RADIUS_CONTROL));

        assert_eq!(scroll_edge_corner_radii(0.0, 500.0, true), (RADIUS_CONTROL, 0.0));
        let top_vals = [0.0, 8.0, 16.0, 24.0, 32.0].map(|y| scroll_edge_corner_radii(y, 500.0, true));
        assert!((top_vals[2].0 - RADIUS_CONTROL * 0.5).abs() < 1e-4);
        assert!(top_vals.iter().all(|&(_, br)| br == 0.0));
        for pair in top_vals.windows(2) {
            assert!(pair[0].0 > pair[1].0);
        }

        assert_eq!(scroll_edge_corner_radii(32.0, 500.0, true), (0.0, 0.0));
        assert_eq!(scroll_edge_corner_radii(250.0, 500.0, true), (0.0, 0.0));
        assert_eq!(scroll_edge_corner_radii(468.0, 500.0, true), (0.0, 0.0));

        let bottom_vals = [468.0, 476.0, 484.0, 492.0, 500.0].map(|y| scroll_edge_corner_radii(y, 500.0, true));
        assert!((bottom_vals[2].1 - RADIUS_CONTROL * 0.5).abs() < 1e-4);
        assert!(bottom_vals.iter().all(|&(tr, _)| tr == 0.0));
        for pair in bottom_vals.windows(2) {
            assert!(pair[0].1 < pair[1].1);
        }
        assert_eq!(bottom_vals[4], (0.0, RADIUS_CONTROL));

        assert_eq!(scroll_edge_corner_radii(0.0, 16.0, true), (RADIUS_CONTROL, 0.0));
        let short_mid = scroll_edge_corner_radii(8.0, 16.0, true);
        assert!((short_mid.0 - RADIUS_CONTROL * 0.5).abs() < 1e-4);
        assert!((short_mid.1 - RADIUS_CONTROL * 0.5).abs() < 1e-4);
        assert_eq!(scroll_edge_corner_radii(16.0, 16.0, true), (0.0, RADIUS_CONTROL));

        assert_eq!(scroll_edge_corner_radii(-10.0, 500.0, true), (RADIUS_CONTROL, 0.0));
        assert_eq!(scroll_edge_corner_radii(520.0, 500.0, true), (0.0, RADIUS_CONTROL));
    }
}
