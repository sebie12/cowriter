//! The window's root view: app-wide state (projects, the chat model, the
//! open project and tab, the sidebar) and the shortcuts, ported from the web
//! app's `App.tsx`. The screens render in `views/`.

use std::path::PathBuf;
use std::time::Duration;

use gpui_kit::component::input::{InputEvent, InputState};
use gpui_kit::component::window_border;
use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    AppContext as _, Context, Entity, FocusHandle, InteractiveElement, IntoElement, ModifiersChangedEvent,
    ParentElement, PathPromptOptions, Render, Styled, Subscription, Task, Window, div, px,
};

use crate::actions::*;
use crate::api::{ApiError, Client, Project, ProjectUpdate, ProviderConnection, ProviderModel, SupportedProvider};
use crate::chat_model::{self, ModelSummary};
use crate::prefs::Prefs;
use crate::theme::{self, PaletteExt, SIDEBAR_AUTO_COLLAPSE_WIDTH, UI_FONT};
use crate::ui::r;
use crate::ui::window_frame::WindowControls;
use crate::ui::{Step, step_focus};
use crate::views::project_views::{ProjectView, TabStatus};
use crate::views::settings::SettingsDialog;

/// Loading state of the project list. The server may not be up yet (the app
/// doesn't start it), so an unreachable server is retried on its own.
pub struct ProjectsState {
    pub items: Vec<Project>,
    pub loading: bool,
    pub error: Option<ApiError>,
    pub retrying: bool,
    attempt: u32,
    _retry: Option<Task<()>>,
}

impl ProjectsState {
    pub fn server_down(&self) -> bool {
        self.error.as_ref().is_some_and(ApiError::is_unreachable)
    }
}

/// Providers, connections and the active connection's models.
#[derive(Default)]
pub struct ModelState {
    pub providers: Vec<SupportedProvider>,
    pub connections: Vec<ProviderConnection>,
    pub providers_loading: bool,
    pub providers_error: Option<String>,
    /// The connection whose models are loaded.
    pub models_connection: Option<i64>,
    pub models: Vec<ProviderModel>,
    pub models_loading: bool,
    pub models_error: Option<String>,
    /// "Try again" in Settings is reloading everything.
    pub refreshing: bool,
    /// Remembered so a replaced connection keeps the same provider in use.
    last_provider: Option<String>,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum SidebarMode {
    #[default]
    Tabs,
    Files,
}

pub struct SidebarCreate {
    pub kind: crate::project_fs::EntryKind,
    pub parent: String,
    pub input: Entity<InputState>,
    pub _sub: Subscription,
}

#[derive(Default)]
pub struct SidebarState {
    /// The user's choice while the window is narrow; reset when the width
    /// class changes, so wide windows fall back to the remembered choice.
    pub narrow_choice: Option<bool>,
    pub was_narrow: Option<bool>,
    pub switcher_open: bool,
    pub help_open: bool,
    /// When the sidebar was last collapsed or expanded: its width follows for 160 ms.
    pub toggled: Option<std::time::Instant>,
    pub mode: SidebarMode,
    pub is_latex_project: bool,
    pub tree_key: Option<(String, Option<String>)>,
    pub file_tree: Vec<crate::project_fs::FileTreeNode>,
    pub file_tree_error: Option<String>,
    pub expanded_dirs: std::collections::HashSet<String>,
    pub creating: Option<SidebarCreate>,
}

pub struct CowriterApp {
    pub client: Client,
    prefs: Prefs,
    prefs_path: Option<PathBuf>,
    pub projects: ProjectsState,
    pub models: ModelState,
    pub selected: Option<String>,
    pub active_view: ProjectView,
    pub sidebar: SidebarState,
    pub new_project: Option<crate::views::project_modal::NewProjectDialog>,
    /// A title the model suggested, put into the dialog's field at the next render.
    pub pending_title: Option<(Entity<InputState>, String)>,
    pub settings: Option<SettingsDialog>,
    /// The error banner.
    pub error: Option<String>,
    pub landing_filter: Entity<InputState>,
    pub focus: FocusHandle,
    /// Set when a focused field is removed; the next render focuses the root.
    pub restore_focus: bool,
    pub chat: crate::views::chat::ChatState,
    pub docs: crate::views::documents::DocumentsState,
    pub memories: crate::views::memories::MemoriesState,
    pub citations: crate::views::citations::CitationsState,
    pub instructions: crate::views::instructions::InstructionsState,
    pub work: crate::views::work::WorkState,
    /// When the start screen last opened: its quill draws itself from then.
    pub landing_opened: Option<std::time::Instant>,
    /// Focus for whichever menu is open (`views::sidebar::menu_panel`).
    pub menu_focus: gpui_kit::FocusHandle,
    pub selection_menu_focus: gpui_kit::FocusHandle,
    pub menu_trigger_bounds: std::rc::Rc<std::cell::Cell<Option<gpui_kit::Bounds<gpui_kit::Pixels>>>>,
    /// The start screen's project list, a tab group the arrow keys move within.
    pub list_focus: gpui_kit::FocusHandle,
    /// Whether a menu was open last frame, and what had focus before it opened.
    menu_was_open: bool,
    menu_return: Option<gpui_kit::FocusHandle>,
    /// The confirm dialog that is open, if any.
    pub confirm: Option<crate::views::instructions::ConfirmKind>,
    _subscriptions: Vec<Subscription>,
}

impl CowriterApp {
    pub fn new(window: &mut Window, cx: &mut Context<Self>) -> Self {
        let prefs_path = Prefs::default_path();
        let prefs = prefs_path.as_deref().map(Prefs::load).unwrap_or_default();
        // A custom theme that can't be read shows the system's look; Appearance says why.
        let custom = match &prefs.theme {
            theme::ThemeChoice::Custom(name) => crate::custom_theme::load(name).ok(),
            _ => None,
        };
        cx.set_global(theme::ChosenTheme { choice: prefs.theme.clone(), custom });
        cx.set_global(theme::ChosenEditorTheme(prefs.editor_theme));
        theme::sync_appearance(window, cx);
        let landing_filter = cx.new(|cx| InputState::new(window, cx).placeholder("Filter"));
        let weak_app = cx.entity().downgrade();
        let key_interceptor = cx.intercept_keystrokes(move |event, window, cx| {
            let handled = weak_app
                .update(cx, |this, cx| {
                    this.handle_selection_menu_keystroke(event, window, cx)
                        || this.handle_model_menu_keystroke(event, window, cx)
                })
                .unwrap_or(false);
            if handled {
                cx.stop_propagation();
            }
        });
        let subscriptions = vec![
            cx.observe_window_appearance(window, |_, window, cx| theme::sync_appearance(window, cx)),
            cx.subscribe_in(&landing_filter, window, |this, _, event: &InputEvent, _, cx| match event {
                InputEvent::Change => cx.notify(),
                InputEvent::PressEnter { .. } => {
                    if let Some(first) = this.filtered_projects(cx).first() {
                        let id = first.id.clone();
                        this.select_project(id, cx);
                    }
                }
                _ => {}
            }),
            key_interceptor,
        ];
        let focus = cx.focus_handle();
        window.focus(&focus, cx);
        // Closing from the window manager asks first too, when instructions are unsaved.
        let app = cx.entity().downgrade();
        window.on_window_should_close(cx, move |_, cx| {
            app.update(cx, |this, cx| {
                if this.unsaved_instruction_count() == 0 {
                    this.flush_draft_save_now();
                    this.flush_latex_save_now();
                    return true;
                }
                this.confirm = Some(crate::views::instructions::ConfirmKind::CloseWindow);
                cx.notify();
                false
            })
            .unwrap_or(true)
        });
        let mut app = Self {
            client: Client::from_env(),
            prefs,
            prefs_path,
            projects: ProjectsState {
                items: Vec::new(),
                loading: true,
                error: None,
                retrying: false,
                attempt: 0,
                _retry: None,
            },
            models: ModelState::default(),
            selected: None,
            active_view: ProjectView::Work,
            sidebar: SidebarState::default(),
            new_project: None,
            pending_title: None,
            settings: None,
            error: None,
            landing_filter,
            focus,
            restore_focus: false,
            chat: crate::views::chat::ChatState::new(window, cx),
            docs: crate::views::documents::DocumentsState::new(window, cx),
            memories: crate::views::memories::MemoriesState::new(window, cx),
            citations: crate::views::citations::CitationsState::default(),
            instructions: crate::views::instructions::InstructionsState::new(window, cx),
            work: crate::views::work::WorkState::default(),
            landing_opened: None,
            // Not a Tab stop itself: focus moves from it to the menu's first item.
            menu_focus: cx.focus_handle().tab_stop(false),
            selection_menu_focus: cx.focus_handle().tab_stop(false),
            menu_trigger_bounds: std::rc::Rc::new(std::cell::Cell::new(None)),
            list_focus: cx.focus_handle().tab_stop(false),
            menu_was_open: false,
            menu_return: None,
            confirm: None,
            _subscriptions: subscriptions,
        };
        app.load_projects(cx);
        app.load_providers(cx);
        app
    }

    fn save_prefs(&self) {
        if let Some(path) = &self.prefs_path {
            self.prefs.save(path);
        }
    }

    // Projects

    fn load_projects(&mut self, cx: &mut Context<Self>) {
        self.projects._retry = None;
        let client = self.client.clone();
        let task = cx.background_executor().spawn(async move { client.list_projects() });
        cx.spawn(async move |this, cx| {
            let result = task.await;
            this.update(cx, |this, cx| this.finish_loading_projects(result, cx)).ok();
        })
        .detach();
    }

    fn finish_loading_projects(&mut self, result: Result<Vec<Project>, ApiError>, cx: &mut Context<Self>) {
        let state = &mut self.projects;
        state.loading = false;
        state.retrying = false;
        match result {
            Ok(items) => {
                state.items = items;
                state.error = None;
                state.attempt = 0;
                // The server may have just come up: providers too.
                if self.models.providers_error.is_some() {
                    self.load_providers(cx);
                }
            }
            Err(error) => {
                let unreachable = error.is_unreachable();
                state.error = Some(error);
                if unreachable {
                    // Check again on its own: 2 s, 4 s, 8 s, then every 15 s.
                    let delay = Duration::from_millis((2000u64 << state.attempt.min(3)).min(15_000));
                    state.attempt += 1;
                    let timer = cx.background_executor().timer(delay);
                    state._retry = Some(cx.spawn(async move |this, cx| {
                        timer.await;
                        this.update(cx, |this, cx| this.load_projects(cx)).ok();
                    }));
                }
            }
        }
        cx.notify();
    }

    pub fn retry_projects(&mut self, cx: &mut Context<Self>) {
        self.projects.retrying = true;
        cx.notify();
        self.load_projects(cx);
    }

    pub fn selected_project(&self) -> Option<&Project> {
        let id = self.selected.as_ref()?;
        self.projects.items.iter().find(|project| &project.id == id)
    }

    /// Projects matching the landing filter.
    pub fn filtered_projects(&self, cx: &gpui_kit::App) -> Vec<&Project> {
        let query = self.landing_filter.read(cx).value().trim().to_lowercase();
        self.projects
            .items
            .iter()
            .filter(|project| query.is_empty() || project.title.to_lowercase().contains(&query))
            .collect()
    }

    pub fn select_project(&mut self, project_id: String, cx: &mut Context<Self>) {
        self.flush_draft_save(cx);
        self.flush_latex_save(cx);
        self.selected = Some(project_id.clone());
        // Each project opens on the Work view.
        self.active_view = ProjectView::Work;
        self.new_project = None;
        self.sidebar.switcher_open = false;
        self.sidebar.help_open = false;
        self.sidebar.mode = SidebarMode::Tabs;
        self.sidebar.tree_key = None;
        self.sidebar.creating = None;
        self.error = None;
        self.chat.reset_view();
        if self.prefs.chat_stats_open {
            self.load_chat_stats(cx);
        }
        cx.notify();
        let client = self.client.clone();
        let task = cx.background_executor().spawn(async move { client.open_project(&project_id) });
        cx.spawn(async move |this, cx| {
            if let Err(error) = task.await {
                this.update(cx, |this, cx| {
                    this.error = Some(format!("Could not update the project's last-opened time: {error}"));
                    cx.notify();
                })
                .ok();
            }
        })
        .detach();
    }

    pub fn show_all_projects(&mut self, cx: &mut Context<Self>) {
        self.flush_draft_save(cx);
        self.flush_latex_save(cx);
        self.selected = None;
        self.sidebar.switcher_open = false;
        self.sidebar.creating = None;
        self.error = None;
        cx.notify();
    }

    pub fn sync_project_files(&mut self, cx: &mut Context<Self>) {
        let Some(project) = self.selected_project() else {
            self.sidebar.tree_key = None;
            self.sidebar.is_latex_project = false;
            self.sidebar.file_tree.clear();
            self.sidebar.file_tree_error = None;
            self.sidebar.mode = SidebarMode::Tabs;
            return;
        };
        let key = (project.id.clone(), project.path.clone());
        if self.sidebar.tree_key.as_ref() == Some(&key) {
            return;
        }
        let path = project.path.clone();
        self.sidebar.tree_key = Some(key);
        self.sidebar.expanded_dirs.clear();
        self.sidebar.creating = None;
        self.load_project_tree(path, cx);
    }

    pub fn refresh_project_files(&mut self, cx: &mut Context<Self>) {
        let path = self.selected_project().and_then(|p| p.path.clone());
        self.load_project_tree(path, cx);
    }

    fn load_project_tree(&mut self, path: Option<String>, cx: &mut Context<Self>) {
        let Some(root) = path.filter(|p| !p.trim().is_empty()) else {
            self.sidebar.is_latex_project = false;
            self.sidebar.file_tree.clear();
            self.sidebar.file_tree_error = None;
            self.sidebar.mode = SidebarMode::Tabs;
            return;
        };
        match crate::project_fs::list_project_tree(&root) {
            Ok(tree) => {
                let is_latex = crate::project_fs::is_latex_project(&root);
                self.sidebar.is_latex_project = is_latex;
                self.sidebar.file_tree = tree;
                self.sidebar.file_tree_error = None;
                if !is_latex {
                    self.sidebar.mode = SidebarMode::Tabs;
                }
            }
            Err(error) => {
                self.sidebar.is_latex_project = false;
                self.sidebar.file_tree.clear();
                self.sidebar.file_tree_error = Some(error);
                self.sidebar.mode = SidebarMode::Tabs;
            }
        }
        cx.notify();
    }

    pub fn start_sidebar_create(
        &mut self,
        kind: crate::project_fs::EntryKind,
        parent: String,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        let placeholder = match kind {
            crate::project_fs::EntryKind::File => "section.tex",
            crate::project_fs::EntryKind::Directory => "chapters",
        };
        let input = cx.new(|cx| InputState::new(window, cx).placeholder(placeholder));
        let sub = cx.subscribe_in(&input, window, |this, _, event: &InputEvent, window, cx| {
            if let InputEvent::PressEnter { .. } = event {
                this.submit_sidebar_create(window, cx);
            }
        });
        input.update(cx, |s, cx| s.focus(window, cx));
        self.sidebar.creating = Some(SidebarCreate { kind, parent, input, _sub: sub });
        cx.notify();
    }

    pub fn cancel_sidebar_create(&mut self, cx: &mut Context<Self>) {
        if self.sidebar.creating.take().is_some() {
            self.restore_focus = true;
            cx.notify();
        }
    }

    pub fn submit_sidebar_create(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        let Some(creating) = self.sidebar.creating.take() else { return };
        let name = creating.input.read(cx).value().trim().to_owned();
        self.restore_focus = true;
        if name.is_empty() {
            cx.notify();
            return;
        }
        let Some(root) = self.selected_project().and_then(|p| p.path.clone()) else {
            cx.notify();
            return;
        };
        let rel = if creating.parent.is_empty() { name } else { format!("{}/{name}", creating.parent) };
        let result = match creating.kind {
            crate::project_fs::EntryKind::File => crate::project_fs::create_project_file(&root, &rel),
            crate::project_fs::EntryKind::Directory => crate::project_fs::create_project_dir(&root, &rel),
        };
        match result {
            Ok(()) => {
                if !creating.parent.is_empty() {
                    self.sidebar.expanded_dirs.insert(creating.parent);
                }
                self.refresh_project_files(cx);
                if creating.kind == crate::project_fs::EntryKind::File {
                    self.open_latex_file(rel, window, cx);
                } else {
                    self.sidebar.expanded_dirs.insert(rel);
                }
            }
            Err(error) => {
                self.error = Some(error);
            }
        }
        cx.notify();
    }

    pub fn delete_project_entry_now(&mut self, relative_path: &str, window: &mut Window, cx: &mut Context<Self>) {
        let Some(root) = self.selected_project().and_then(|p| p.path.clone()) else { return };
        match crate::project_fs::delete_project_entry(&root, relative_path) {
            Ok(()) => {
                self.refresh_project_files(cx);
                self.handle_latex_entry_deleted(relative_path, window, cx);
            }
            Err(error) => {
                self.error = Some(error);
            }
        }
        cx.notify();
    }

    pub fn replace_project(&mut self, project: Project, cx: &mut Context<Self>) {
        if let Some(slot) = self.projects.items.iter_mut().find(|item| item.id == project.id) {
            *slot = project;
        }
        cx.notify();
    }

    /// Asks for the missing folder's new location and saves it.
    pub fn locate_folder(&mut self, cx: &mut Context<Self>) {
        let Some(project_id) = self.selected.clone() else { return };
        self.sidebar.switcher_open = false;
        let paths = cx.prompt_for_paths(PathPromptOptions {
            files: false,
            directories: true,
            multiple: false,
            prompt: Some("Choose a folder for this project".into()),
        });
        let client = self.client.clone();
        cx.spawn(async move |this, cx| {
            let Ok(Ok(Some(paths))) = paths.await else { return };
            let Some(folder) = paths.into_iter().next() else { return };
            let update = ProjectUpdate { path: Some(folder.to_string_lossy().into_owned()), ..Default::default() };
            let result = cx.background_spawn(async move { client.update_project(&project_id, &update) }).await;
            this.update(cx, |this, cx| match result {
                Ok(project) => {
                    this.replace_project(project, cx);
                    this.sidebar.tree_key = None;
                    this.sync_project_files(cx);
                }
                Err(error) => {
                    this.error = Some(format!("Could not change the project's folder: {error}"));
                    cx.notify();
                }
            })
            .ok();
        })
        .detach();
    }

    // Chat model

    fn load_providers(&mut self, cx: &mut Context<Self>) {
        self.models.providers_loading = true;
        let client = self.client.clone();
        let task = cx
            .background_executor()
            .spawn(async move { Ok::<_, ApiError>((client.list_providers()?, client.list_provider_connections()?)) });
        cx.spawn(async move |this, cx| {
            let result = task.await;
            this.update(cx, |this, cx| {
                this.models.providers_loading = false;
                this.models.refreshing = false;
                match result {
                    Ok((providers, connections)) => {
                        this.models.providers = providers;
                        this.models.providers_error = None;
                        this.set_connections(connections, cx);
                    }
                    Err(error) => this.models.providers_error = Some(error.to_string()),
                }
                cx.notify();
            })
            .ok();
        })
        .detach();
    }

    /// "Try again" in Settings: providers, connections and the model list.
    pub fn refresh_ai_settings(&mut self, cx: &mut Context<Self>) {
        self.models.refreshing = true;
        self.models.models_connection = None;
        cx.notify();
        self.load_providers(cx);
    }

    /// New connections from the server (after loading, connecting or
    /// disconnecting); the model list reloads too, since a changed server
    /// address may offer other models.
    pub fn set_connections(&mut self, connections: Vec<ProviderConnection>, cx: &mut Context<Self>) {
        self.models.connections = connections;
        self.models.models_connection = None;
        self.reconcile_connection(cx);
        cx.notify();
    }

    /// The user chose where the AI runs.
    pub fn select_connection(&mut self, connection_id: i64, cx: &mut Context<Self>) {
        if self.prefs.active_connection_id == Some(connection_id) {
            return;
        }
        self.prefs.active_connection_id = Some(connection_id);
        self.save_prefs();
        self.reconcile_connection(cx);
        cx.notify();
    }

    pub fn select_model(&mut self, model_id: String, cx: &mut Context<Self>) {
        let Some(connection_id) = self.prefs.active_connection_id else { return };
        self.prefs.model_by_connection_id.insert(connection_id.to_string(), model_id);
        self.save_prefs();
        cx.notify();
    }

    /// The chosen model id of the active connection.
    pub fn selected_model_id(&self) -> Option<&str> {
        let id = self.prefs.active_connection_id?;
        self.prefs.model_by_connection_id.get(&id.to_string()).map(String::as_str)
    }

    pub fn zoom_level(&self) -> f32 {
        self.prefs.zoom
    }

    pub fn active_connection_id(&self) -> Option<i64> {
        self.prefs.active_connection_id
    }

    /// Picks the active connection and loads its models when it changed.
    fn reconcile_connection(&mut self, cx: &mut Context<Self>) {
        let connected = chat_model::chat_connections(&self.models.providers, &self.models.connections);
        let chosen = chat_model::choose_connection(
            self.prefs.active_connection_id,
            &connected,
            self.models.last_provider.as_deref(),
        );
        if chosen != self.prefs.active_connection_id {
            self.prefs.active_connection_id = chosen;
            self.save_prefs();
        }
        // Remembered so a replaced connection (a new key) keeps its provider.
        if let Some(connection) = connected.iter().find(|c| Some(c.id) == chosen) {
            self.models.last_provider = Some(connection.provider_id.clone());
        }
        match chosen {
            Some(id) if self.models.models_connection != Some(id) => self.load_models(id, cx),
            Some(_) => {}
            None => {
                self.models.models.clear();
                self.models.models_connection = None;
                self.models.models_loading = false;
                self.models.models_error = None;
            }
        }
    }

    fn load_models(&mut self, connection_id: i64, cx: &mut Context<Self>) {
        self.models.models.clear();
        self.models.models_connection = None;
        self.models.models_loading = true;
        self.models.models_error = None;
        let client = self.client.clone();
        let task = cx.background_executor().spawn(async move { client.list_models(connection_id) });
        cx.spawn(async move |this, cx| {
            let result = task.await;
            this.update(cx, |this, cx| {
                // A newer choice of connection makes this answer stale.
                if this.prefs.active_connection_id != Some(connection_id) {
                    return;
                }
                this.models.models_loading = false;
                match result {
                    Ok(models) => {
                        let key = connection_id.to_string();
                        let saved = this.prefs.model_by_connection_id.get(&key).map(String::as_str);
                        if let Some(model) = chat_model::choose_model(&models, saved) {
                            this.prefs.model_by_connection_id.insert(key, model);
                            this.save_prefs();
                        }
                        this.models.models = models;
                        this.models.models_connection = Some(connection_id);
                    }
                    Err(error) => this.models.models_error = Some(error.to_string()),
                }
                cx.notify();
            })
            .ok();
        })
        .detach();
    }

    pub fn active_connection(&self) -> Option<&ProviderConnection> {
        let id = self.prefs.active_connection_id?;
        self.models.connections.iter().find(|connection| connection.id == id)
    }

    /// The chosen model, once its connection's models are loaded.
    pub fn model_summary(&self) -> Option<ModelSummary> {
        let connection = self.active_connection()?;
        if self.models.models_connection != Some(connection.id) {
            return None;
        }
        let model_id = self.prefs.model_by_connection_id.get(&connection.id.to_string())?;
        self.models
            .models
            .iter()
            .any(|model| &model.id == model_id)
            .then(|| ModelSummary::new(connection, model_id, &self.models.models))
    }

    pub fn model_loading(&self) -> bool {
        self.models.providers_loading || self.models.models_loading
    }

    // Sidebar, tabs and screens

    /// Below 900px the sidebar collapses until the user opens it again.
    pub fn sidebar_collapsed(&mut self, window: &Window) -> bool {
        let narrow = window.viewport_size().width < SIDEBAR_AUTO_COLLAPSE_WIDTH;
        if self.sidebar.was_narrow != Some(narrow) {
            self.sidebar.was_narrow = Some(narrow);
            self.sidebar.narrow_choice = None;
        }
        if narrow { self.sidebar.narrow_choice.unwrap_or(true) } else { self.prefs.sidebar_collapsed }
    }

    pub fn toggle_sidebar(&mut self, window: &Window, cx: &mut Context<Self>) {
        let collapsed = self.sidebar_collapsed(window);
        if self.sidebar.was_narrow == Some(true) {
            self.sidebar.narrow_choice = Some(!collapsed);
        } else {
            self.prefs.sidebar_collapsed = !collapsed;
            self.save_prefs();
        }
        self.sidebar.toggled = Some(std::time::Instant::now());
        cx.notify();
    }

    pub fn select_view(&mut self, view: ProjectView, cx: &mut Context<Self>) {
        // Memories reload each time the tab opens, so ones the chat saved appear.
        if view == ProjectView::Memories && self.active_view != view {
            self.load_memories(cx);
        }
        // So are citations: the Work tab and an essay import add them.
        if view == ProjectView::Citations && self.active_view != view {
            self.load_citations(cx);
        }
        self.active_view = view;
        cx.notify();
    }

    /// Live work behind each tab. Filled in as the tabs are ported.
    pub fn tab_status(&self, view: ProjectView) -> Option<TabStatus> {
        match view {
            ProjectView::Work => self.latex_tab_status(),
            ProjectView::Chat => self.chat_tab_status(),
            ProjectView::Documents => self.documents_tab_status(),
            ProjectView::Instructions => self.instructions_tab_status(),
            _ => None,
        }
    }

    pub fn chat_stats_open(&self) -> bool {
        self.prefs.chat_stats_open
    }

    pub fn set_chat_stats_open(&mut self, open: bool) {
        self.prefs.chat_stats_open = open;
        self.save_prefs();
    }

    pub fn close_settings(&mut self, cx: &mut Context<Self>) {
        self.settings = None;
        self.restore_focus = true;
        cx.notify();
    }

    pub fn open_settings(&mut self, cx: &mut Context<Self>) {
        self.settings = Some(SettingsDialog::default());
        self.sidebar.switcher_open = false;
        self.sidebar.help_open = false;
        cx.notify();
    }

    pub fn theme_choice(&self) -> &theme::ThemeChoice {
        &self.prefs.theme
    }

    pub fn editor_theme_choice(&self) -> theme::EditorThemeChoice {
        self.prefs.editor_theme
    }

    pub fn set_editor_theme(&mut self, choice: theme::EditorThemeChoice, window: &mut Window, cx: &mut Context<Self>) {
        self.prefs.editor_theme = choice;
        self.save_prefs();
        cx.set_global(theme::ChosenEditorTheme(choice));
        theme::sync_appearance(window, cx);
        cx.notify();
    }

    /// Switches the theme and remembers it. A custom theme is read first: one
    /// that can't be read is not chosen, and the reason comes back.
    pub fn set_theme(
        &mut self,
        choice: theme::ThemeChoice,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) -> Result<(), String> {
        let custom = match &choice {
            theme::ThemeChoice::Custom(name) => Some(crate::custom_theme::load(name)?),
            _ => None,
        };
        self.prefs.theme = choice.clone();
        self.save_prefs();
        cx.set_global(theme::ChosenTheme { choice, custom });
        theme::sync_appearance(window, cx);
        cx.notify();
        Ok(())
    }

    fn zoom(&mut self, direction: i8, cx: &mut Context<Self>) {
        self.prefs.zoom = Prefs::zoom_step(self.prefs.zoom, direction);
        self.save_prefs();
        cx.notify();
    }

    fn dismiss(&mut self, window: &Window, cx: &mut Context<Self>) {
        if self.cancel_confirm(cx) {
            return;
        }
        if let Some(settings) = &mut self.settings {
            // The connect panel closes first, then Settings.
            if settings.panel.is_some() {
                settings.panel = None;
            } else {
                self.settings = None;
            }
            self.restore_focus = true;
        } else if self.sidebar.creating.is_some() {
            self.cancel_sidebar_create(cx);
            return;
        } else if self.sidebar.switcher_open || self.sidebar.help_open {
            self.sidebar.switcher_open = false;
            self.sidebar.help_open = false;
        } else if self.dismiss_new_project(cx) {
            return;
        } else if self.instructions.menu_open() {
            self.instructions.close_menu();
        } else if self.work.menu_open() {
            self.work.close_menu();
        } else if self.work_has_selection_menu() {
            self.close_selection_menu(cx);
            return;
        } else if self.active_view == ProjectView::Memories && self.dismiss_memory_form(window, cx) {
            return;
        } else if self.docs_menu_open() {
            self.close_docs_menu();
        } else if self.close_source(cx) {
            self.restore_focus = true;
        } else {
            return;
        }
        cx.notify();
    }

    fn any_menu_open(&self) -> bool {
        self.sidebar.switcher_open
            || self.sidebar.help_open
            || self.instructions.menu_open()
            || self.work.menu_open()
            || self.docs_menu_open()
    }

    fn close_menus(&mut self) {
        self.sidebar.switcher_open = false;
        self.sidebar.help_open = false;
        self.instructions.close_menu();
        self.work.close_menu();
        self.close_docs_menu();
        self.menu_trigger_bounds.set(None);
    }

    /// A menu that opens takes focus, on its first item; one that closes gives
    /// it back to the control that opened it (`ui/Popover.tsx`).
    fn sync_menu_focus(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        let open = self.any_menu_open();
        if open == self.menu_was_open {
            return;
        }
        self.menu_was_open = open;
        if open {
            self.menu_return = window.focused(cx);
            let menu = self.menu_focus.clone();
            window.focus(&menu, cx);
            // The items are tab stops once this frame is drawn.
            cx.defer_in(window, move |_, window, cx| {
                if menu.is_focused(window) {
                    window.focus_next(cx);
                }
            });
        } else if let Some(previous) = self.menu_return.take() {
            // Only when focus was in the menu: an item may have focused something else.
            if window.focused(cx).is_none() || self.menu_focus.contains_focused(window, cx) {
                window.focus(&previous, cx);
            }
        }
    }

    fn register_actions(&self, root: gpui_kit::Div, cx: &mut Context<Self>) -> gpui_kit::Div {
        // Shortcuts that open screens work on the start screen too, but not
        // while a dialog is open; tab shortcuts need an open project.
        let in_project = |this: &Self| this.selected.is_some() && this.new_project.is_none() && this.settings.is_none();
        root.key_context(ROOT_CONTEXT)
            .on_action(cx.listener(|this, _: &NewProject, window, cx| {
                if this.confirm.is_none() {
                    this.open_new_project(window, cx);
                }
            }))
            .on_action(cx.listener(|this, _: &OpenSettings, _, cx| {
                if this.new_project.is_none() {
                    this.open_settings(cx);
                }
            }))
            .on_action(cx.listener(move |this, _: &ToggleSidebar, window, cx| {
                if in_project(this) {
                    this.toggle_sidebar(window, cx);
                }
            }))
            .on_action(cx.listener(move |this, _: &ShowWork, _, cx| {
                if in_project(this) {
                    this.select_view(ProjectView::Work, cx);
                }
            }))
            .on_action(cx.listener(move |this, _: &ShowDocuments, _, cx| {
                if in_project(this) {
                    this.select_view(ProjectView::Documents, cx);
                }
            }))
            .on_action(cx.listener(move |this, _: &ShowChat, _, cx| {
                if in_project(this) {
                    this.select_view(ProjectView::Chat, cx);
                }
            }))
            .on_action(cx.listener(move |this, _: &ShowMemories, _, cx| {
                if in_project(this) {
                    this.select_view(ProjectView::Memories, cx);
                }
            }))
            .on_action(cx.listener(move |this, _: &ShowInstructions, _, cx| {
                if in_project(this) {
                    this.select_view(ProjectView::Instructions, cx);
                }
            }))
            .on_action(cx.listener(move |this, _: &ShowCitations, _, cx| {
                if in_project(this) {
                    this.select_view(ProjectView::Citations, cx);
                }
            }))
            .on_action(cx.listener(move |this, _: &SaveInstructions, window, cx| {
                if in_project(this) && this.confirm.is_none() {
                    if this.active_view == ProjectView::Instructions {
                        this.request_save_instructions(window, cx);
                    } else if this.active_view == ProjectView::Work && this.sidebar.is_latex_project {
                        this.flush_latex_save(cx);
                    }
                }
            }))
            .on_action(cx.listener(move |this, _: &AddSources, _, cx| {
                if in_project(this) && this.active_view == ProjectView::Documents {
                    this.add_sources(cx);
                }
            }))
            // "/" filters the sources, when no field has focus.
            .on_key_down(cx.listener(move |this, event: &gpui_kit::KeyDownEvent, window, cx| {
                let slash = event.keystroke.key_char.as_deref() == Some("/") || event.keystroke.key == "/";
                if slash
                    && !event.keystroke.modifiers.control
                    && !event.keystroke.modifiers.platform
                    && !event.keystroke.modifiers.alt
                    && in_project(this)
                    && this.active_view == ProjectView::Documents
                    && this.focus.is_focused(window)
                {
                    this.docs.filter.update(cx, |s, cx| s.focus(window, cx));
                    cx.stop_propagation();
                }
            }))
            .on_action(cx.listener(|this, _: &ZoomIn, _, cx| this.zoom(1, cx)))
            .on_action(cx.listener(|this, _: &ZoomOut, _, cx| this.zoom(-1, cx)))
            .on_action(cx.listener(|this, _: &ZoomReset, _, cx| this.zoom(0, cx)))
            .on_action(cx.listener(|this, _: &Dismiss, window, cx| this.dismiss(window, cx)))
            .on_action(cx.listener(|_, _: &FocusNext, window, cx| window.focus_next(cx)))
            .on_action(cx.listener(|_, _: &FocusPrev, window, cx| window.focus_prev(cx)))
            .on_action(
                cx.listener(|this, _: &MenuNext, window, cx| {
                    step_focus(&this.menu_focus, Step::Next, true, window, cx)
                }),
            )
            .on_action(
                cx.listener(|this, _: &MenuPrev, window, cx| {
                    step_focus(&this.menu_focus, Step::Prev, true, window, cx)
                }),
            )
            .on_action(cx.listener(|this, _: &MenuFirst, window, cx| {
                step_focus(&this.menu_focus, Step::First, true, window, cx)
            }))
            .on_action(
                cx.listener(|this, _: &MenuLast, window, cx| {
                    step_focus(&this.menu_focus, Step::Last, true, window, cx)
                }),
            )
            .on_action(cx.listener(|this, _: &MenuLeave, _, cx| {
                this.close_menus();
                cx.notify();
            }))
    }
}

impl Render for CowriterApp {
    fn render(&mut self, window: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        window.set_rem_size(px(16. * self.prefs.zoom));
        // When a focused field goes away (a closed panel), shortcuts and Escape
        // still need a focused element to start from.
        if std::mem::take(&mut self.restore_focus) {
            window.focus(&self.focus, cx);
        }
        self.sync_menu_focus(window, cx);
        // The open project's sources load whatever the tab: the sidebar and chat cards use them.
        if self.docs.project_id() != self.selected.as_deref() {
            self.load_documents(window, cx);
        }
        // So do its citations: the Work tab numbers new ones after them.
        if self.citations.project_id() != self.selected.as_deref() {
            self.load_citations(cx);
        }
        self.sync_project_files(cx);
        let palette = *cx.palette();
        let body = if self.selected_project().is_some() {
            self.landing_opened = None;
            div().size_full().flex().child(self.render_sidebar(window, cx)).child(self.render_workspace(window, cx))
        } else {
            self.landing_opened.get_or_insert_with(std::time::Instant::now);
            div().size_full().flex().child(self.render_landing(window, cx))
        };

        let root = div()
            .track_focus(&self.focus)
            .relative()
            .size_full()
            .flex()
            .bg(palette.bg)
            .text_color(palette.text)
            .font_family(UI_FONT)
            .text_size(r(13.))
            .child(body)
            .child(WindowControls::new().on_close({
                let app = cx.entity().downgrade();
                move |window, cx| {
                    app.update(cx, |this, cx| this.request_close(window, cx)).ok();
                }
            }))
            .when(self.new_project.is_some(), |this| this.child(self.render_new_project(window, cx)))
            .when(self.settings.is_some(), |this| this.child(self.render_settings(window, cx)))
            .children(self.render_confirm(cx));
        div()
            .size_full()
            .on_modifiers_changed(cx.listener(|this, event: &ModifiersChangedEvent, window, cx| {
                this.with_latex_editor(cx, |ed, cx| ed.sync_modifiers(event.modifiers, window, cx));
            }))
            .child(window_border().child(self.register_actions(root, cx)))
    }
}
