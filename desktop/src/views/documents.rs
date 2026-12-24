//! The Documents tab (`components/documents/*`, `hooks/useDocuments.ts`,
//! `hooks/useDocumentEmbedding.ts`): the project's sources with their reading
//! status, uploads by the file picker or drag and drop, deleting with undo,
//! the open source's pages, search and details, and the search-by-meaning
//! setting. The list is loaded for the open project whatever the tab, so the
//! sidebar and chat's source cards can use it.

use std::collections::{HashMap, HashSet};
use std::path::PathBuf;
use std::time::{Duration, Instant};

use gpui_kit::AnimationExt as _;
use gpui_kit::component::Sizable as _;
use gpui_kit::component::input::{Input, InputEvent, InputState, Textarea, TextareaState};
use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    AnyElement, AppContext as _, Context, ElementId, Entity, ExternalPaths, Focusable as _, FontWeight,
    InteractiveElement, IntoElement, ParentElement, PathPromptOptions, ScrollHandle, StatefulInteractiveElement,
    Styled, Subscription, Task, Window, anchored, deferred, div, px,
};

use crate::api::{
    ApiError, DetailsSource, DocumentDetailsInput, DocumentEmbeddingStatus, DocumentIndexStatus, DocumentPage,
    DocumentSearchHit, EmbeddingState, ProjectDocument, ProviderModel,
};
use crate::app::CowriterApp;
use crate::sources::{self, SortKey, StatusFilter};
use crate::theme::{Palette, PaletteExt, RADIUS_CARD};
use crate::ui::FocusRing as _;
use crate::ui::{StatusTone, Tip, fade, icon, r, status_glyph};
use crate::views::controls::{callout, dropdown_button, labelled, link_button};
use crate::views::markdown::{MarkdownStyle, render_markdown};
use crate::views::project_views::{ProjectView, TabStatus, TabTone};
use crate::views::settings::{ButtonKind, button};
use crate::views::sidebar::{menu_bounds_probe, menu_header, menu_item, menu_panel, menu_scroll_list, point_in_bounds};

/// How often the list is refreshed while documents are being read.
const INDEX_POLL: Duration = Duration::from_secs(2);
/// How long a deletion can be undone before it is sent.
const UNDO_DELETE: Duration = Duration::from_secs(8);
/// How long a page reached from a card or a search hit stays marked.
const MARK_PAGE: Duration = Duration::from_millis(2400);

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum UploadState {
    Uploading,
    Done,
    Duplicate,
    Failed,
}

/// One file's outcome in the current upload batch.
struct UploadStatus {
    key: u64,
    filename: String,
    state: UploadState,
    message: Option<String>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum PreviewTab {
    Pages,
    Search,
    Details,
}

/// What the Details form started from, to tell edits apart.
#[derive(Clone, Debug, PartialEq)]
struct DetailsForm {
    document_id: i64,
    title: String,
    authors: String,
    year: String,
    language: String,
}

impl DetailsForm {
    fn of(document: &ProjectDocument) -> Self {
        Self {
            document_id: document.id,
            title: document.title.clone().unwrap_or_default(),
            authors: document.authors.join("\n"),
            year: document.year.map(|y| y.to_string()).unwrap_or_default(),
            language: document.language.clone().unwrap_or_default(),
        }
    }
}

/// Which dropdown is open.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Menu {
    Sort,
    Language,
    EmbeddingConnection,
    EmbeddingModel,
}

pub struct DocumentsState {
    project_id: Option<String>,
    pub documents: Vec<ProjectDocument>,
    loading: bool,
    error: Option<String>,
    _load: Option<Task<()>>,
    _poll: Option<Task<()>>,
    uploads: Vec<UploadStatus>,
    active_batches: usize,
    next_upload: u64,
    /// The deletion that can still be undone.
    removing: Option<ProjectDocument>,
    _remove_timer: Option<Task<()>>,
    pending_ids: HashSet<i64>,
    /// Pages read when each document was first seen reading, for seconds per page.
    seen: HashMap<i64, (Instant, i64)>,
    rates: HashMap<i64, f64>,

    sort: SortKey,
    menu: Option<Menu>,
    pub filter: Entity<InputState>,
    status_filter: StatusFilter,
    selected: Option<i64>,

    // The open source
    tab: PreviewTab,
    confirming_delete: bool,
    open_error: Option<String>,
    reread_flattened: bool,
    pages: Option<(i64, Result<Vec<DocumentPage>, String>)>,
    _pages_task: Option<Task<()>>,
    pages_scroll: ScrollHandle,
    /// A page to scroll to once the pages are laid out.
    jump: Option<i64>,
    marked: Option<(i64, Instant)>,
    _mark_timer: Option<Task<()>>,
    page_input: Entity<InputState>,
    search_input: Entity<InputState>,
    hits: Option<(String, Vec<DocumentSearchHit>)>,
    searching: bool,
    search_error: Option<String>,
    _search_task: Option<Task<()>>,
    title_input: Entity<TextareaState>,
    authors_input: Entity<TextareaState>,
    year_input: Entity<InputState>,
    language: String,
    form: Option<DetailsForm>,
    saved: bool,
    year_error: Option<String>,

    // Search by meaning
    embedding: Option<DocumentEmbeddingStatus>,
    embedding_error: Option<String>,
    embedding_saving: bool,
    _embedding_task: Option<Task<()>>,
    embedding_open: bool,
    embedding_connection: Option<i64>,
    embedding_model: String,
    embedding_models: Option<Result<Vec<ProviderModel>, String>>,
    _models_task: Option<Task<()>>,
    confirming_cloud: bool,
    /// The document statuses the passage count was loaded for.
    embedding_version: String,

    _subscriptions: Vec<Subscription>,
}

impl DocumentsState {
    pub fn new(window: &mut Window, cx: &mut Context<CowriterApp>) -> Self {
        let filter = cx.new(|cx| InputState::new(window, cx).placeholder("Filter by author, title or file"));
        let page_input = cx.new(|cx| InputState::new(window, cx));
        let search_input = cx.new(|cx| InputState::new(window, cx).placeholder("Words, numbers or a “quoted phrase”"));
        let title_input = cx.new(|cx| TextareaState::new(window, cx).auto_grow(2, 4));
        let authors_input = cx.new(|cx| TextareaState::new(window, cx).auto_grow(2, 8));
        let year_input = cx.new(|cx| InputState::new(window, cx));

        let subscriptions = vec![
            cx.subscribe_in(&filter, window, |_, _, event: &InputEvent, _, cx| {
                if matches!(event, InputEvent::Change) {
                    cx.notify();
                }
            }),
            cx.subscribe_in(&page_input, window, |this, _, event: &InputEvent, _, cx| {
                if matches!(event, InputEvent::PressEnter { .. }) {
                    this.jump_to_typed_page(cx);
                }
            }),
            cx.subscribe_in(&search_input, window, |this, _, event: &InputEvent, _, cx| match event {
                InputEvent::PressEnter { .. } => this.search_document(cx),
                InputEvent::Change => cx.notify(),
                _ => {}
            }),
            cx.subscribe_in(&title_input, window, details_edited::<TextareaState>),
            cx.subscribe_in(&authors_input, window, details_edited::<TextareaState>),
            cx.subscribe_in(&year_input, window, details_edited::<InputState>),
        ];
        Self {
            project_id: None,
            documents: Vec::new(),
            loading: false,
            error: None,
            _load: None,
            _poll: None,
            uploads: Vec::new(),
            active_batches: 0,
            next_upload: 0,
            removing: None,
            _remove_timer: None,
            pending_ids: HashSet::new(),
            seen: HashMap::new(),
            rates: HashMap::new(),
            sort: SortKey::Added,
            menu: None,
            filter,
            status_filter: StatusFilter::All,
            selected: None,
            tab: PreviewTab::Pages,
            confirming_delete: false,
            open_error: None,
            reread_flattened: false,
            pages: None,
            _pages_task: None,
            pages_scroll: ScrollHandle::new(),
            jump: None,
            marked: None,
            _mark_timer: None,
            page_input,
            search_input,
            hits: None,
            searching: false,
            search_error: None,
            _search_task: None,
            title_input,
            authors_input,
            year_input,
            language: String::new(),
            form: None,
            saved: false,
            year_error: None,
            embedding: None,
            embedding_error: None,
            embedding_saving: false,
            _embedding_task: None,
            embedding_open: false,
            embedding_connection: None,
            embedding_model: String::new(),
            embedding_models: None,
            _models_task: None,
            confirming_cloud: false,
            embedding_version: String::new(),
            _subscriptions: subscriptions,
        }
    }

    /// The project's documents as shown: a deletion waiting for undo is hidden.
    pub fn visible(&self) -> Vec<ProjectDocument> {
        match &self.removing {
            Some(removing) => self.documents.iter().filter(|d| d.id != removing.id).cloned().collect(),
            None => self.documents.clone(),
        }
    }

    /// The project's document for a chat card: by id when the tool result has one, else by filename.
    pub fn find(&self, document_id: Option<i64>, filename: &str) -> Option<&ProjectDocument> {
        let hidden = self.removing.as_ref().map(|d| d.id);
        let shown = || self.documents.iter().filter(move |d| Some(d.id) != hidden);
        document_id.and_then(|id| shown().find(|d| d.id == id)).or_else(|| shown().find(|d| d.filename == filename))
    }

    /// Whether chat can search these sources by meaning (an embedding model is set).
    pub fn has_semantic_search(&self) -> bool {
        self.embedding.as_ref().is_some_and(|status| status.model.is_some())
    }

    pub fn project_id(&self) -> Option<&str> {
        self.project_id.as_deref()
    }

    fn selected_document(&self) -> Option<ProjectDocument> {
        let id = self.selected?;
        self.visible().into_iter().find(|d| d.id == id)
    }

    /// Updates seconds per page for each document being read.
    fn measure_rates(&mut self) {
        let now = Instant::now();
        let mut rates = HashMap::new();
        for document in &self.documents {
            if document.index_status != DocumentIndexStatus::Extracting {
                self.seen.remove(&document.id);
                continue;
            }
            match self.seen.get(&document.id) {
                Some((at, pages)) if document.pages_done >= *pages => {
                    let read = document.pages_done - pages;
                    if read >= 2 {
                        rates.insert(document.id, now.duration_since(*at).as_secs_f64() / read as f64);
                    }
                }
                _ => {
                    self.seen.insert(document.id, (now, document.pages_done));
                }
            }
        }
        self.rates = rates;
    }

    fn documents_version(&self) -> String {
        self.documents.iter().map(|d| format!("{}:{:?}", d.id, d.index_status)).collect::<Vec<_>>().join(",")
    }
}

/// An edit to the Details form: "Saved." no longer applies.
fn details_edited<T>(
    this: &mut CowriterApp,
    _: &Entity<T>,
    event: &InputEvent,
    _: &mut Window,
    cx: &mut Context<CowriterApp>,
) {
    if matches!(event, InputEvent::Change) {
        this.docs.saved = false;
        cx.notify();
    }
}

fn error_text(error: &ApiError, fallback: &str) -> String {
    let text = error.to_string();
    if text.is_empty() { fallback.to_owned() } else { text }
}

impl CowriterApp {
    /// The Documents tab's live status in the sidebar: sources being read, else failures.
    pub fn documents_tab_status(&self) -> Option<TabStatus> {
        let docs = self.docs.visible();
        let reading = docs.iter().filter(|d| sources::is_indexing(d)).count()
            + self.docs.uploads.iter().filter(|u| u.state == UploadState::Uploading).count();
        let failed = docs.iter().filter(|d| d.index_status == DocumentIndexStatus::Failed).count();
        if reading > 0 {
            Some(TabStatus { tone: TabTone::Running, count: Some(reading), label: format!("{reading} reading") })
        } else if failed > 0 {
            let label =
                if failed == 1 { "1 couldn't be read".to_owned() } else { format!("{failed} couldn't be read") };
            Some(TabStatus { tone: TabTone::Failed, count: Some(failed), label })
        } else {
            None
        }
    }

    /// Loads the open project's documents (on opening a project).
    pub fn load_documents(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        // A deletion waiting for undo is sent rather than dropped.
        self.flush_remove(cx);
        let project_id = self.selected.clone();
        let docs = &mut self.docs;
        docs.project_id = project_id.clone();
        docs.documents.clear();
        docs.error = None;
        docs.uploads.clear();
        docs.active_batches = 0;
        docs.selected = None;
        docs.status_filter = StatusFilter::All;
        docs.menu = None;
        docs.embedding = None;
        docs.embedding_error = None;
        docs.embedding_open = false;
        docs.embedding_version.clear();
        docs._poll = None;
        docs.filter.update(cx, |s, cx| s.set_value("", window, cx));
        let Some(project_id) = project_id else { return };
        docs.loading = true;
        self.fetch_documents(project_id.clone(), true, cx);
        self.load_embedding(cx);
    }

    fn fetch_documents(&mut self, project_id: String, report: bool, cx: &mut Context<Self>) {
        let client = self.client.clone();
        let id = project_id.clone();
        let task = cx.background_spawn(async move { client.list_documents(&id) });
        let slot = cx.spawn(async move |this, cx| {
            let result = task.await;
            this.update(cx, |this, cx| {
                if this.docs.project_id.as_deref() != Some(project_id.as_str()) {
                    return;
                }
                this.docs.loading = false;
                match result {
                    Ok(documents) => {
                        this.docs.documents = documents;
                        if report {
                            this.docs.error = None;
                        }
                        this.documents_changed(cx);
                    }
                    // A missed refresh is retried on the next tick.
                    Err(error) if report => this.docs.error = Some(error_text(&error, "Could not load documents.")),
                    Err(_) => {}
                }
                cx.notify();
            })
            .ok();
        });
        if report {
            self.docs._load = Some(slot);
        } else {
            slot.detach();
        }
    }

    /// After the list changed: rates, polling, the passage count, and filters that no longer apply.
    fn documents_changed(&mut self, cx: &mut Context<Self>) {
        self.docs.measure_rates();
        let visible = self.docs.visible();
        if self.docs.status_filter != StatusFilter::All
            && !visible.iter().any(|d| sources::in_filter(d, self.docs.status_filter))
        {
            self.docs.status_filter = StatusFilter::All;
        }
        if self.docs.selected.is_some_and(|id| !visible.iter().any(|d| d.id == id)) {
            self.docs.selected = None;
        }
        let indexing = self.docs.documents.iter().any(sources::is_indexing);
        if indexing && self.docs._poll.is_none() {
            let project_id = self.docs.project_id.clone();
            self.docs._poll = Some(cx.spawn(async move |this, cx| {
                loop {
                    cx.background_executor().timer(INDEX_POLL).await;
                    let keep = this
                        .update(cx, |this, cx| {
                            if this.docs.project_id != project_id
                                || !this.docs.documents.iter().any(sources::is_indexing)
                            {
                                return false;
                            }
                            if let Some(id) = project_id.clone() {
                                this.fetch_documents(id, false, cx);
                            }
                            true
                        })
                        .unwrap_or(false);
                    if !keep {
                        break;
                    }
                }
            }));
        } else if !indexing {
            self.docs._poll = None;
        }
        // Read pages may have changed, and so has the count of passages to embed.
        let version = self.docs.documents_version();
        if version != self.docs.embedding_version {
            let first = self.docs.embedding_version.is_empty();
            self.docs.embedding_version = version;
            if !first {
                self.load_embedding(cx);
            }
            if let Some(selected) = self.docs.selected
                && self.docs.pages.as_ref().is_some_and(|(id, _)| *id == selected)
            {
                // A source read again gets its pages again.
                self.docs.pages = None;
            }
        }
    }

    pub fn add_sources(&mut self, cx: &mut Context<Self>) {
        if self.docs.project_id.is_none() {
            return;
        }
        let paths = cx.prompt_for_paths(PathPromptOptions {
            files: true,
            directories: false,
            multiple: true,
            prompt: Some("Add sources".into()),
        });
        cx.spawn(async move |this, cx| {
            let Ok(Ok(Some(paths))) = paths.await else { return };
            this.update(cx, |this, cx| this.upload_paths(paths, cx)).ok();
        })
        .detach();
    }

    fn upload_paths(&mut self, paths: Vec<PathBuf>, cx: &mut Context<Self>) {
        let Some(project_id) = self.docs.project_id.clone() else { return };
        let paths: Vec<PathBuf> = paths.into_iter().filter(|p| p.is_file()).collect();
        if paths.is_empty() {
            return;
        }
        // Finished rows of an earlier batch make way; ones still uploading stay.
        self.docs.uploads.retain(|u| u.state == UploadState::Uploading);
        let mut batch = Vec::new();
        for path in paths {
            self.docs.next_upload += 1;
            let filename = path.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
            batch.push((self.docs.next_upload, filename.clone(), path));
            self.docs.uploads.push(UploadStatus {
                key: self.docs.next_upload,
                filename,
                state: UploadState::Uploading,
                message: None,
            });
        }
        self.docs.active_batches += 1;
        cx.notify();
        let client = self.client.clone();
        cx.spawn(async move |this, cx| {
            // One at a time keeps memory flat and the server's duplicate check deterministic.
            for (key, filename, path) in batch {
                let client = client.clone();
                let id = project_id.clone();
                let name = filename.clone();
                let outcome = cx
                    .background_spawn(async move {
                        if !sources::has_accepted_extension(&name) {
                            return Err((
                                UploadState::Failed,
                                "Only PDF, Word (.docx), LaTeX, Markdown and plain text files can be read.".to_owned(),
                            ));
                        }
                        let size = std::fs::metadata(&path).map(|m| m.len()).unwrap_or(0);
                        if size > sources::MAX_UPLOAD_MEGABYTES * 1024 * 1024 {
                            return Err((
                                UploadState::Failed,
                                format!("Larger than {} MB.", sources::MAX_UPLOAD_MEGABYTES),
                            ));
                        }
                        let bytes = std::fs::read(&path)
                            .map_err(|e| (UploadState::Failed, format!("Could not read the file: {e}")))?;
                        client.upload_document(&id, &name, &bytes).map_err(|error| match error {
                            ApiError::Duplicate { existing, .. } => (
                                UploadState::Duplicate,
                                match existing {
                                    Some(existing) if existing.filename != name => {
                                        format!("Already uploaded as {}.", existing.filename)
                                    }
                                    _ => "Already uploaded.".to_owned(),
                                },
                            ),
                            other => (UploadState::Failed, error_text(&other, "Upload failed.")),
                        })
                    })
                    .await;
                let current = this
                    .update(cx, |this, cx| {
                        if this.docs.project_id.as_deref() != Some(project_id.as_str()) {
                            return false;
                        }
                        let upload = this.docs.uploads.iter_mut().find(|u| u.key == key);
                        match outcome {
                            Ok(document) => {
                                this.docs.documents.retain(|d| d.id != document.id);
                                this.docs.documents.push(document);
                                if let Some(upload) = upload {
                                    upload.state = UploadState::Done;
                                }
                                this.documents_changed(cx);
                            }
                            Err((state, message)) => {
                                if let Some(upload) = upload {
                                    upload.state = state;
                                    upload.message = Some(message);
                                }
                            }
                        }
                        cx.notify();
                        true
                    })
                    .unwrap_or(false);
                if !current {
                    return;
                }
            }
            this.update(cx, |this, cx| {
                if this.docs.project_id.as_deref() == Some(project_id.as_str()) {
                    this.docs.active_batches = this.docs.active_batches.saturating_sub(1);
                    cx.notify();
                }
            })
            .ok();
        })
        .detach();
    }

    /// Hides the document now and deletes it after `UNDO_DELETE` unless undone.
    fn remove_document(&mut self, document: ProjectDocument, cx: &mut Context<Self>) {
        // A second delete sends the first one straight away; only the latest can be undone.
        self.flush_remove(cx);
        self.docs.selected = None;
        self.docs.removing = Some(document);
        self.docs._remove_timer = Some(cx.spawn(async move |this, cx| {
            cx.background_executor().timer(UNDO_DELETE).await;
            this.update(cx, |this, cx| this.flush_remove(cx)).ok();
        }));
        cx.notify();
    }

    fn undo_remove(&mut self, cx: &mut Context<Self>) {
        self.docs._remove_timer = None;
        self.docs.removing = None;
        cx.notify();
    }

    /// Sends the deletion waiting for undo.
    fn flush_remove(&mut self, cx: &mut Context<Self>) {
        self.docs._remove_timer = None;
        let Some(document) = self.docs.removing.take() else { return };
        let Some(project_id) = self.docs.project_id.clone() else { return };
        self.docs.documents.retain(|d| d.id != document.id);
        let client = self.client.clone();
        let id = project_id.clone();
        let document_id = document.id;
        let task = cx.background_spawn(async move { client.delete_document(&id, document_id) });
        cx.spawn(async move |this, cx| {
            let result = task.await;
            this.update(cx, |this, cx| {
                if this.docs.project_id.as_deref() != Some(project_id.as_str()) {
                    return;
                }
                match result {
                    Ok(()) => this.docs.error = None,
                    Err(error) => {
                        // Put it back so the list doesn't hide a file that still exists.
                        if !this.docs.documents.iter().any(|d| d.id == document.id) {
                            this.docs.documents.push(document);
                        }
                        this.docs.error = Some(error_text(&error, "Could not delete the document."));
                    }
                }
                this.documents_changed(cx);
                cx.notify();
            })
            .ok();
        })
        .detach();
        cx.notify();
    }

    fn replace_document(&mut self, updated: ProjectDocument, cx: &mut Context<Self>) {
        if let Some(slot) = self.docs.documents.iter_mut().find(|d| d.id == updated.id) {
            *slot = updated;
        }
        self.documents_changed(cx);
    }

    fn reindex_document(&mut self, document: &ProjectDocument, cx: &mut Context<Self>) {
        let Some(project_id) = self.docs.project_id.clone() else { return };
        if sources::is_flattened(document) {
            self.docs.reread_flattened = true;
        }
        self.docs.pending_ids.insert(document.id);
        let client = self.client.clone();
        let document_id = document.id;
        let task = cx.background_spawn(async move { client.reindex_document(&project_id, document_id) });
        cx.spawn(async move |this, cx| {
            let result = task.await;
            this.update(cx, |this, cx| {
                this.docs.pending_ids.remove(&document_id);
                match result {
                    Ok(updated) => {
                        this.docs.error = None;
                        this.replace_document(updated, cx);
                    }
                    Err(error) => this.docs.error = Some(error_text(&error, "Could not restart indexing.")),
                }
                cx.notify();
            })
            .ok();
        })
        .detach();
        cx.notify();
    }

    fn open_original(&mut self, document_id: i64, cx: &mut Context<Self>) {
        let Some(project_id) = self.docs.project_id.clone() else { return };
        self.docs.open_error = None;
        let client = self.client.clone();
        let task = cx.background_spawn(async move { client.open_document(&project_id, document_id) });
        cx.spawn(async move |this, cx| {
            if let Err(error) = task.await {
                this.update(cx, |this, cx| {
                    this.docs.open_error = Some(error_text(&error, "Could not open the file."));
                    cx.notify();
                })
                .ok();
            }
        })
        .detach();
    }

    /// Opens a source, e.g. from a chat card: the Documents tab at that page.
    pub fn open_source(&mut self, document_id: i64, page: Option<u32>, window: &mut Window, cx: &mut Context<Self>) {
        self.docs.filter.update(cx, |s, cx| s.set_value("", window, cx));
        self.docs.status_filter = StatusFilter::All;
        self.select_source(Some(document_id), cx);
        if let Some(page) = page {
            self.docs.jump = Some(i64::from(page));
        }
        self.select_view(ProjectView::Documents, cx);
    }

    fn select_source(&mut self, document_id: Option<i64>, cx: &mut Context<Self>) {
        if self.docs.selected != document_id {
            self.docs.confirming_delete = false;
            self.docs.open_error = None;
            self.docs.reread_flattened = false;
            self.docs.hits = None;
            self.docs.search_error = None;
            self.docs.year_error = None;
            self.docs.saved = false;
            self.docs.jump = None;
        }
        self.docs.selected = document_id;
        let ready = document_id
            .and_then(|id| self.docs.documents.iter().find(|d| d.id == id))
            .is_some_and(|d| d.index_status == DocumentIndexStatus::Ready);
        // Until it is read there are no pages to show or search.
        self.docs.tab = if ready { PreviewTab::Pages } else { PreviewTab::Details };
        cx.notify();
    }

    pub fn close_source(&mut self, cx: &mut Context<Self>) -> bool {
        if self.docs.selected.is_none() || self.active_view != ProjectView::Documents {
            return false;
        }
        self.select_source(None, cx);
        true
    }

    fn load_pages(&mut self, document_id: i64, cx: &mut Context<Self>) {
        let Some(project_id) = self.docs.project_id.clone() else { return };
        let client = self.client.clone();
        let task = cx.background_spawn(async move { client.document_pages(&project_id, document_id) });
        self.docs._pages_task = Some(cx.spawn(async move |this, cx| {
            let result = task.await.map_err(|e| error_text(&e, "Could not load the pages."));
            this.update(cx, |this, cx| {
                this.docs.pages = Some((document_id, result));
                cx.notify();
            })
            .ok();
        }));
    }

    fn go_to_page(&mut self, page: i64, cx: &mut Context<Self>) {
        let count = match &self.docs.pages {
            Some((_, Ok(pages))) => pages.len() as i64,
            _ => return,
        };
        let page = page.clamp(1, count.max(1));
        self.docs.pages_scroll.scroll_to_top_of_item((page - 1) as usize);
        self.docs.marked = Some((page, Instant::now()));
        self.docs._mark_timer = Some(cx.spawn(async move |this, cx| {
            cx.background_executor().timer(MARK_PAGE).await;
            this.update(cx, |this, cx| {
                this.docs.marked = None;
                cx.notify();
            })
            .ok();
        }));
        cx.notify();
    }

    fn jump_to_typed_page(&mut self, cx: &mut Context<Self>) {
        let typed = self.docs.page_input.read(cx).value().trim().parse::<i64>().unwrap_or(1);
        self.go_to_page(typed, cx);
    }

    fn search_document(&mut self, cx: &mut Context<Self>) {
        let query = self.docs.search_input.read(cx).value().trim().to_owned();
        let (Some(project_id), Some(document_id)) = (self.docs.project_id.clone(), self.docs.selected) else {
            return;
        };
        if query.is_empty() {
            return;
        }
        self.docs.searching = true;
        self.docs.search_error = None;
        let client = self.client.clone();
        let text = query.clone();
        let task = cx.background_spawn(async move { client.search_document(&project_id, document_id, &text) });
        self.docs._search_task = Some(cx.spawn(async move |this, cx| {
            let result = task.await;
            this.update(cx, |this, cx| {
                this.docs.searching = false;
                match result {
                    Ok(hits) => this.docs.hits = Some((query, hits)),
                    Err(error) => this.docs.search_error = Some(error_text(&error, "The search failed.")),
                }
                cx.notify();
            })
            .ok();
        }));
        cx.notify();
    }

    /// Puts the document's details in the form when another document opens or its details change.
    fn sync_details_form(&mut self, document: &ProjectDocument, window: &mut Window, cx: &mut Context<Self>) {
        let initial = DetailsForm::of(document);
        if self.docs.form.as_ref() == Some(&initial) {
            return;
        }
        let docs = &mut self.docs;
        docs.title_input.update(cx, |s, cx| s.set_value(initial.title.clone(), window, cx));
        docs.authors_input.update(cx, |s, cx| s.set_value(initial.authors.clone(), window, cx));
        docs.year_input.update(cx, |s, cx| s.set_value(initial.year.clone(), window, cx));
        docs.language = initial.language.clone();
        docs.form = Some(initial);
    }

    fn details_changed(&self, cx: &Context<Self>) -> bool {
        let Some(form) = &self.docs.form else { return false };
        self.docs.title_input.read(cx).value().as_ref() != form.title
            || self.docs.authors_input.read(cx).value().as_ref() != form.authors
            || self.docs.year_input.read(cx).value().as_ref() != form.year
            || self.docs.language != form.language
    }

    fn reset_details(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        self.docs.form = None;
        self.docs.year_error = None;
        if let Some(document) = self.docs.selected_document() {
            self.sync_details_form(&document, window, cx);
        }
        cx.notify();
    }

    fn save_details(&mut self, cx: &mut Context<Self>) {
        let (Some(project_id), Some(document_id)) = (self.docs.project_id.clone(), self.docs.selected) else {
            return;
        };
        let this_year = i64::from(jiff::Timestamp::now().to_zoned_datetime(jiff::tz::TimeZone::system()).year());
        let year = match sources::parse_year(&self.docs.year_input.read(cx).value(), this_year) {
            Ok(year) => year,
            Err(message) => {
                self.docs.year_error = Some(message.into());
                cx.notify();
                return;
            }
        };
        self.docs.year_error = None;
        let title = self.docs.title_input.read(cx).value().trim().to_owned();
        let authors = self
            .docs
            .authors_input
            .read(cx)
            .value()
            .lines()
            .map(str::trim)
            .filter(|a| !a.is_empty())
            .map(str::to_owned)
            .collect();
        let language = self.docs.language.clone();
        let details = DocumentDetailsInput {
            title: Some(title),
            authors: Some(authors),
            year: Some(year),
            language: Some((!language.is_empty()).then_some(language)),
        };
        self.docs.pending_ids.insert(document_id);
        let client = self.client.clone();
        let task =
            cx.background_spawn(async move { client.update_document_details(&project_id, document_id, &details) });
        cx.spawn(async move |this, cx| {
            let result = task.await;
            this.update(cx, |this, cx| {
                this.docs.pending_ids.remove(&document_id);
                match result {
                    Ok(updated) => {
                        this.docs.error = None;
                        this.docs.saved = true;
                        this.docs.form = None;
                        this.replace_document(updated, cx);
                    }
                    Err(error) => this.docs.error = Some(error_text(&error, "Could not save the details.")),
                }
                cx.notify();
            })
            .ok();
        })
        .detach();
        cx.notify();
    }

    // Search by meaning

    fn load_embedding(&mut self, cx: &mut Context<Self>) {
        let Some(project_id) = self.docs.project_id.clone() else { return };
        let client = self.client.clone();
        let id = project_id.clone();
        let task = cx.background_spawn(async move { client.document_embedding(&id) });
        self.docs._embedding_task = Some(cx.spawn(async move |this, cx| {
            let result = task.await;
            let embedding = this
                .update(cx, |this, cx| {
                    if this.docs.project_id.as_deref() != Some(project_id.as_str()) {
                        return false;
                    }
                    let mut embedding = false;
                    match result {
                        Ok(status) => {
                            let first = this.docs.embedding.is_none();
                            embedding = status.state == EmbeddingState::Embedding;
                            // A failure needs attention: show the settings.
                            if status.state == EmbeddingState::Failed {
                                this.docs.embedding_open = true;
                            }
                            this.docs.embedding = Some(status);
                            this.docs.embedding_error = None;
                            if first {
                                this.reset_embedding_choice(cx);
                            }
                        }
                        Err(error) => {
                            this.docs.embedding_error =
                                Some(error_text(&error, "Could not load the semantic search setting."))
                        }
                    }
                    cx.notify();
                    embedding
                })
                .unwrap_or(false);
            if embedding {
                cx.background_executor().timer(INDEX_POLL).await;
                this.update(cx, |this, cx| this.load_embedding(cx)).ok();
            }
        }));
    }

    /// Connections the embedding model can run on: `(id, name, local)`.
    fn embedding_connections(&self) -> Vec<(i64, String, bool)> {
        crate::chat_model::chat_connections(&self.models.providers, &self.models.connections)
            .into_iter()
            .map(|c| {
                let name = self
                    .models
                    .providers
                    .iter()
                    .find(|p| p.id == c.provider_id)
                    .map_or_else(|| c.provider_id.clone(), |p| p.name.clone());
                (c.id, name, c.provider_id == "ollama")
            })
            .collect()
    }

    /// Starts from the saved choice, else a connection on this computer, so nothing leaves it by default.
    fn reset_embedding_choice(&mut self, cx: &mut Context<Self>) {
        let connections = self.embedding_connections();
        let saved = self.docs.embedding.as_ref().and_then(|s| s.connection_id);
        let known = saved.filter(|id| connections.iter().any(|(c, _, _)| c == id));
        let local = connections.iter().find(|(_, _, local)| *local).or(connections.first()).map(|(id, _, _)| *id);
        self.docs.embedding_connection = known.or(local);
        self.docs.embedding_model = self.docs.embedding.as_ref().and_then(|s| s.model.clone()).unwrap_or_default();
        self.docs.confirming_cloud = false;
        if self.docs.embedding_open {
            self.load_embedding_models(cx);
        }
    }

    fn load_embedding_models(&mut self, cx: &mut Context<Self>) {
        let Some(connection_id) = self.docs.embedding_connection else { return };
        self.docs.embedding_models = None;
        let client = self.client.clone();
        let task = cx.background_spawn(async move { client.list_embedding_models(connection_id) });
        self.docs._models_task = Some(cx.spawn(async move |this, cx| {
            let result = task.await.map_err(|e| error_text(&e, "Could not list embedding models."));
            this.update(cx, |this, cx| {
                if let Ok(models) = &result
                    && !models.iter().any(|m| m.id == this.docs.embedding_model)
                {
                    // Suggest the recommended model (or the only one) when nothing valid is picked.
                    let recommended = models
                        .iter()
                        .find(|m| m.id.starts_with(sources::RECOMMENDED_EMBEDDING_MODEL))
                        .or(models.first());
                    this.docs.embedding_model = recommended.map(|m| m.id.clone()).unwrap_or_default();
                }
                this.docs.embedding_models = Some(result);
                cx.notify();
            })
            .ok();
        }));
    }

    fn toggle_embedding_settings(&mut self, cx: &mut Context<Self>) {
        self.docs.embedding_open = !self.docs.embedding_open;
        self.docs.confirming_cloud = false;
        if self.docs.embedding_open {
            self.reset_embedding_choice(cx);
        }
        cx.notify();
    }

    fn save_embedding(&mut self, turn_on: bool, cx: &mut Context<Self>) {
        let Some(project_id) = self.docs.project_id.clone() else { return };
        let choice = if turn_on {
            let Some(connection_id) = self.docs.embedding_connection else { return };
            if self.docs.embedding_model.is_empty() {
                return;
            }
            let local = self.embedding_connections().iter().any(|(id, _, local)| *id == connection_id && *local);
            if !local && !self.docs.confirming_cloud {
                self.docs.confirming_cloud = true;
                cx.notify();
                return;
            }
            Some((connection_id, self.docs.embedding_model.clone()))
        } else {
            None
        };
        self.docs.confirming_cloud = false;
        self.docs.embedding_saving = true;
        let client = self.client.clone();
        let id = project_id.clone();
        let task = cx.background_spawn(async move {
            client.set_document_embedding(&id, choice.as_ref().map(|(c, m)| (*c, m.as_str())))
        });
        cx.spawn(async move |this, cx| {
            let result = task.await;
            this.update(cx, |this, cx| {
                this.docs.embedding_saving = false;
                if this.docs.project_id.as_deref() != Some(project_id.as_str()) {
                    return;
                }
                match result {
                    Ok(status) => {
                        this.docs.embedding = Some(status);
                        this.docs.embedding_error = None;
                        this.docs.embedding_open = false;
                        this.load_embedding(cx);
                    }
                    Err(error) => {
                        this.docs.embedding_error =
                            Some(error_text(&error, "Could not save the semantic search setting."))
                    }
                }
                cx.notify();
            })
            .ok();
        })
        .detach();
        cx.notify();
    }

    pub fn docs_menu_open(&self) -> bool {
        self.docs.menu.is_some()
    }

    pub fn close_docs_menu(&mut self) {
        self.docs.menu = None;
    }

    fn toggle_menu(&mut self, menu: Menu, cx: &mut Context<Self>) {
        self.docs.menu = if self.docs.menu == Some(menu) { None } else { Some(menu) };
        cx.notify();
    }

    // Rendering

    pub fn render_documents(&mut self, window: &mut Window, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let all = self.docs.visible();
        let counts = sources::counts(&all);
        let selected = self.docs.selected_document();
        if let Some(document) = &selected {
            self.sync_details_form(document, window, cx);
            let ready = document.index_status == DocumentIndexStatus::Ready;
            if !ready && self.docs.tab != PreviewTab::Details {
                self.docs.tab = PreviewTab::Details;
            }
            if ready && self.docs.pages.as_ref().is_none_or(|(id, _)| *id != document.id) {
                self.docs.pages = None;
                self.load_pages(document.id, cx);
            }
            if ready && self.docs.jump.is_some() {
                self.docs.tab = PreviewTab::Pages;
                if matches!(&self.docs.pages, Some((id, Ok(_))) if *id == document.id) {
                    let page = self.docs.jump.take().unwrap_or(1);
                    self.go_to_page(page, cx);
                }
            }
        }

        let list = self.render_source_list(&all, counts, cx);
        let body = div()
            .flex_1()
            .min_h_0()
            .flex()
            .gap(r(16.))
            .child(div().flex_1().min_w(r(280.)).min_h_0().flex().flex_col().child(list))
            .when_some(selected, |this, document| this.child(self.render_preview(&document, window, cx)));

        div()
            .id("documents-body")
            .group("documents-drop")
            .relative()
            .flex_1()
            .min_h_0()
            .flex()
            .flex_col()
            .gap(r(12.))
            .px(r(24.))
            .pt(r(18.))
            .pb(r(16.))
            .on_drop(cx.listener(|this, paths: &ExternalPaths, _, cx| this.upload_paths(paths.paths().to_vec(), cx)))
            .child(self.render_documents_toolbar(counts, cx))
            .when(counts.total > 0, |this| this.child(self.render_embedding_bar(cx)))
            .when_some(self.docs.error.clone(), |this, error| {
                this.child(div().text_color(palette.danger).text_size(r(13.)).child(error))
            })
            .when(!self.docs.uploads.is_empty(), |this| this.child(self.render_uploads(cx)))
            .child(body)
            .when_some(self.docs.removing.clone(), |this, removing| {
                this.child(
                    div().absolute().bottom(r(20.)).left_0().right_0().flex().justify_center().child(
                        div()
                            .flex()
                            .items_center()
                            .gap(r(14.))
                            .pl(r(16.))
                            .pr(r(6.))
                            .py(r(6.))
                            .rounded(r(10.))
                            .border_1()
                            .border_color(palette.border)
                            .bg(palette.dialog)
                            .shadow(crate::views::chat::shadow(&palette, 10., 30.))
                            // Clicks on the toast don't reach the drop zone under it.
                            .occlude()
                            .child(format!("Deleted {}.", sources::source_citation(&removing)))
                            .child(
                                button("documents-undo", "Undo", ButtonKind::Secondary, false, &palette)
                                    .focus_ring()
                                    .on_click(cx.listener(|this, _, _, cx| this.undo_remove(cx))),
                            ),
                    ),
                )
            })
            // Shown while files are dragged over the tab.
            .child(
                div()
                    .absolute()
                    .inset_0()
                    .m(r(8.))
                    .flex()
                    .items_center()
                    .justify_center()
                    .rounded(r(RADIUS_CARD))
                    .border_2()
                    .border_dashed()
                    .border_color(palette.accent)
                    .bg(fade(palette.bg, 0.86))
                    .text_size(r(16.))
                    .font_weight(FontWeight::SEMIBOLD)
                    .text_color(palette.text)
                    .invisible()
                    .group_drag_over::<ExternalPaths>("documents-drop", |style| style.visible())
                    .child("Drop to add sources"),
            )
            .into_any_element()
    }

    fn render_documents_toolbar(&self, counts: sources::Counts, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let left = if counts.reading > 0 { self.reading_left() } else { None };
        let mut chips: Vec<(StatusFilter, String, gpui_kit::Hsla)> = Vec::new();
        if counts.reading > 0 {
            let note = left.map(|l| format!(" ({l})")).unwrap_or_default();
            chips.push((StatusFilter::Reading, format!("{} being read{note}", counts.reading), palette.status_running));
        }
        if counts.failed > 0 {
            chips.push((StatusFilter::Failed, format!("{} couldn’t be read", counts.failed), palette.status_failed));
        }
        if counts.flattened > 0 {
            chips.push((
                StatusFilter::Flattened,
                format!("{} with flattened tables", counts.flattened),
                palette.status_warning,
            ));
        }
        let sort = self.docs.sort;
        div()
            .flex()
            .flex_wrap()
            .items_center()
            .justify_between()
            .gap(r(12.))
            .child(
                div()
                    .flex()
                    .flex_wrap()
                    .items_center()
                    .gap(r(8.))
                    .child(
                        div()
                            .text_size(r(16.))
                            .font_weight(FontWeight::SEMIBOLD)
                            .text_color(palette.text)
                            .child(sources::summary_lead(counts)),
                    )
                    .children(chips.into_iter().map(|(filter, text, color)| {
                        let pressed = self.docs.status_filter == filter;
                        div()
                            .id(ElementId::Name(format!("chip-{filter:?}").into()))
                            .h(r(26.))
                            .px(r(10.))
                            .flex()
                            .items_center()
                            .rounded_full()
                            .border_1()
                            .border_color(if pressed { color } else { fade(color, 0.4) })
                            .bg(if pressed { fade(color, 0.18) } else { fade(color, 0.06) })
                            .text_size(r(12.))
                            .text_color(color)
                            .cursor_pointer()
                            .focus_ring()
                            .on_click(cx.listener(move |this, _, _, cx| {
                                this.docs.status_filter =
                                    if this.docs.status_filter == filter { StatusFilter::All } else { filter };
                                cx.notify();
                            }))
                            .child(text)
                    })),
            )
            .child(
                div()
                    .flex()
                    .items_center()
                    .gap(r(8.))
                    .when(counts.total > 0, |this| {
                        this.child(
                            div()
                                .w(r(240.))
                                .child(Input::new(&self.docs.filter).prefix(icon("search").size(14.)).small()),
                        )
                        .child(
                            div()
                                .relative()
                                .child(
                                    dropdown_button("documents-sort", sort.label().into(), &palette)
                                        .relative()
                                        .when(self.docs.menu == Some(Menu::Sort), |this| {
                                            this.child(menu_bounds_probe(self.menu_trigger_bounds.clone()))
                                        })
                                        .focus_ring()
                                        .on_click(cx.listener(|this, _, _, cx| this.toggle_menu(Menu::Sort, cx))),
                                )
                                .when(self.docs.menu == Some(Menu::Sort), |this| {
                                    this.child(
                                        self.menu(
                                            SortKey::ALL
                                                .iter()
                                                .map(|key| {
                                                    (key.label().to_owned(), *key == sort, MenuChoice::Sort(*key))
                                                })
                                                .collect(),
                                            cx,
                                        ),
                                    )
                                }),
                        )
                    })
                    .child(
                        button("documents-add", "Add sources", ButtonKind::Primary, false, &palette)
                            .gap(r(6.))
                            .tooltip(Tip::text("Add sources").keys(&[crate::format::MOD_KEY, "O"]).build())
                            .focus_ring()
                            .on_click(cx.listener(|this, _, _, cx| this.add_sources(cx))),
                    ),
            )
            .into_any_element()
    }

    /// The time left for everything being read, when known.
    fn reading_left(&self) -> Option<String> {
        let mut seconds = 0.;
        let mut known = false;
        for document in &self.docs.documents {
            if let (Some(rate), Some(count)) = (self.docs.rates.get(&document.id), document.page_count)
                && document.index_status == DocumentIndexStatus::Extracting
            {
                seconds += (count - document.pages_done) as f64 * rate;
                known = true;
            }
        }
        if known { sources::time_left(seconds.round().max(1.), Some(1.)) } else { None }
    }

    fn menu(&self, items: Vec<(String, bool, MenuChoice)>, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let header = match self.docs.menu {
            Some(Menu::Sort) => "Sort by",
            Some(Menu::EmbeddingConnection) => "Provider",
            Some(Menu::EmbeddingModel) => "Embedding model",
            Some(Menu::Language) => "Language",
            None => "Options",
        };
        let list = menu_scroll_list("docs-menu-scroll").children(items.into_iter().enumerate().map(
            |(index, (label, checked, choice))| {
                menu_item(ElementId::Name(format!("menu-choice-{index}").into()), &palette)
                    .when(checked, |this| this.bg(fade(palette.active, 0.8)))
                    .focus_ring()
                    .on_click(cx.listener(move |this, _, _, cx| this.choose(choice.clone(), cx)))
                    .child(
                        div()
                            .w(r(16.))
                            .flex_none()
                            .when(checked, |this| this.child(icon("check").size(14.).color(palette.accent))),
                    )
                    .child(div().truncate().child(label))
            },
        ));
        let panel = menu_panel(&palette, &self.menu_focus)
            .min_w(r(224.))
            .max_h(r(268.))
            .child(menu_header(header, &palette))
            .child(list)
            .on_mouse_down_out(cx.listener(|this, event: &gpui_kit::MouseDownEvent, _, cx| {
                if this.menu_trigger_bounds.get().is_some_and(|b| point_in_bounds(event.position, b, 2.0)) {
                    return;
                }
                this.docs.menu = None;
                cx.notify();
            }));
        div()
            .absolute()
            .top(r(34.))
            .right_0()
            .child(deferred(
                anchored().snap_to_window_with_margin(px(8.)).child(crate::motion::pop_in("docs-menu-in", panel)),
            ))
            .into_any_element()
    }

    fn choose(&mut self, choice: MenuChoice, cx: &mut Context<Self>) {
        self.docs.menu = None;
        match choice {
            MenuChoice::Sort(key) => self.docs.sort = key,
            MenuChoice::Language(code) => {
                self.docs.language = code;
                self.docs.saved = false;
            }
            MenuChoice::Connection(id) => {
                self.docs.embedding_connection = Some(id);
                self.docs.confirming_cloud = false;
                self.load_embedding_models(cx);
            }
            MenuChoice::Model(id) => {
                self.docs.embedding_model = id;
                self.docs.confirming_cloud = false;
            }
        }
        cx.notify();
    }

    fn render_embedding_bar(&self, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let Some(status) = self.docs.embedding.clone() else {
            return match self.docs.embedding_error.clone() {
                Some(error) => div().text_size(r(12.5)).text_color(palette.danger).child(error).into_any_element(),
                None => div().into_any_element(),
            };
        };
        let connections = self.embedding_connections();
        let saved_where = connections
            .iter()
            .find(|(id, _, _)| Some(*id) == status.connection_id)
            .map(|(_, name, local)| if *local { "on this computer".to_owned() } else { format!("with {name}") })
            .unwrap_or_default();
        let summary = if connections.is_empty() {
            "Connect Ollama in Settings to turn it on.".to_owned()
        } else {
            sources::embedding_summary(&status, &saved_where)
        };
        let on = status.state != EmbeddingState::Off;
        let open = self.docs.embedding_open && !connections.is_empty();
        let tone = match status.state {
            EmbeddingState::Failed => palette.danger,
            EmbeddingState::Ready => palette.text_2,
            _ => palette.text_3,
        };
        let mut bar = div()
            .flex()
            .flex_col()
            .gap(r(10.))
            .px(r(14.))
            .py(r(10.))
            .rounded(r(RADIUS_CARD))
            .border_1()
            .border_color(palette.border_alpha)
            .bg(fade(palette.elevated, 0.6))
            .text_size(r(12.5))
            .child(
                div()
                    .flex()
                    .items_center()
                    .gap(r(10.))
                    .child(
                        div()
                            .flex_none()
                            .font_weight(FontWeight::SEMIBOLD)
                            .text_color(palette.text)
                            .child("Search by meaning"),
                    )
                    .when(status.state == EmbeddingState::Embedding, |this| {
                        this.child(status_glyph(StatusTone::Running, 13., palette.status_running))
                    })
                    .child(div().flex_1().min_w_0().text_color(tone).child(summary))
                    .when(!connections.is_empty(), |this| {
                        this.child(
                            link_button(
                                "embedding-toggle".into(),
                                if open {
                                    "Close"
                                } else if on {
                                    "Change"
                                } else {
                                    "Set up"
                                }
                                .into(),
                                &palette,
                            )
                            .focus_ring()
                            .on_click(cx.listener(|this, _, _, cx| this.toggle_embedding_settings(cx))),
                        )
                    }),
            );

        if open {
            let chosen = connections.iter().find(|(id, _, _)| Some(*id) == self.docs.embedding_connection).cloned();
            let model = self.docs.embedding_model.clone();
            let is_saved = on
                && status.connection_id == self.docs.embedding_connection
                && status.model.as_deref() == Some(model.as_str());
            let models = self.docs.embedding_models.clone();
            let no_models = matches!(&models, Some(Ok(list)) if list.is_empty());
            let can_save = chosen.is_some() && !model.is_empty() && !self.docs.embedding_saving;
            let model_label = match &models {
                None => "Loading models…".to_owned(),
                Some(Ok(list)) if list.is_empty() => "No embedding models".to_owned(),
                Some(Ok(list)) => list
                    .iter()
                    .find(|m| m.id == model)
                    .map(embedding_model_label)
                    .unwrap_or_else(|| "Choose a model".into()),
                Some(Err(_)) => "No embedding models".into(),
            };
            let connection_label = chosen
                .as_ref()
                .map(|(_, name, local)| format!("{name} ({})", if *local { "on this computer" } else { "online" }))
                .unwrap_or_else(|| "Choose a connection".into());
            let save_label = if self.docs.confirming_cloud {
                format!("Send to {} and turn on", chosen.as_ref().map_or("the provider", |c| c.1.as_str()))
            } else if status.state == EmbeddingState::Failed && is_saved {
                "Try again".into()
            } else if on {
                "Use this model".into()
            } else {
                "Turn on".into()
            };
            let connection_items = connections
                .iter()
                .map(|(id, name, local)| {
                    (
                        format!("{name} ({})", if *local { "on this computer" } else { "online" }),
                        Some(*id) == self.docs.embedding_connection,
                        MenuChoice::Connection(*id),
                    )
                })
                .collect::<Vec<_>>();
            let model_items = match &models {
                Some(Ok(list)) => list
                    .iter()
                    .map(|m| (embedding_model_label(m), m.id == model, MenuChoice::Model(m.id.clone())))
                    .collect::<Vec<_>>(),
                _ => Vec::new(),
            };
            let note = |text: String, color| div().text_color(color).child(text);
            bar = bar
                .child(note(
                    "Finds passages that say the same thing in other words, or in another language, such as an English \
                     question about a Portuguese paper. Each passage is prepared once by an embedding model."
                        .into(),
                    palette.text_3,
                ))
                .child(
                    div()
                        .flex()
                        .flex_wrap()
                        .gap(r(12.))
                        .child(labelled(
                            "Run it with",
                            div()
                                .relative()
                                .child(
                                    dropdown_button("embedding-connection", connection_label, &palette)
                                        .relative()
                                        .when(self.docs.menu == Some(Menu::EmbeddingConnection), |this| {
                                            this.child(menu_bounds_probe(self.menu_trigger_bounds.clone()))
                                        })
                                        .focus_ring()
                                        .on_click(cx.listener(|this, _, _, cx| this.toggle_menu(Menu::EmbeddingConnection, cx))),
                                )
                                .when(self.docs.menu == Some(Menu::EmbeddingConnection), |this| {
                                    this.child(self.menu(connection_items, cx))
                                }),
                            &palette,
                        ))
                        .child(labelled(
                            "Model",
                            div()
                                .relative()
                                .child(
                                    dropdown_button("embedding-model", model_label, &palette)
                                        .relative()
                                        .when(self.docs.menu == Some(Menu::EmbeddingModel) && !model_items.is_empty(), |this| {
                                            this.child(menu_bounds_probe(self.menu_trigger_bounds.clone()))
                                        })
                                        .when(
                                        !model_items.is_empty(),
                                        |this| {
                                            this.focus_ring().on_click(
                                                cx.listener(|this, _, _, cx| this.toggle_menu(Menu::EmbeddingModel, cx)),
                                            )
                                        },
                                    ),
                                )
                                .when(self.docs.menu == Some(Menu::EmbeddingModel) && !model_items.is_empty(), |this| {
                                    this.child(self.menu(model_items, cx))
                                }),
                            &palette,
                        )),
                )
                .when(no_models, |this| {
                    this.child(note(
                        format!(
                            "This connection has no embedding models. In Ollama, run `ollama pull {}`, then reopen this.",
                            sources::RECOMMENDED_EMBEDDING_MODEL
                        ),
                        palette.text_3,
                    ))
                })
                .when_some(models.as_ref().and_then(|m| m.as_ref().err().cloned()), |this, e| this.child(note(e, palette.danger)))
                .when_some(chosen.as_ref().filter(|c| !c.2), |this, (_, name, _)| {
                    this.child(note(
                        format!(
                            "The text of every source in this project will be sent to {name} to prepare the search. Choose a connection on this computer to keep it local."
                        ),
                        if self.docs.confirming_cloud { palette.status_warning } else { palette.text_3 },
                    ))
                })
                .child(
                    div()
                        .flex()
                        .gap(r(8.))
                        .when(!is_saved || status.state == EmbeddingState::Failed, |this| {
                            this.child(
                                button("embedding-save", save_label, ButtonKind::Primary, !can_save, &palette)
                                    .when(can_save, |this| {
                                        this.focus_ring().on_click(cx.listener(|this, _, _, cx| this.save_embedding(true, cx)))
                                    }),
                            )
                        })
                        .when(on, |this| {
                            let saving = self.docs.embedding_saving;
                            this.child(
                                button("embedding-off", "Turn off", ButtonKind::Secondary, saving, &palette).when(
                                    !saving,
                                    |this| this.focus_ring().on_click(cx.listener(|this, _, _, cx| this.save_embedding(false, cx))),
                                ),
                            )
                        }),
                );
        }
        bar.when_some(self.docs.embedding_error.clone(), |this, error| {
            this.child(div().text_color(palette.danger).child(error))
        })
        .into_any_element()
    }

    fn render_uploads(&self, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let finished = self.docs.active_batches == 0;
        div()
            .flex()
            .flex_col()
            .gap(r(4.))
            .px(r(14.))
            .py(r(10.))
            .rounded(r(RADIUS_CARD))
            .border_1()
            .border_color(palette.border_alpha)
            .text_size(r(12.5))
            .children(self.docs.uploads.iter().map(|upload| {
                let (text, color) = match upload.state {
                    UploadState::Uploading => ("Uploading…".to_owned(), palette.text_3),
                    UploadState::Done => ("Added, queued for reading".to_owned(), palette.status_completed),
                    UploadState::Duplicate => (upload.message.clone().unwrap_or_default(), palette.status_warning),
                    UploadState::Failed => (upload.message.clone().unwrap_or_default(), palette.danger),
                };
                div()
                    .flex()
                    .gap(r(12.))
                    .child(div().flex_1().min_w_0().truncate().text_color(palette.text).child(upload.filename.clone()))
                    .child(div().flex_none().text_color(color).child(text))
            }))
            .when(finished, |this| {
                this.child(link_button("uploads-dismiss".into(), "Dismiss".into(), &palette).focus_ring().on_click(
                    cx.listener(|this, _, _, cx| {
                        this.docs.uploads.clear();
                        cx.notify();
                    }),
                ))
            })
            .into_any_element()
    }

    fn render_source_list(
        &self,
        all: &[ProjectDocument],
        counts: sources::Counts,
        cx: &mut Context<Self>,
    ) -> AnyElement {
        let palette = *cx.palette();
        if counts.total == 0 {
            if self.docs.loading {
                return div().p(r(12.)).text_color(palette.text_3).child("Loading sources…").into_any_element();
            }
            return div()
                .id("documents-dropzone")
                .flex_1()
                .flex()
                .flex_col()
                .items_center()
                .justify_center()
                .gap(r(10.))
                .p(r(32.))
                .rounded(r(RADIUS_CARD))
                .border_2()
                .border_dashed()
                .border_color(palette.border)
                .text_center()
                .cursor_pointer()
                .hover(move |s| s.bg(fade(palette.hover, 0.5)))
                .focus_ring().on_click(cx.listener(|this, _, _, cx| this.add_sources(cx)))
                .child(div().text_size(r(15.)).font_weight(FontWeight::SEMIBOLD).text_color(palette.text).child("Drop papers here or click to add them"))
                .child(div().max_w(r(460.)).text_color(palette.text_2).child(
                    "Add the papers, notes and sources you are writing from. Chat can search them once they are read, and you can check every page it reads.",
                ))
                .child(div().max_w(r(460.)).text_size(r(12.)).text_color(palette.text_3).child(format!(
                    "PDF, Word (.docx), LaTeX (.tex), Markdown and plain text, up to {} MB each. Files stay on this computer.",
                    sources::MAX_UPLOAD_MEGABYTES
                )))
                .into_any_element();
        }
        let query = self.docs.filter.read(cx).value().to_string();
        let rows = sources::visible_rows(all, &query, self.docs.status_filter, self.docs.sort);
        let positions = sources::queue_positions(all);
        let mut list = div().id("sources-list").flex_1().min_h_0().overflow_y_scroll().flex().flex_col().gap(r(4.));
        for document in &rows {
            list = list.child(self.render_source_row(document, positions.get(&document.id).copied(), cx));
        }
        if rows.is_empty() {
            let what =
                if query.trim().is_empty() { " this filter".to_owned() } else { format!(" “{}”", query.trim()) };
            list = list.child(
                div()
                    .flex()
                    .items_center()
                    .gap(r(6.))
                    .p(r(12.))
                    .text_color(palette.text_3)
                    .child(format!("No sources match{what}."))
                    .child(link_button("sources-show-all".into(), "Show all".into(), &palette).focus_ring().on_click(
                        cx.listener(|this, _, window, cx| {
                            this.docs.filter.update(cx, |s, cx| s.set_value("", window, cx));
                            this.docs.status_filter = StatusFilter::All;
                            cx.notify();
                        }),
                    )),
            );
        }
        list.into_any_element()
    }

    fn render_source_row(
        &self,
        document: &ProjectDocument,
        queue: Option<usize>,
        cx: &mut Context<Self>,
    ) -> AnyElement {
        let palette = *cx.palette();
        let (lead, title) = sources::source_heading(document);
        let status = sources::source_status(document, queue);
        let left = (document.index_status == DocumentIndexStatus::Extracting)
            .then(|| {
                document.page_count.and_then(|count| {
                    sources::time_left((count - document.pages_done) as f64, self.docs.rates.get(&document.id).copied())
                })
            })
            .flatten();
        let meta = [
            // The lead already is the filename when nothing better is known.
            (lead != document.filename).then(|| document.filename.clone()),
            document.language.as_deref().map(sources::language_name),
            document
                .page_count
                .filter(|_| document.index_status == DocumentIndexStatus::Ready)
                .map(|n| format!("{n} {}", if n == 1 { "page" } else { "pages" })),
        ]
        .into_iter()
        .flatten()
        .collect::<Vec<_>>()
        .join(" · ");
        let is_selected = self.docs.selected == Some(document.id);
        let id = document.id;
        let tone_color = tone_color(status.tone, &palette);
        div()
            .id(ElementId::Name(format!("source-{id}").into()))
            .flex()
            .flex_col()
            .gap(r(3.))
            .px(r(14.))
            .py(r(10.))
            .rounded(r(10.))
            .border_1()
            .border_color(if is_selected { palette.border } else { gpui_kit::transparent_black() })
            .when(is_selected, |this| this.bg(palette.active))
            .cursor_pointer()
            .hover(move |s| s.bg(palette.hover))
            .focus_ring()
            .on_click(cx.listener(move |this, _, _, cx| {
                let next = if this.docs.selected == Some(id) { None } else { Some(id) };
                this.select_source(next, cx);
            }))
            .child(
                div()
                    .flex()
                    .items_start()
                    .gap(r(10.))
                    .child(
                        div()
                            .flex_1()
                            .min_w_0()
                            .text_size(r(14.))
                            .font_weight(FontWeight::SEMIBOLD)
                            .text_color(palette.text)
                            .child(sources::breakable(&lead)),
                    )
                    .child(
                        div()
                            .flex_none()
                            .flex()
                            .items_center()
                            .gap(r(5.))
                            .text_size(r(12.))
                            .text_color(tone_color)
                            .child(status_glyph(status.tone, 14., tone_color))
                            .child(status.label.clone()),
                    ),
            )
            .when_some(title, |this, title| this.child(div().text_color(palette.text_2).child(title)))
            .when(!meta.is_empty(), |this| {
                this.child(div().text_size(r(12.)).text_color(palette.text_3).child(sources::breakable(&meta)))
            })
            .when_some(status.progress, |this, progress| {
                this.child(div().mt(r(4.)).h(r(3.)).w_full().rounded_full().bg(palette.border_soft).child(
                    div().h_full().rounded_full().bg(palette.status_running).w(gpui_kit::relative(progress.max(0.02))),
                ))
            })
            .when_some(left, |this, left| this.child(div().text_size(r(12.)).text_color(palette.text_3).child(left)))
            .when(document.index_status == DocumentIndexStatus::Failed, |this| {
                this.child(
                    div().text_size(r(12.)).text_color(palette.status_failed).child(sources::failure_help(document)),
                )
            })
            .into_any_element()
    }

    fn render_preview(
        &mut self,
        document: &ProjectDocument,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) -> AnyElement {
        let palette = *cx.palette();
        let (lead, title) = sources::source_heading(document);
        let status = sources::source_status(document, None);
        let ready = document.index_status == DocumentIndexStatus::Ready;
        let busy = self.docs.pending_ids.contains(&document.id);
        let flattened = sources::is_flattened(document);
        let still_flattened = self.docs.reread_flattened && ready && flattened;
        let can_read_again = document.index_status == DocumentIndexStatus::Failed || flattened;
        let color = tone_color(status.tone, &palette);
        let id = document.id;

        let actions = div()
            .flex()
            .flex_wrap()
            .items_center()
            .gap(r(8.))
            .child(
                button("source-open", "Open original", ButtonKind::Secondary, false, &palette)
                    .focus_ring()
                    .on_click(cx.listener(move |this, _, _, cx| this.open_original(id, cx))),
            )
            .when(can_read_again, |this| {
                let disabled = busy || still_flattened;
                let doc = document.clone();
                this.child(button("source-reread", "Read again", ButtonKind::Secondary, disabled, &palette).when(
                    !disabled,
                    |this| {
                        this.focus_ring().on_click(cx.listener(move |this, _, _, cx| this.reindex_document(&doc, cx)))
                    },
                ))
            })
            .map(|this| {
                if self.docs.confirming_delete {
                    let doc = document.clone();
                    this.child(
                        div()
                            .text_size(r(12.5))
                            .text_color(palette.text_2)
                            .child("Delete this source? You can undo for a few seconds."),
                    )
                    .child(button("source-keep", "Keep", ButtonKind::Secondary, false, &palette).focus_ring().on_click(
                        cx.listener(|this, _, _, cx| {
                            this.docs.confirming_delete = false;
                            cx.notify();
                        }),
                    ))
                    .child(
                        button("source-delete-confirm", "Delete", ButtonKind::Danger, false, &palette)
                            .focus_ring()
                            .on_click(cx.listener(move |this, _, _, cx| this.remove_document(doc.clone(), cx))),
                    )
                } else {
                    this.child(button("source-delete", "Delete", ButtonKind::Danger, busy, &palette).when(
                        !busy,
                        |this| {
                            this.focus_ring().on_click(cx.listener(|this, _, _, cx| {
                                this.docs.confirming_delete = true;
                                cx.notify();
                            }))
                        },
                    ))
                }
            });

        let tabs = div().flex().gap(r(4.)).border_b_1().border_color(palette.border_alpha).children(
            [(PreviewTab::Pages, "Pages"), (PreviewTab::Search, "Search"), (PreviewTab::Details, "Details")]
                .into_iter()
                .map(|(tab, label)| {
                    let disabled = !ready && tab != PreviewTab::Details;
                    let active = self.docs.tab == tab;
                    div()
                        .id(ElementId::Name(format!("preview-tab-{label}").into()))
                        .px(r(10.))
                        .py(r(7.))
                        .mb(px(-1.))
                        .border_b_2()
                        .border_color(if active { palette.text } else { gpui_kit::transparent_black() })
                        .text_color(if active { palette.text } else { palette.text_3 })
                        .font_weight(if active { FontWeight::SEMIBOLD } else { FontWeight::NORMAL })
                        .map(|this| {
                            if disabled {
                                this.opacity(0.5).tooltip(Tip::text("Available once the source has been read").build())
                            } else {
                                this.cursor_pointer().hover(move |s| s.text_color(palette.text)).focus_ring().on_click(
                                    cx.listener(move |this, _, _, cx| {
                                        this.docs.tab = tab;
                                        cx.notify();
                                    }),
                                )
                            }
                        })
                        .child(label)
                }),
        );

        let body = match self.docs.tab {
            PreviewTab::Pages if ready => self.render_pages(document, window, cx),
            PreviewTab::Search if ready => self.render_search(cx),
            _ => self.render_details(document, window, cx),
        };

        div()
            .w(r(480.))
            .flex_shrink(1.)
            .min_w(r(340.))
            .min_h_0()
            .flex()
            .flex_col()
            .gap(r(12.))
            .p(r(16.))
            .rounded(r(RADIUS_CARD))
            .border_1()
            .border_color(palette.border_alpha)
            .bg(palette.elevated)
            .child(
                div()
                    .flex()
                    .items_start()
                    .gap(r(10.))
                    .child(
                        div()
                            .flex_1()
                            .min_w_0()
                            .flex()
                            .flex_col()
                            .gap(r(4.))
                            .child(div().text_size(r(16.)).font_weight(FontWeight::SEMIBOLD).text_color(palette.text).child(sources::breakable(&lead)))
                            .when_some(title, |this, t| this.child(div().text_color(palette.text_2).child(t)))
                            .child(
                                div()
                                    .flex()
                                    .items_center()
                                    .gap(r(5.))
                                    .text_size(r(12.))
                                    .text_color(color)
                                    .child(status_glyph(status.tone, 14., color))
                                    .child(status.label),
                            ),
                    )
                    .child(
                        div()
                            .id("source-close")
                            .size(r(28.))
                            .flex_none()
                            .flex()
                            .items_center()
                            .justify_center()
                            .rounded(r(8.))
                            .text_color(palette.text_3)
                            .cursor_pointer()
                            .hover(move |s| s.bg(palette.hover).text_color(palette.text))
                            .tooltip(Tip::text("Close").keys(&["Esc"]).build())
                            .focus_ring().on_click(cx.listener(|this, _, _, cx| this.select_source(None, cx)))
                            .child(icon("close").size(15.)),
                    ),
            )
            .child(actions)
            .when(still_flattened, |this| {
                this.child(div().text_size(r(12.5)).text_color(palette.status_warning).child(
                    "Still flattened: the OCR model isn’t installed or Ollama isn’t running. See Details for the command.",
                ))
            })
            .when_some(self.docs.open_error.clone(), |this, e| this.child(div().text_color(palette.danger).child(e)))
            .child(tabs)
            .child(div().flex_1().min_h_0().flex().flex_col().child(body))
            // `source-preview-in`: it slides in from the right.
            .relative()
            .with_animation(("source-preview-in", id as usize), crate::motion::EASE_OUT_EXPO.animation(160), |preview, t| {
                preview.left(px(14. * (1. - t)))
            })
            .into_any_element()
    }

    fn render_pages(&self, document: &ProjectDocument, window: &mut Window, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let pages = match &self.docs.pages {
            Some((id, Ok(pages))) if *id == document.id => pages.clone(),
            Some((id, Err(error))) if *id == document.id => {
                return div().text_color(palette.danger).child(error.clone()).into_any_element();
            }
            _ => return div().text_color(palette.text_3).child("Loading pages…").into_any_element(),
        };
        let paged = pages.len() > 1;
        // The page box follows the page in view while it isn't being typed in.
        let current = (self.docs.pages_scroll.top_item() + 1).to_string();
        let typing = self.docs.page_input.read(cx).focus_handle(cx).is_focused(window);
        if !typing && self.docs.page_input.read(cx).value().as_ref() != current {
            self.docs.page_input.update(cx, |s, cx| s.set_value(current, window, cx));
        }
        let style = MarkdownStyle {
            font_family: crate::theme::PROSE_FONT.into(),
            font_size: 14.5,
            line_height: 1.6,
            color: palette.text,
            block_gap: 12.,
        };
        // `source-page-mark`: the page lights up, then fades out over 2.4 s.
        let marked = self.docs.marked.map(|(page, at)| {
            let alpha = if cx.reduce_motion() {
                0.14
            } else {
                window.request_animation_frame();
                0.16 * (1. - crate::motion::EASE_OUT_EXPO.at(at.elapsed().as_secs_f32() / MARK_PAGE.as_secs_f32()))
            };
            (page, alpha)
        });
        div()
            .flex_1()
            .min_h_0()
            .flex()
            .flex_col()
            .gap(r(8.))
            .when(paged, |this| {
                this.child(
                    div()
                        .flex()
                        .items_center()
                        .gap(r(8.))
                        .text_size(r(12.5))
                        .text_color(palette.text_3)
                        .child("Page")
                        .child(div().w(r(64.)).child(Input::new(&self.docs.page_input).small()))
                        .child(format!("of {}", pages.len())),
                )
            })
            .child(
                div()
                    .id("source-pages")
                    .flex_1()
                    .min_h_0()
                    .overflow_y_scroll()
                    .track_scroll(&self.docs.pages_scroll)
                    .children(pages.iter().map(|page| {
                        let mark = marked.filter(|(number, _)| *number == page.number).map(|(_, alpha)| alpha);
                        div()
                            .flex()
                            .flex_col()
                            .gap(r(8.))
                            .p(r(10.))
                            .mb(r(10.))
                            .rounded(r(10.))
                            .when_some(mark, |this, alpha| this.bg(fade(palette.accent, alpha)))
                            .when(paged, |this| {
                                this.child(
                                    div()
                                        .text_size(r(11.))
                                        .font_weight(FontWeight::SEMIBOLD)
                                        .text_color(palette.text_3)
                                        .child(format!("PAGE {}", page.number)),
                                )
                            })
                            .child(if page.text.trim().is_empty() {
                                div().text_color(palette.text_3).child("No text on this page.").into_any_element()
                            } else {
                                render_markdown(
                                    &page.text,
                                    format!("page-{}-{}", document.id, page.number),
                                    &style,
                                    &palette,
                                    cx,
                                )
                            })
                    })),
            )
            .into_any_element()
    }

    fn render_search(&self, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let empty = self.docs.search_input.read(cx).value().trim().is_empty();
        let disabled = self.docs.searching || empty;
        let style = MarkdownStyle {
            font_family: crate::theme::UI_FONT.into(),
            font_size: 13.5,
            line_height: 1.55,
            color: palette.text_2,
            block_gap: 10.,
        };
        div()
            .flex_1()
            .min_h_0()
            .flex()
            .flex_col()
            .gap(r(8.))
            .child(
                div()
                    .flex()
                    .gap(r(8.))
                    .child(
                        div()
                            .flex_1()
                            .child(Input::new(&self.docs.search_input).prefix(icon("search").size(14.)).small()),
                    )
                    .child(
                        button(
                            "source-search",
                            if self.docs.searching { "Searching…" } else { "Search" },
                            ButtonKind::Secondary,
                            disabled,
                            &palette,
                        )
                        .when(!disabled, |this| {
                            this.focus_ring().on_click(cx.listener(|this, _, _, cx| this.search_document(cx)))
                        }),
                    ),
            )
            .child(
                div()
                    .text_size(r(12.))
                    .text_color(palette.text_3)
                    .child("The same word search chat uses, limited to this source."),
            )
            .when_some(self.docs.search_error.clone(), |this, e| this.child(div().text_color(palette.danger).child(e)))
            .when_some(self.docs.hits.clone(), |this, (searched, hits)| {
                if hits.is_empty() {
                    return this.child(div().text_color(palette.text_3).child(format!(
                        "Nothing in this source matches “{searched}”. Try other words, a number or a name."
                    )));
                }
                this.child(
                    div()
                        .id("source-hits")
                        .flex_1()
                        .min_h_0()
                        .overflow_y_scroll()
                        .flex()
                        .flex_col()
                        .gap(r(10.))
                        .children(hits.iter().enumerate().map(|(index, hit)| {
                            let page = hit.first_page;
                            div()
                                .flex()
                                .flex_col()
                                .gap(r(6.))
                                .p(r(10.))
                                .rounded(r(8.))
                                .border_1()
                                .border_color(palette.border_alpha)
                                .bg(palette.bg)
                                .child(
                                    link_button(
                                        ElementId::Name(format!("hit-{index}").into()),
                                        sources::pages_label(&hit.pages).into(),
                                        &palette,
                                    )
                                    .tooltip(Tip::text("Show in pages").build())
                                    .focus_ring()
                                    .on_click(cx.listener(
                                        move |this, _, _, cx| {
                                            this.docs.jump = Some(page);
                                            this.docs.tab = PreviewTab::Pages;
                                            cx.notify();
                                        },
                                    )),
                                )
                                .child(render_markdown(&hit.text, format!("hit-{index}"), &style, &palette, cx))
                        })),
                )
            })
            .into_any_element()
    }

    fn render_details(
        &mut self,
        document: &ProjectDocument,
        _window: &mut Window,
        cx: &mut Context<Self>,
    ) -> AnyElement {
        let palette = *cx.palette();
        let changed = self.details_changed(cx);
        let from_file = document.details_source == Some(DetailsSource::File);
        let busy = self.docs.pending_ids.contains(&document.id);
        let status = sources::source_status(document, None);
        let save_label = if changed {
            "Save details"
        } else if from_file {
            "These are right"
        } else {
            "Saved"
        };
        let save_disabled = busy || (!changed && !from_file);
        let language = self.docs.language.clone();
        let language_label = if language.is_empty() { "Not set".to_owned() } else { sources::language_name(&language) };
        let mut language_items: Vec<(String, bool, MenuChoice)> =
            vec![("Not set".into(), language.is_empty(), MenuChoice::Language(String::new()))];
        language_items.extend(
            sources::LANGUAGES
                .iter()
                .map(|(code, name)| ((*name).to_owned(), language == *code, MenuChoice::Language((*code).to_owned()))),
        );
        if !language.is_empty() && !sources::LANGUAGES.iter().any(|(c, _)| *c == language) {
            language_items.push((language.clone(), true, MenuChoice::Language(language.clone())));
        }
        let label = |text: &'static str| {
            div().text_size(r(12.)).font_weight(FontWeight::SEMIBOLD).text_color(palette.text_2).child(text)
        };
        let fact = |name: &'static str, value: String| {
            div()
                .flex()
                .gap(r(12.))
                .child(div().w(r(110.)).flex_none().text_color(palette.text_3).child(name))
                .child(div().flex_1().min_w_0().text_color(palette.text_2).child(value))
        };
        let size = format!(
            "{}{}",
            sources::format_size(document.size_bytes),
            document.page_count.map(|n| format!(", {n} {}", if n == 1 { "page" } else { "pages" })).unwrap_or_default()
        );

        div()
            .id("source-details")
            .flex_1()
            .min_h_0()
            .overflow_y_scroll()
            .flex()
            .flex_col()
            .gap(r(12.))
            .when(document.index_status == DocumentIndexStatus::Failed, |this| {
                this.child(callout(
                    "Why it couldn’t be read",
                    sources::failure_help(document),
                    palette.status_failed,
                    &palette,
                ))
            })
            .when(sources::is_flattened(document), |this| this.child(self.flattened_help(cx)))
            .when(sources::is_indexing(document), |this| {
                this.child(callout(
                    &status.label,
                    "Its pages and search open here once it has been read. You can fill in the details meanwhile."
                        .into(),
                    palette.status_running,
                    &palette,
                ))
            })
            .when(from_file, |this| {
                this.child(
                    div()
                        .text_size(r(12.5))
                        .text_color(palette.text_3)
                        .child("Read from the file. Check them, and correct anything that’s wrong."),
                )
            })
            .child(
                div().flex().flex_col().gap(r(4.)).child(label("Title")).child(Textarea::new(&self.docs.title_input)),
            )
            .child(
                div()
                    .flex()
                    .flex_col()
                    .gap(r(4.))
                    .child(
                        div()
                            .flex()
                            .gap(r(6.))
                            .child(label("Authors"))
                            .child(div().text_size(r(12.)).text_color(palette.text_3).child("one per line")),
                    )
                    .child(Textarea::new(&self.docs.authors_input)),
            )
            .child(
                div()
                    .flex()
                    .gap(r(12.))
                    .child(
                        div()
                            .w(r(110.))
                            .flex()
                            .flex_col()
                            .gap(r(4.))
                            .child(label("Year"))
                            .child(Input::new(&self.docs.year_input)),
                    )
                    .child(
                        div().flex().flex_col().gap(r(4.)).child(label("Language")).child(
                            div()
                                .relative()
                                .child(
                                    dropdown_button("source-language", language_label, &palette)
                                        .relative()
                                        .when(self.docs.menu == Some(Menu::Language), |this| {
                                            this.child(menu_bounds_probe(self.menu_trigger_bounds.clone()))
                                        })
                                        .focus_ring()
                                        .on_click(cx.listener(|this, _, _, cx| this.toggle_menu(Menu::Language, cx))),
                                )
                                .when(self.docs.menu == Some(Menu::Language), |this| {
                                    this.child(self.menu(language_items, cx))
                                }),
                        ),
                    ),
            )
            .when_some(self.docs.year_error.clone(), |this, e| {
                this.child(div().text_size(r(12.5)).text_color(palette.danger).child(e))
            })
            .child(
                div()
                    .flex()
                    .items_center()
                    .gap(r(8.))
                    .child(
                        button("source-save", save_label, ButtonKind::Primary, save_disabled, &palette)
                            .when(!save_disabled, |this| {
                                this.focus_ring().on_click(cx.listener(|this, _, _, cx| this.save_details(cx)))
                            }),
                    )
                    .when(changed, |this| {
                        this.child(
                            button("source-undo-changes", "Undo changes", ButtonKind::Secondary, false, &palette)
                                .focus_ring()
                                .on_click(cx.listener(|this, _, window, cx| this.reset_details(window, cx))),
                        )
                    })
                    .when(self.docs.saved && !changed, |this| {
                        this.child(div().text_color(palette.text_3).child("Saved."))
                    }),
            )
            .child(
                div()
                    .mt(r(6.))
                    .flex()
                    .flex_col()
                    .gap(r(6.))
                    .text_size(r(12.5))
                    .child(fact("File", document.filename.clone()))
                    .child(fact("Size", size))
                    .child(fact("Added", sources::format_added(&document.created_at)))
                    .when_some(sources::extraction_label(document), |this, how| {
                        this.child(fact("How it was read", how.into()))
                    }),
            )
            .into_any_element()
    }

    fn flattened_help(&self, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let command = format!("ollama pull {}", sources::OCR_MODEL);
        let to_copy = command.clone();
        callout(
            "Tables and formulas may be flattened",
            "This PDF was read without the OCR model, so its tables and formulas may have become plain lines of text. To read them properly, install the model in Ollama, then choose Read again.".into(),
            palette.status_warning,
            &palette,
        )
        .child(
            div()
                .flex()
                .items_center()
                .gap(r(6.))
                .mt(r(4.))
                .px(r(10.))
                .py(r(6.))
                .rounded(r(6.))
                .bg(palette.sidebar)
                .child(div().flex_1().min_w_0().font_family(crate::theme::mono_font(cx)).text_size(r(11.5)).text_color(palette.text).child(command))
                .child(
                    div()
                        .id("copy-ocr-command")
                        .size(r(24.))
                        .flex()
                        .items_center()
                        .justify_center()
                        .rounded(r(6.))
                        .cursor_pointer()
                        .hover(move |s| s.bg(palette.hover))
                        .tooltip(Tip::text("Copy the install command").build())
                        .focus_ring().on_click(cx.listener(move |_, _, _, cx| {
                            cx.write_to_clipboard(gpui_kit::ClipboardItem::new_string(to_copy.clone()))
                        }))
                        .child(icon("copy").size(13.)),
                ),
        )
        .into_any_element()
    }
}

#[derive(Clone)]
enum MenuChoice {
    Sort(SortKey),
    Language(String),
    Connection(i64),
    Model(String),
}

fn embedding_model_label(model: &ProviderModel) -> String {
    let name = model.name.clone().unwrap_or_else(|| model.id.clone());
    if model.id.starts_with(sources::RECOMMENDED_EMBEDDING_MODEL) { format!("{name} (recommended)") } else { name }
}

fn tone_color(tone: StatusTone, palette: &Palette) -> gpui_kit::Hsla {
    match tone {
        StatusTone::Ready => palette.status_completed,
        StatusTone::Running => palette.status_running,
        StatusTone::Warning => palette.status_warning,
        StatusTone::Failed => palette.status_failed,
    }
}
