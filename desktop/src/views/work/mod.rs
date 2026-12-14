//! The Work tab (`components/work/WorkTab.tsx`, `FeedbackPanel.tsx`): the
//! draft with its formatting toolbar, the model that reviews it, and the
//! review's feedback beside it. The draft saves itself 800 ms after the last
//! edit (`App.tsx`), and right away on leaving the project or closing.

pub mod editor;

use std::time::Duration;

use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    AnyElement, AppContext as _, Context, Entity, FontWeight, InteractiveElement, IntoElement, ParentElement,
    ScrollHandle, SharedString, StatefulInteractiveElement, Styled, Subscription, Task, Window, anchored, deferred,
    div, px,
};
use serde_json::Value;

use crate::api::{IssueType, NewCitation, ProofreadIssue, ProofreadRequest, ProofreadTopic, Verdict};
use crate::app::CowriterApp;
use crate::draft::json;
use crate::draft::{ContainerKind, EditorState, Marks};
use crate::theme::{Palette, PaletteExt, RADIUS_MD, mono_font};
use crate::ui::FocusRing as _;
use crate::ui::{StatusTone, Tip, fade, icon, r, status_glyph};
use crate::views::sidebar::{menu_item, menu_panel};
use editor::{DraftEditor, DraftEvent};

/// A toolbar button: its label, glyph, whether it is on, and its command.
type FormatButton = (&'static str, &'static str, bool, fn(&mut EditorState) -> bool);

const DRAFT_SAVE_DELAY: Duration = Duration::from_millis(800);

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ReviewStatus {
    Idle,
    Reviewing,
    Reviewed,
    Error,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum ModelPane {
    Root,
    Provider,
    Model,
}

pub struct WorkState {
    editor: Option<Entity<DraftEditor>>,
    /// The project the editor shows.
    project: Option<String>,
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
    model_menu: Option<ModelPane>,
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
        self.model_menu.is_some()
    }

    pub fn close_menu(&mut self) {
        self.model_menu = None;
    }

    /// Issues still highlighted in the draft (edits clear stale ones), in draft order.
    fn open_issues(&self, state: &EditorState) -> Vec<ProofreadIssue> {
        state.highlights.iter().filter_map(|h| self.issues.iter().find(|issue| issue.id == h.id)).cloned().collect()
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
        self.with_editor(cx, |editor, cx| editor.update_state(cx, |state| state.active = id));
        if let Some(index) = self.visible_issue_index(cx) {
            self.work.feedback_scroll.scroll_to_item(index);
        }
        cx.notify();
    }

    fn visible_issue_index(&self, cx: &Context<Self>) -> Option<usize> {
        let editor = self.work.editor.as_ref()?.read(cx);
        let active = self.work.active.as_ref()?;
        self.work
            .open_issues(&editor.state)
            .iter()
            .filter(|issue| self.work.filter.is_none_or(|f| f == issue.kind))
            .position(|issue| &issue.id == active)
    }

    /// A card was picked: mark its issue and bring it into view in the draft.
    fn select_issue(&mut self, id: String, cx: &mut Context<Self>) {
        self.focus_issue(Some(id.clone()), cx);
        self.with_editor(cx, |editor, cx| {
            if let Some((from, _)) = editor.state.highlight_range(&id) {
                editor.reveal(from, cx);
            }
        });
    }

    fn hover_issue(&mut self, id: Option<String>, cx: &mut Context<Self>) {
        let shown = id.or_else(|| self.work.active.clone());
        self.with_editor(cx, |editor, cx| {
            if editor.state.active != shown {
                editor.update_state(cx, |state| state.active = shown);
            }
        });
    }

    fn review_draft(&mut self, cx: &mut Context<Self>) {
        let Some((connection_id, provider, model)) = self.model_target() else { return };
        let (Some(editor), Some(project_id)) = (self.work.editor.clone(), self.work.project.clone()) else { return };
        if self.work.busy() {
            return;
        }
        self.work.model_menu = None;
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
        self.work.model_menu = None;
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
                        // The server's number is the one that counts.
                        let (back, mark) = crate::citations::citation_insertion(&issue.quote, citation.number);
                        if this.work.project.as_deref() == Some(project_id.as_str()) {
                            this.with_editor(cx, |editor, cx| {
                                editor.command(cx, |state| state.insert_after_highlight(&id, back, &mark))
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
        let Some(editor) = self.work_editor(window, cx) else { return div().into_any_element() };
        let palette = *cx.palette();
        div()
            .flex_1()
            .min_h_0()
            .flex()
            .child(
                div()
                    .flex_1()
                    .min_w_0()
                    .flex()
                    .flex_col()
                    .child(self.render_draft_toolbar(&editor, cx))
                    .child(editor.clone()),
            )
            .child(self.render_feedback(&editor, &palette, cx))
            .into_any_element()
    }

    fn render_draft_toolbar(&mut self, editor: &Entity<DraftEditor>, cx: &mut Context<Self>) -> AnyElement {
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
                    .child(self.render_model_selector(busy, &palette, cx))
                    .child(check_button)
                    .child(review_button),
            )
            .into_any_element()
    }

    /// `ModelSelector`: the provider and model the review uses (the same choice as the chat's).
    fn render_model_selector(&self, disabled: bool, palette: &Palette, cx: &mut Context<Self>) -> AnyElement {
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
        let pane = self.work.model_menu;
        let trigger = div()
            .id("model-selector")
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
            .map(
                |this| {
                    if disabled {
                        this.opacity(0.55)
                    } else {
                        this.cursor_pointer().hover(move |s| s.bg(palette.hover))
                    }
                },
            )
            // No tooltip while the menu is open: it would sit on top of the menu.
            .when(pane.is_none(), |this| {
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
                    this.work.model_menu = if this.work.model_menu.is_some() { None } else { Some(ModelPane::Root) };
                    cx.notify();
                }))
            })
            .child(div().min_w_0().truncate().child(if no_providers {
                "Set up provider".into()
            } else {
                model_label.clone()
            }))
            .child(icon("chevron-down").size(12.));
        let Some(pane) = pane else { return div().relative().child(trigger).into_any_element() };

        let cell = |id: &'static str, label: &'static str, value: String, next: ModelPane| {
            menu_item(id, &palette)
                .focus_ring()
                .on_click(cx.listener(move |this, _, _, cx| {
                    this.work.model_menu = Some(next);
                    cx.notify();
                }))
                .child(div().flex_none().child(label))
                .child(div().flex_1().min_w_0().truncate().text_right().text_color(palette.text_3).child(value))
                .child(icon("chevron-right").size(14.))
        };
        let mut panel =
            menu_panel(&palette, &self.menu_focus).w(r(280.)).max_h(r(360.)).id("model-menu").overflow_y_scroll();
        match pane {
            ModelPane::Root => {
                let provider =
                    self.active_connection().map(|c| provider_name(&c.provider_id)).unwrap_or_else(|| "Select".into());
                panel = panel
                    .child(cell("model-menu-provider", "Provider", provider, ModelPane::Provider))
                    .child(cell("model-menu-model", "Model", model_label, ModelPane::Model));
            }
            _ => {
                panel = panel.child(
                    menu_item("model-menu-back", &palette)
                        .focus_ring()
                        .on_click(cx.listener(|this, _, _, cx| {
                            this.work.model_menu = Some(ModelPane::Root);
                            cx.notify();
                        }))
                        .child(icon("back").size(14.))
                        .child("Back"),
                );
            }
        }
        if pane == ModelPane::Provider {
            let active = self.active_connection_id();
            for connection in &connections {
                let id = connection.id;
                panel = panel.child(
                    menu_item(SharedString::from(format!("model-menu-connection-{id}")), &palette)
                        .focus_ring()
                        .on_click(cx.listener(move |this, _, _, cx| {
                            this.select_connection(id, cx);
                            this.work.model_menu = Some(ModelPane::Model);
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
                                        .font_weight(FontWeight::SEMIBOLD)
                                        .child(provider_name(&connection.provider_id)),
                                )
                                .child(
                                    div()
                                        .text_size(r(11.))
                                        .text_color(palette.text_3)
                                        .truncate()
                                        .child(connection.account_label.clone()),
                                ),
                        )
                        .when(active == Some(id), |this| this.child(icon("check").size(14.))),
                );
            }
        }
        if pane == ModelPane::Model {
            let status = |text: String, color| div().px(r(10.)).py(r(6.)).text_color(color).child(text);
            if loading {
                panel = panel.child(status("Loading models...".into(), palette.text_3));
            } else if let Some(error) = &self.models.models_error {
                panel = panel.child(status(error.clone(), palette.danger));
            }
            // As in Settings: the review hands the model tools, so models that can't use them are left out
            // (unless one is already selected, so the choice stays visible).
            let groups = crate::providers::group_models(&self.models.models, selected.as_deref());
            if !loading && self.models.models_error.is_none() {
                if self.models.models.is_empty() {
                    panel = panel.child(status("No models available".into(), palette.text_3));
                } else if groups.shown.is_empty() {
                    panel = panel.child(status("No model here can use tools".into(), palette.text_3));
                }
            }
            if !loading {
                for model in groups.shown.iter().copied() {
                    let id = model.id.clone();
                    let checked = selected.as_deref() == Some(id.as_str());
                    panel = panel.child(
                        menu_item(SharedString::from(format!("model-menu-model-{id}")), &palette)
                            .focus_ring()
                            .on_click(cx.listener({
                                let id = id.clone();
                                move |this, _, _, cx| {
                                    this.select_model(id.clone(), cx);
                                    this.work.model_menu = None;
                                    cx.notify();
                                }
                            }))
                            .child(div().flex_1().min_w_0().truncate().child(model.name.clone().unwrap_or(id)))
                            .when(checked, |this| this.child(icon("check").size(14.))),
                    );
                }
                if !groups.folded.is_empty() {
                    let count = groups.folded.len();
                    let text = if count == 1 {
                        "1 model can't use tools".to_owned()
                    } else {
                        format!("{count} models can't use tools")
                    };
                    panel = panel.child(status(text, palette.text_3).text_size(r(11.)));
                }
            }
        }
        let panel = panel.on_mouse_down_out(cx.listener(|this, _, _, cx| {
            this.work.model_menu = None;
            cx.notify();
        }));
        div()
            .relative()
            .child(trigger)
            .child(
                div().absolute().top(r(34.)).right_0().child(deferred(
                    anchored()
                        .anchor(gpui_kit::Anchor::TopRight)
                        .snap_to_window_with_margin(px(8.))
                        .child(crate::motion::pop_in("model-menu-in", panel)),
                )),
            )
            .into_any_element()
    }

    fn render_feedback(
        &mut self,
        editor: &Entity<DraftEditor>,
        palette: &Palette,
        cx: &mut Context<Self>,
    ) -> AnyElement {
        let palette = *palette;
        let work = &self.work;
        let issues = work.open_issues(&editor.read(cx).state);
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
            .border_l_1()
            .border_color(palette.border_soft)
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
                            let label = if citing { "Citing…".to_owned() } else { format!("Cite as [{number}]") };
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
                            this.with_editor(cx, |editor, cx| {
                                editor.command(cx, |s| s.apply_suggestion(&id, &suggestion))
                            });
                        },
                    )))
                })
                .child(small_button("dismiss", "Dismiss".into(), false).focus_ring().on_click(cx.listener({
                    let id = id.clone();
                    move |this, _, _, cx| {
                        cx.stop_propagation();
                        let id = id.clone();
                        this.with_editor(cx, |editor, cx| editor.update_state(cx, |s| s.remove_highlight(&id)));
                    }
                }))),
        )
        .into_any_element()
    }
}
