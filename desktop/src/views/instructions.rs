//! The Instructions tab (`components/instructions/InstructionsTab.tsx`,
//! `projects/ProjectContextFields.tsx`): the project's title and writing
//! context and, under "Advanced settings", the chat's prompt sections.
//!
//! Unsaved edits are kept per project in `InstructionsState::drafts`, outside
//! the fields, so they survive switching tabs and projects; the sidebar marks
//! them, and closing the window asks first. The fields show the draft over
//! what is saved, so changes made elsewhere (the chat renaming the project)
//! appear in fields the user hasn't touched.

use std::collections::{HashMap, HashSet};
use std::rc::Rc;

use gpui_kit::AnimationExt as _;
use gpui_kit::component::input::{Input, InputEvent, InputState, Textarea, TextareaState};
use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    AnyElement, AppContext as _, Context, Div, ElementId, Entity, FontWeight, InteractiveElement, IntoElement,
    ParentElement, SharedString, StatefulInteractiveElement, Styled, Subscription, Window, anchored, deferred, div, px,
};

use crate::api::{Project, PromptSection};
use crate::app::CowriterApp;
use crate::instructions::{
    self as rules, Draft, MAX_ADDITIONAL_INSTRUCTIONS_LENGTH, MAX_SECTION_LENGTH, MAX_TITLE_LENGTH, SettingField,
};
use crate::theme::{Palette, PaletteExt, RADIUS_CONTROL, RADIUS_MD, mono_font};
use crate::ui::FocusRing as _;
use crate::ui::{fade, icon, r};
use crate::views::controls::{
    Confirm, bullets, character_count, confirm_dialog, dropdown_button, field_hint, link_button,
};
use crate::views::memories::error_box;
use crate::views::project_views::{TabStatus, TabTone};
use crate::views::settings::{ButtonKind, button};
use crate::views::sidebar::{menu_bounds_probe, menu_header, menu_item, menu_panel, menu_scroll_list, point_in_bounds};

/// What the last save changed, so "Saved" can say where it applies.
#[derive(Clone, Copy, PartialEq, Eq)]
enum Saved {
    Chat,
    Both,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Menu {
    Copy,
    Setting(SettingField),
}

/// Which form's writing settings a field belongs to.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SettingsForm {
    Instructions,
    NewProject,
}

/// A question waiting for an answer in a confirm dialog.
#[derive(Clone, Debug, PartialEq)]
pub enum ConfirmKind {
    RestoreDefaults,
    /// Edited sections that stop naming tools: (section label, tools).
    DroppedTools(Vec<(String, Vec<String>)>),
    CloseWindow,
    DeleteProjectFile(String),
}

pub struct InstructionsState {
    drafts: HashMap<String, Draft>,
    sections: Option<Vec<PromptSection>>,
    sections_error: Option<String>,
    sections_loading: bool,
    advanced_open: bool,
    /// Sections whose raw text is shown; the rest show a plain summary.
    raw_open: HashSet<String>,
    saving: bool,
    error: Option<String>,
    /// Problems with the title, shown under it rather than in the footer.
    title_error: Option<String>,
    saved: Option<Saved>,
    /// The project the unsaved edits were copied from.
    copied_from: Option<String>,
    copy_error: Option<String>,
    menu: Option<Menu>,
    /// The project the tab last showed; its messages reset on a switch.
    shown_project: Option<String>,
    title_input: Entity<InputState>,
    additional_input: Entity<TextareaState>,
    section_inputs: HashMap<String, Entity<TextareaState>>,
    _subscriptions: Vec<Subscription>,
}

impl InstructionsState {
    pub fn new(window: &mut Window, cx: &mut Context<CowriterApp>) -> Self {
        let title_input = cx.new(|cx| InputState::new(window, cx));
        let additional_input = cx.new(|cx| {
            TextareaState::new(window, cx)
                .auto_grow(3, 14)
                .placeholder("Citation expectations, structural preferences, or other writing rules")
        });
        let subscriptions = vec![
            cx.subscribe_in(&title_input, window, |this, input, event: &InputEvent, _, cx| {
                if matches!(event, InputEvent::Change) {
                    let value = input.read(cx).value().to_string();
                    this.instructions.title_error = None;
                    this.edit_draft(cx, |draft, _| draft.title = Some(value));
                }
            }),
            cx.subscribe_in(&additional_input, window, |this, input, event: &InputEvent, _, cx| {
                if matches!(event, InputEvent::Change) {
                    let value = input.read(cx).value().to_string();
                    this.edit_draft(cx, |draft, project| {
                        let mut settings = rules::shown_settings(draft, project);
                        settings.additional_instructions = value;
                        draft.settings = Some(settings);
                    });
                }
            }),
        ];
        Self {
            drafts: HashMap::new(),
            sections: None,
            sections_error: None,
            sections_loading: false,
            advanced_open: false,
            raw_open: HashSet::new(),
            saving: false,
            error: None,
            title_error: None,
            saved: None,
            copied_from: None,
            copy_error: None,
            menu: None,
            shown_project: None,
            title_input,
            additional_input,
            section_inputs: HashMap::new(),
            _subscriptions: subscriptions,
        }
    }

    pub fn menu_open(&self) -> bool {
        self.menu.is_some()
    }

    pub fn close_menu(&mut self) {
        self.menu = None;
    }
}

impl CowriterApp {
    fn draft(&self) -> Draft {
        self.selected.as_ref().and_then(|id| self.instructions.drafts.get(id)).cloned().unwrap_or_default()
    }

    /// Changes the open project's unsaved edits. Any edit replaces the last "Saved".
    fn edit_draft(&mut self, cx: &mut Context<Self>, change: impl FnOnce(&mut Draft, &Project)) {
        let Some(project) = self.selected_project().cloned() else { return };
        let draft = self.instructions.drafts.entry(project.id.clone()).or_default();
        change(draft, &project);
        self.instructions.saved = None;
        cx.notify();
    }

    fn settings_menu(&self, form: SettingsForm) -> Option<SettingField> {
        match form {
            SettingsForm::Instructions => match self.instructions.menu {
                Some(Menu::Setting(field)) => Some(field),
                _ => None,
            },
            SettingsForm::NewProject => self.new_project.as_ref().and_then(|dialog| dialog.menu),
        }
    }

    fn set_settings_menu(&mut self, form: SettingsForm, field: Option<SettingField>) {
        match form {
            SettingsForm::Instructions => self.instructions.menu = field.map(Menu::Setting),
            SettingsForm::NewProject => {
                if let Some(dialog) = &mut self.new_project {
                    dialog.menu = field;
                }
            }
        }
    }

    fn choose_setting(&mut self, form: SettingsForm, field: SettingField, value: &str, cx: &mut Context<Self>) {
        match form {
            SettingsForm::Instructions => self.edit_draft(cx, |draft, project| {
                let mut settings = rules::shown_settings(draft, project);
                field.set(&mut settings, value);
                draft.settings = Some(settings);
            }),
            SettingsForm::NewProject => {
                if let Some(dialog) = &mut self.new_project {
                    field.set(&mut dialog.settings, value);
                }
                cx.notify();
            }
        }
    }

    /// Whether a project has edits that would be lost.
    fn draft_is_dirty(&self, project: &Project) -> bool {
        self.instructions
            .drafts
            .get(&project.id)
            .is_some_and(|draft| rules::changes(draft, project, self.instructions.sections.as_deref()).any())
    }

    /// Projects with unsaved instructions, for the close confirm.
    pub fn unsaved_instruction_count(&self) -> usize {
        self.projects.items.iter().filter(|project| self.draft_is_dirty(project)).count()
    }

    pub fn instructions_tab_status(&self) -> Option<TabStatus> {
        let project = self.selected_project()?;
        self.draft_is_dirty(project).then(|| TabStatus {
            tone: TabTone::Unsaved,
            count: None,
            label: "unsaved changes".into(),
        })
    }

    fn load_prompt_sections(&mut self, cx: &mut Context<Self>, then_copy: Option<String>) {
        if self.instructions.sections_loading {
            return;
        }
        self.instructions.sections_loading = true;
        let client = self.client.clone();
        let task = cx.background_spawn(async move { client.list_prompt_sections() });
        cx.spawn(async move |this, cx| {
            let result = task.await;
            this.update(cx, |this, cx| {
                this.instructions.sections_loading = false;
                match result {
                    Ok(sections) => {
                        this.instructions.sections = Some(sections);
                        this.instructions.sections_error = None;
                        if let Some(source) = then_copy {
                            this.copy_instructions_from(source, cx);
                        }
                    }
                    Err(error) => match then_copy.and_then(|id| this.project_title(&id)) {
                        Some(title) => {
                            this.instructions.copy_error = Some(format!("Couldn’t copy from “{title}”. {error}"))
                        }
                        None => this.instructions.sections_error = Some(error.to_string()),
                    },
                }
                cx.notify();
            })
            .ok();
        })
        .detach();
    }

    fn project_title(&self, project_id: &str) -> Option<String> {
        self.projects.items.iter().find(|p| p.id == project_id).map(|p| p.title.clone())
    }

    /// A field for each prompt section, once they are loaded.
    fn ensure_section_inputs(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        let Some(sections) = self.instructions.sections.clone() else { return };
        for section in sections {
            if self.instructions.section_inputs.contains_key(&section.key) {
                continue;
            }
            let input = cx.new(|cx| TextareaState::new(window, cx).auto_grow(4, 24));
            let key = section.key.clone();
            let subscription = cx.subscribe_in(&input, window, move |this, input, event: &InputEvent, _, cx| {
                if matches!(event, InputEvent::Change) {
                    let value = input.read(cx).value().to_string();
                    let key = key.clone();
                    this.edit_draft(cx, |draft, _| {
                        draft.sections.insert(key, value);
                    });
                }
            });
            self.instructions._subscriptions.push(subscription);
            self.instructions.section_inputs.insert(section.key, input);
        }
    }

    /// Puts the draft over the saved values into the fields, where they differ.
    fn sync_instruction_fields(
        &mut self,
        project: &Project,
        draft: &Draft,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        fn sync<T: 'static>(
            input: &Entity<T>,
            value: &str,
            current: impl Fn(&T) -> String,
            set: impl FnOnce(&mut T, String, &mut Window, &mut Context<T>),
            window: &mut Window,
            cx: &mut Context<CowriterApp>,
        ) {
            if current(input.read(cx)) != value {
                let value = value.to_owned();
                input.update(cx, |state, cx| set(state, value, window, cx));
            }
        }
        let title = draft.title.clone().unwrap_or_else(|| project.title.clone());
        sync(
            &self.instructions.title_input,
            &title,
            |s: &InputState| s.value().to_string(),
            |s, v, w, cx| s.set_value(v, w, cx),
            window,
            cx,
        );
        let additional = rules::shown_settings(draft, project).additional_instructions;
        sync(
            &self.instructions.additional_input,
            &additional,
            |s: &TextareaState| s.value().to_string(),
            |s, v, w, cx| s.set_value(v, w, cx),
            window,
            cx,
        );
        for section in self.instructions.sections.clone().unwrap_or_default() {
            let Some(input) = self.instructions.section_inputs.get(&section.key).cloned() else { continue };
            let text = rules::section_text(draft, project, &section).to_owned();
            sync(
                &input,
                &text,
                |s: &TextareaState| s.value().to_string(),
                |s, v, w, cx| s.set_value(v, w, cx),
                window,
                cx,
            );
        }
    }

    // Copying and restoring only change the unsaved edits: Discard takes them back.

    fn copy_instructions_from(&mut self, source_id: String, cx: &mut Context<Self>) {
        self.instructions.menu = None;
        self.instructions.copy_error = None;
        let Some(source) = self.projects.items.iter().find(|p| p.id == source_id).cloned() else { return };
        let Some(sections) = self.instructions.sections.clone() else {
            self.load_prompt_sections(cx, Some(source_id));
            return;
        };
        let (settings, texts) = rules::copy_from(&source, &sections);
        self.edit_draft(cx, |draft, _| {
            draft.settings = Some(settings);
            draft.sections = texts;
        });
        self.instructions.copied_from = Some(rules::short_title(&source.title));
    }

    fn custom_sections(&self) -> Vec<PromptSection> {
        let Some(project) = self.selected_project() else { return Vec::new() };
        let draft = self.draft();
        self.instructions
            .sections
            .iter()
            .flatten()
            .filter(|section| rules::is_custom(&draft, project, section))
            .cloned()
            .collect()
    }

    fn restore_default_sections(&mut self, cx: &mut Context<Self>) {
        let custom = self.custom_sections();
        self.edit_draft(cx, |draft, _| {
            for section in custom {
                draft.sections.insert(section.key, section.default_text);
            }
        });
    }

    fn discard_instructions(&mut self, cx: &mut Context<Self>) {
        if let Some(id) = &self.selected {
            self.instructions.drafts.remove(id);
        }
        let state = &mut self.instructions;
        state.copied_from = None;
        state.copy_error = None;
        state.error = None;
        state.title_error = None;
        cx.notify();
    }

    fn can_save_instructions(&self) -> bool {
        let Some(project) = self.selected_project() else { return false };
        let draft = self.draft();
        let sections = self.instructions.sections.as_deref();
        !self.instructions.saving
            && rules::changes(&draft, project, sections).any()
            && rules::too_long(&draft, project, sections).is_empty()
    }

    /// Save, or Ctrl/Cmd+S: asks first when the edits drop tool instructions.
    pub fn request_save_instructions(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        if !self.can_save_instructions() {
            return;
        }
        let Some(project) = self.selected_project().cloned() else { return };
        let draft = self.draft();
        if draft.title.as_deref().unwrap_or(&project.title).trim().is_empty() {
            self.instructions.title_error = Some("Enter a title. It can't be empty.".into());
            self.instructions.title_input.update(cx, |s, cx| s.focus(window, cx));
            cx.notify();
            return;
        }
        let sections = self.instructions.sections.clone().unwrap_or_default();
        let changed = rules::changes(&draft, &project, Some(&sections)).sections;
        let dropped = rules::dropped_by_edits(&draft, &project, &sections, &changed);
        if dropped.is_empty() {
            self.save_instructions(cx);
        } else {
            self.confirm = Some(ConfirmKind::DroppedTools(dropped));
            cx.notify();
        }
    }

    fn save_instructions(&mut self, cx: &mut Context<Self>) {
        let Some(project) = self.selected_project().cloned() else { return };
        let draft = self.draft();
        let changes = rules::changes(&draft, &project, self.instructions.sections.as_deref());
        let update = rules::update_for(&draft, &project, &changes);
        let state = &mut self.instructions;
        state.saving = true;
        state.error = None;
        cx.notify();
        let client = self.client.clone();
        let project_id = project.id.clone();
        let task = cx.background_spawn(async move { client.update_project(&project_id, &update) });
        cx.spawn(async move |this, cx| {
            let result = task.await;
            this.update(cx, |this, cx| {
                this.instructions.saving = false;
                match result {
                    Ok(updated) => {
                        this.instructions.drafts.remove(&updated.id);
                        this.instructions.copied_from = None;
                        this.instructions.saved =
                            Some(if changes.title || changes.settings { Saved::Both } else { Saved::Chat });
                        this.replace_project(updated, cx);
                    }
                    Err(error) => {
                        let message = error.to_string();
                        // The backend's duplicate-name error belongs to the title.
                        if changes.title && mentions_name(&message) {
                            this.instructions.title_error =
                                Some("Another project already has this title. Choose a different one.".into());
                        } else {
                            this.instructions.error =
                                Some(if message.is_empty() { "Could not save the changes.".into() } else { message });
                        }
                    }
                }
                cx.notify();
            })
            .ok();
        })
        .detach();
    }

    /// Closing the window asks first when instructions are unsaved.
    pub fn request_close(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        if self.unsaved_instruction_count() > 0 {
            self.confirm = Some(ConfirmKind::CloseWindow);
            cx.notify();
        } else {
            self.flush_draft_save_now();
            self.flush_latex_save_now();
            window.remove_window();
        }
    }

    pub fn render_instructions(&mut self, window: &mut Window, cx: &mut Context<Self>) -> AnyElement {
        let Some(project) = self.selected_project().cloned() else { return div().into_any_element() };
        if self.instructions.shown_project.as_deref() != Some(project.id.as_str()) {
            let state = &mut self.instructions;
            state.shown_project = Some(project.id.clone());
            state.error = None;
            state.title_error = None;
            state.saved = None;
            state.raw_open.clear();
            state.copied_from = None;
            state.copy_error = None;
            state.menu = None;
        }
        let draft = self.draft();
        // Sections are needed once the advanced settings open, or to check edits kept from earlier.
        let state = &self.instructions;
        if (state.advanced_open || !draft.sections.is_empty())
            && state.sections.is_none()
            && state.sections_error.is_none()
        {
            self.load_prompt_sections(cx, None);
        }
        self.ensure_section_inputs(window, cx);
        self.sync_instruction_fields(&project, &draft, window, cx);

        let palette = *cx.palette();
        let state = &self.instructions;
        let sections = state.sections.as_deref();
        let changes = rules::changes(&draft, &project, sections);
        let dirty = changes.any();
        let too_long = rules::too_long(&draft, &project, sections);
        let can_save = dirty && !state.saving && too_long.is_empty();
        let others: Vec<Project> = self.projects.items.iter().filter(|p| p.id != project.id).cloned().collect();

        let content = div()
            .id("instructions-scroll")
            .flex_1()
            .min_h_0()
            .overflow_y_scroll()
            .px(r(18.))
            .pt(r(20.))
            .pb(r(28.))
            .child(
                div()
                    .w_full()
                    .max_w(r(760.))
                    .mx_auto()
                    .flex()
                    .flex_col()
                    .gap(r(20.))
                    .when(!others.is_empty(), |this| this.child(self.render_copy_toolbar(&others, cx)))
                    .child(self.render_title_field(&draft, &project, &palette))
                    .child(self.render_context_fields(
                        SettingsForm::Instructions,
                        &rules::shown_settings(&draft, &project),
                        &self.instructions.additional_input.clone(),
                        "How the chat and the proofreader should write for this project.",
                        self.instructions.saving,
                        cx,
                    ))
                    .child(self.render_advanced(&draft, &project, &changes.sections, cx)),
            );

        let message: Option<AnyElement> = if let Some(error) = state.error.clone().or(state.copy_error.clone()) {
            Some(error_box(error, &palette).into_any_element())
        } else if !too_long.is_empty() && dirty {
            Some(error_box(format!("Shorten {} to save.", too_long.join(", ")), &palette).into_any_element())
        } else if dirty {
            let text = match &state.copied_from {
                Some(title) => format!("Copied from “{title}”. Check it, then save."),
                None => "Unsaved changes".into(),
            };
            Some(
                div()
                    .flex()
                    .items_center()
                    .gap(r(6.))
                    .text_size(r(13.))
                    .font_weight(FontWeight::MEDIUM)
                    .text_color(palette.status_warning)
                    .child(div().size(r(7.)).rounded_full().bg(palette.status_warning))
                    .child(text)
                    .into_any_element(),
            )
        } else if let Some(saved) = state.saved {
            Some(saved_note(
                match saved {
                    Saved::Both => "Saved. The chat and the proofreader use the changes from your next request.",
                    Saved::Chat => "Saved. The chat uses the changes from your next message.",
                },
                &palette,
            ))
        } else {
            state
                .copied_from
                .as_ref()
                .map(|title| saved_note(&format!("“{title}” has the same settings and instructions."), &palette))
        };

        let saving = state.saving;
        let footer = div()
            .flex()
            .flex_wrap()
            .items_center()
            .justify_end()
            .gap(r(8.))
            .px(r(18.))
            .py(r(12.))
            .border_t_1()
            .border_color(palette.border_soft)
            .child(div().flex_1().min_w(r(260.)).flex().items_center().children(message))
            .child(
                button("instructions-discard", "Discard", ButtonKind::Secondary, !dirty || saving, &palette)
                    .when(dirty && !saving, |this| {
                        this.focus_ring().on_click(cx.listener(|this, _, _, cx| this.discard_instructions(cx)))
                    }),
            )
            .child(
                button(
                    "instructions-save",
                    if saving { "Saving…" } else { "Save changes" },
                    ButtonKind::Primary,
                    !can_save,
                    &palette,
                )
                .tooltip(crate::ui::Tip::text("Save changes").keys(&[crate::format::MOD_KEY, "S"]).build())
                .when(can_save, |this| {
                    this.focus_ring()
                        .on_click(cx.listener(|this, _, window, cx| this.request_save_instructions(window, cx)))
                }),
            );

        div().flex_1().min_h_0().flex().flex_col().child(content).child(footer).into_any_element()
    }

    fn render_copy_toolbar(&self, others: &[Project], cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let open = self.instructions.menu == Some(Menu::Copy);
        let saving = self.instructions.saving;
        div()
            .flex()
            .justify_end()
            .mb(r(-8.))
            .child(
                div()
                    .relative()
                    .child(
                        button("instructions-copy", "", ButtonKind::Secondary, saving, &palette)
                            .relative()
                            .when(open, |this| this.child(menu_bounds_probe(self.menu_trigger_bounds.clone())))
                            .child(div().mr(r(7.)).child(icon("copy").size(15.)))
                            .child("Copy from another project")
                            .when(!saving, |this| {
                                this.focus_ring().on_click(cx.listener(|this, _, _, cx| {
                                    this.instructions.menu = if this.instructions.menu == Some(Menu::Copy) {
                                        None
                                    } else {
                                        Some(Menu::Copy)
                                    };
                                    cx.notify();
                                }))
                            }),
                    )
                    .when(open, |this| {
                        let items = others.iter().map(|other| {
                            let id = other.id.clone();
                            menu_item(ElementId::Name(format!("copy-from-{}", other.id).into()), &palette)
                                .focus_ring()
                                .on_click(
                                    cx.listener(move |this, _, _, cx| this.copy_instructions_from(id.clone(), cx)),
                                )
                                .child(div().truncate().child(other.title.clone()))
                        });
                        let description = div()
                            .px(r(10.))
                            .pt(r(6.))
                            .pb(r(6.))
                            .text_size(r(12.))
                            .line_height(r(17.))
                            .text_color(palette.text_3)
                            .child(
                                "Copies its writing settings and chat instructions, not its title. Nothing is \
                                 saved until you save.",
                            );
                        let panel = menu_panel(&palette, &self.menu_focus)
                            .w(r(300.))
                            .max_h(r(278.))
                            .child(menu_header("Copy from project", &palette))
                            .child(menu_scroll_list("instructions-copy-scroll").child(description).children(items))
                            .on_mouse_down_out(cx.listener(|this, event: &gpui_kit::MouseDownEvent, _, cx| {
                                if this
                                    .menu_trigger_bounds
                                    .get()
                                    .is_some_and(|b| point_in_bounds(event.position, b, 2.0))
                                {
                                    return;
                                }
                                this.instructions.menu = None;
                                cx.notify();
                            }));
                        this.child(
                            div().absolute().top(r(36.)).right_0().child(deferred(
                                anchored()
                                    .snap_to_window_with_margin(px(8.))
                                    .child(crate::motion::pop_in("settings-menu-in", panel)),
                            )),
                        )
                    }),
            )
            .into_any_element()
    }

    fn render_title_field(&self, draft: &Draft, project: &Project, palette: &Palette) -> AnyElement {
        let title = draft.title.clone().unwrap_or_else(|| project.title.clone());
        let state = &self.instructions;
        let invalid = rules::is_over_limit(&title, MAX_TITLE_LENGTH) || state.title_error.is_some();
        div()
            .flex()
            .flex_col()
            .gap(r(7.))
            .child(label_row("Title", character_count(&title, MAX_TITLE_LENGTH, palette), palette))
            .child(field_frame(invalid, palette).child(Input::new(&state.title_input).disabled(state.saving)))
            .when_some(state.title_error.clone(), |this, error| {
                this.child(
                    div()
                        .text_size(r(12.5))
                        .font_weight(FontWeight::MEDIUM)
                        .text_color(palette.status_failed)
                        .child(error),
                )
            })
            .child(field_hint(
                "Shown in the sidebar, and given to the chat and the proofreader as your essay’s title.",
                palette,
            ))
            .into_any_element()
    }

    /// The writing context fields (`ProjectContextFields.tsx`), for Instructions or the new project dialog.
    pub fn render_context_fields(
        &self,
        form: SettingsForm,
        settings: &crate::api::ProjectSettings,
        additional_input: &Entity<TextareaState>,
        description: &'static str,
        disabled: bool,
        cx: &mut Context<Self>,
    ) -> AnyElement {
        let palette = *cx.palette();
        let settings = settings.clone();
        let group = |heading: &'static str, fields: &[SettingField], cx: &mut Context<Self>| {
            let mut rows = div().flex().flex_col().gap(r(14.));
            for pair in fields.chunks(2) {
                let mut row = div().flex().items_start().gap(r(12.));
                for field in pair {
                    row = row.child(
                        div().flex_1().min_w_0().child(self.render_choice(form, *field, &settings, disabled, cx)),
                    );
                }
                if pair.len() == 1 {
                    row = row.child(div().flex_1());
                }
                rows = rows.child(row);
            }
            div()
                .flex()
                .flex_col()
                .gap(r(10.))
                .child(
                    div().text_size(r(12.)).font_weight(FontWeight::SEMIBOLD).text_color(palette.text_2).child(heading),
                )
                .child(rows)
        };
        let additional = settings.additional_instructions.clone();
        let over = rules::is_over_limit(&additional, MAX_ADDITIONAL_INSTRUCTIONS_LENGTH);
        div()
            .flex()
            .flex_col()
            .gap(r(13.))
            .p(r(16.))
            .rounded(r(9.))
            .border_1()
            .border_color(palette.border)
            .bg(palette.elevated)
            .child(
                div()
                    .text_size(r(12.5))
                    .font_weight(FontWeight::SEMIBOLD)
                    .text_color(palette.text)
                    .child("Writing context"),
            )
            .child(div().mt(r(-3.)).text_size(r(11.)).text_color(palette.text_3).child(description))
            .child(group("Voice", &SettingField::VOICE, cx))
            .child(group("The essay", &SettingField::ESSAY, cx))
            .child(
                div()
                    .flex()
                    .flex_col()
                    .gap(r(7.))
                    .child(label_row(
                        "Additional instructions",
                        character_count(&additional, MAX_ADDITIONAL_INSTRUCTIONS_LENGTH, &palette),
                        &palette,
                    ))
                    .child(field_frame(over, &palette).child(Textarea::new(additional_input).disabled(disabled))),
            )
            .into_any_element()
    }

    fn render_choice(
        &self,
        form: SettingsForm,
        field: SettingField,
        settings: &crate::api::ProjectSettings,
        saving: bool,
        cx: &mut Context<Self>,
    ) -> AnyElement {
        let palette = *cx.palette();
        let selected = field.selected(settings);
        let label = selected.map_or_else(|| field.get(settings).to_owned(), |choice| choice.label.to_owned());
        let open = self.settings_menu(form) == Some(field);
        let current = field.get(settings).to_owned();
        div()
            .flex()
            .flex_col()
            .gap(r(7.))
            .child(
                div()
                    .text_size(r(12.))
                    .font_weight(FontWeight::SEMIBOLD)
                    .text_color(palette.text_2)
                    .child(field.label()),
            )
            .child(
                div()
                    .relative()
                    .child(
                        dropdown_button(ElementId::Name(format!("setting-{field:?}").into()), label, &palette)
                            .relative()
                            .when(open, |this| this.child(menu_bounds_probe(self.menu_trigger_bounds.clone())))
                            .w_full()
                            .h(r(38.))
                            .when(saving, |this| this.opacity(0.55))
                            .when(!saving, |this| {
                                this.focus_ring().on_click(cx.listener(move |this, _, _, cx| {
                                    let open = this.settings_menu(form) == Some(field);
                                    this.set_settings_menu(form, (!open).then_some(field));
                                    cx.notify();
                                }))
                            }),
                    )
                    .when(open, |this| {
                        let items =
                            field.choices().iter().map(|choice| {
                                let value = choice.value;
                                let checked = current == value;
                                menu_item(ElementId::Name(format!("setting-{field:?}-{value}").into()), &palette)
                                    .when(checked, |this| this.bg(fade(palette.active, 0.8)))
                                    .focus_ring()
                                    .on_click(cx.listener(move |this, _, _, cx| {
                                        this.set_settings_menu(form, None);
                                        this.choose_setting(form, field, value, cx);
                                    }))
                                    .child(div().w(r(16.)).flex_none().when(checked, |this| {
                                        this.child(icon("check").size(14.).color(palette.accent))
                                    }))
                                    .child(choice.label)
                            });
                        let panel = menu_panel(&palette, &self.menu_focus)
                            .min_w(r(224.))
                            .max_h(r(268.))
                            .child(menu_header(field.label(), &palette))
                            .child(
                                menu_scroll_list(ElementId::Name(format!("setting-scroll-{field:?}").into()))
                                    .children(items),
                            )
                            .on_mouse_down_out(cx.listener(move |this, event: &gpui_kit::MouseDownEvent, _, cx| {
                                if this
                                    .menu_trigger_bounds
                                    .get()
                                    .is_some_and(|b| point_in_bounds(event.position, b, 2.0))
                                {
                                    return;
                                }
                                this.set_settings_menu(form, None);
                                cx.notify();
                            }));
                        this.child(
                            div().absolute().top(r(42.)).left_0().child(deferred(
                                anchored()
                                    .snap_to_window_with_margin(px(8.))
                                    .child(crate::motion::pop_in("sections-menu-in", panel)),
                            )),
                        )
                    }),
            )
            .when_some(selected, |this, choice| this.child(field_hint(choice.hint, &palette)))
            .into_any_element()
    }

    fn render_advanced(
        &self,
        draft: &Draft,
        project: &Project,
        changed: &[String],
        cx: &mut Context<Self>,
    ) -> AnyElement {
        let palette = *cx.palette();
        let state = &self.instructions;
        let open = state.advanced_open;
        let custom_count = project.prompt_overrides.len();
        let toggle = div()
            .id("instructions-advanced")
            .self_start()
            .ml(r(-8.))
            .px(r(8.))
            .py(r(6.))
            .flex()
            .items_center()
            .gap(r(8.))
            .rounded(r(RADIUS_MD))
            .text_size(r(13.))
            .font_weight(FontWeight::SEMIBOLD)
            .text_color(palette.text_2)
            .cursor_pointer()
            .hover(move |s| s.bg(palette.hover).text_color(palette.text))
            .focus_ring()
            .on_click(cx.listener(|this, _, _, cx| {
                this.instructions.advanced_open = !this.instructions.advanced_open;
                cx.notify();
            }))
            .child(icon(if open { "chevron-down" } else { "chevron-right" }).size(14.))
            .child("Advanced settings")
            .child(
                div()
                    .text_size(r(12.5))
                    .font_weight(FontWeight::NORMAL)
                    .text_color(palette.text_3)
                    .child("How the chat works"),
            )
            .when(custom_count > 0, |this| {
                this.child(accent_badge(
                    format!("{custom_count} custom {}", if custom_count == 1 { "section" } else { "sections" }),
                    palette.accent,
                ))
            });

        let mut panel = div().flex().flex_col().gap(r(18.)).mt(r(12.));
        if open {
            panel = panel.child(
                div()
                    .max_w(r(620.))
                    .flex()
                    .gap(r(12.))
                    .px(r(14.))
                    .py(r(12.))
                    .rounded(r(RADIUS_MD))
                    .border_1()
                    .border_color(fade(palette.status_warning, 0.45))
                    .bg(fade(palette.status_warning, 0.08))
                    .text_size(r(13.))
                    .line_height(r(20.))
                    .text_color(palette.text_2)
                    .child(div().flex_none().mt(r(1.)).child(icon("warning").size(18.).color(palette.status_warning)))
                    .child(
                        div()
                            .flex_1()
                            .min_w_0()
                            .flex()
                            .flex_col()
                            .gap(r(3.))
                            .child(
                                div()
                                    .font_weight(FontWeight::SEMIBOLD)
                                    .text_color(palette.text)
                                    .child("Edit these only if the chat misbehaves"),
                            )
                            .child(
                                "These instructions tell the chat how to work, section by section. They change only \
                                 the chat; the proofreader doesn’t use them. Your title, writing context and memories \
                                 are always added, whatever you write here. Removing what a section says about a tool \
                                 can stop the chat from searching your sources or saving memories.",
                            ),
                    ),
            );
            let custom = self.custom_sections();
            if !custom.is_empty() {
                let text = if custom.len() == 1 {
                    "1 section uses your own text.".to_owned()
                } else {
                    format!("{} sections use your own text.", custom.len())
                };
                panel = panel.child(
                    div()
                        .flex()
                        .items_center()
                        .justify_between()
                        .gap(r(12.))
                        .child(div().text_size(r(13.)).text_color(palette.text_2).child(text))
                        .child(
                            button(
                                "instructions-restore",
                                "Restore all defaults",
                                ButtonKind::Secondary,
                                state.saving,
                                &palette,
                            )
                            .when(!state.saving, |this| {
                                this.focus_ring().on_click(cx.listener(|this, _, _, cx| {
                                    this.confirm = Some(ConfirmKind::RestoreDefaults);
                                    cx.notify();
                                }))
                            }),
                        ),
                );
            }
            if let Some(error) = state.sections_error.clone() {
                panel = panel.child(
                    div()
                        .flex()
                        .flex_wrap()
                        .items_center()
                        .gap(r(10.))
                        .px(r(14.))
                        .py(r(12.))
                        .rounded(r(RADIUS_MD))
                        .border_1()
                        .border_color(fade(palette.status_failed, 0.4))
                        .text_size(r(13.))
                        .text_color(palette.text_2)
                        .child(
                            div()
                                .flex_1()
                                .min_w(r(240.))
                                .child(format!("Couldn’t load the chat’s instructions. {error}")),
                        )
                        .child(
                            button("instructions-retry", "Try again", ButtonKind::Secondary, false, &palette)
                                .focus_ring()
                                .on_click(cx.listener(|this, _, _, cx| {
                                    this.instructions.sections_error = None;
                                    cx.notify();
                                })),
                        ),
                );
            }
            match &state.sections {
                None if state.sections_error.is_none() => panel = panel.child(skeleton(&palette)),
                None => {}
                Some(sections) => {
                    for section in sections {
                        panel = panel.child(self.render_section(section, draft, project, changed, cx));
                    }
                }
            }
        }

        div()
            .flex()
            .flex_col()
            .pt(r(14.))
            .border_t_1()
            .border_color(palette.border_soft)
            .child(toggle)
            .when(open, |this| this.child(panel))
            .into_any_element()
    }

    fn render_section(
        &self,
        section: &PromptSection,
        draft: &Draft,
        project: &Project,
        changed: &[String],
        cx: &mut Context<Self>,
    ) -> AnyElement {
        let palette = *cx.palette();
        let state = &self.instructions;
        let key = section.key.clone();
        let text = rules::section_text(draft, project, section).to_owned();
        let has_documents = !self.docs.visible().is_empty();
        let section_use = rules::section_use(&key, has_documents, self.docs.has_semantic_search());
        let dropped = if text.trim().is_empty() { Vec::new() } else { rules::dropped_tools(&section.tools, &text) };
        let has_draft = draft.sections.contains_key(&key);
        let show_raw = state.raw_open.contains(&key) || has_draft;
        let custom = rules::is_custom(draft, project, section);
        let saved_custom = project.prompt_overrides.contains_key(&key);
        let over = rules::is_over_limit(&text, MAX_SECTION_LENGTH);
        let name = |part: &str| ElementId::Name(format!("section-{part}-{key}").into());

        let header = div()
            .min_h(r(30.))
            .flex()
            .items_center()
            .gap(r(8.))
            .child(
                div()
                    .text_size(r(12.))
                    .font_weight(FontWeight::SEMIBOLD)
                    .text_color(palette.text)
                    .child(section.label.clone()),
            )
            .when_some(section_use, |this, used| {
                let color = if used.active { palette.status_completed } else { palette.text_2 };
                this.child(
                    div()
                        .px(r(8.))
                        .py(r(1.))
                        .rounded_full()
                        .bg(if used.active { fade(palette.status_completed, 0.14) } else { palette.hover })
                        .text_size(r(12.5))
                        .font_weight(FontWeight::MEDIUM)
                        .text_color(color)
                        .child(used.label),
                )
            })
            .map(|this| {
                if changed.contains(&key) {
                    this.child(accent_badge("Edited, not saved".into(), palette.status_warning))
                } else if saved_custom {
                    this.child(accent_badge("Custom".into(), palette.accent))
                } else {
                    this
                }
            })
            .child(div().flex_1())
            .children(character_count(&text, MAX_SECTION_LENGTH, &palette))
            .when(custom, |this| {
                let key = key.clone();
                let default = section.default_text.clone();
                this.child(
                    button(name("reset"), "Reset to default", ButtonKind::Secondary, state.saving, &palette).when(
                        !state.saving,
                        |this| {
                            this.focus_ring().on_click(cx.listener(move |this, _, _, cx| {
                                let (key, default) = (key.clone(), default.clone());
                                this.edit_draft(cx, |draft, _| {
                                    draft.sections.insert(key, default);
                                });
                            }))
                        },
                    ),
                )
            });

        let summary: Option<AnyElement> = (!show_raw).then(|| {
            let lines = rules::section_summary(&key);
            match lines {
                Some(lines) if !custom => div()
                    .max_w(r(620.))
                    .py(r(10.))
                    .px(r(12.))
                    .rounded(r(RADIUS_MD))
                    .border_1()
                    .border_color(palette.border)
                    .text_size(r(13.))
                    .line_height(r(20.))
                    .text_color(palette.text)
                    .child(bullets(lines.iter().map(|line| (*line).into_any_element()), &palette).pl_0())
                    .into_any_element(),
                _ => div()
                    .max_w(r(620.))
                    .flex()
                    .flex_col()
                    .gap(r(6.))
                    .py(r(10.))
                    .px(r(12.))
                    .rounded(r(RADIUS_MD))
                    .border_1()
                    .border_color(palette.border)
                    .text_size(r(13.))
                    .text_color(palette.text_2)
                    .when(custom, |this| this.child("Uses your own text instead of the default."))
                    .child(
                        div()
                            .font_family(mono_font(cx))
                            .text_size(r(12.))
                            .line_height(r(18.))
                            .text_color(palette.text)
                            .line_clamp(3)
                            .child(if text.trim().is_empty() {
                                "(empty: the default is used)".to_owned()
                            } else {
                                text.trim().to_owned()
                            }),
                    )
                    .into_any_element(),
            }
        });

        let tools_line = (!section.tools.is_empty() && (show_raw || !dropped.is_empty())).then(|| {
            let (text, color, weight) = if dropped.is_empty() {
                let phrases: Vec<&str> = section.tools.iter().map(|t| rules::tool_phrase(t)).collect();
                (format!("Tells the chat how to {}.", phrases.join(", ")), palette.text_2, FontWeight::NORMAL)
            } else {
                let phrases: Vec<&str> = dropped.iter().map(|t| rules::tool_phrase(t)).collect();
                (
                    format!("No longer tells the chat how to {}.", phrases.join(", ")),
                    palette.status_warning,
                    FontWeight::SEMIBOLD,
                )
            };
            div().text_size(r(12.)).line_height(r(17.)).text_color(color).font_weight(weight).child(text)
        });

        let input = state.section_inputs.get(&key).cloned();
        div()
            .flex()
            .flex_col()
            .gap(r(6.))
            .child(header)
            .when(show_raw && !section.description.is_empty(), |this| {
                this.child(
                    div()
                        .text_size(r(11.5))
                        .line_height(r(17.))
                        .text_color(palette.text_3)
                        .child(section.description.clone()),
                )
            })
            .children(summary)
            .children(tools_line)
            .map(|this| {
                if !show_raw {
                    let key = key.clone();
                    let input = input.clone();
                    this.child(
                        link_button(name("raw"), "Edit raw text".into(), &palette).ml(r(-8.)).focus_ring().on_click(
                            cx.listener(move |this, _, window, cx| {
                                this.instructions.raw_open.insert(key.clone());
                                if let Some(input) = &input {
                                    input.update(cx, |s, cx| s.focus(window, cx));
                                }
                                cx.notify();
                            }),
                        ),
                    )
                } else {
                    match input {
                        Some(input) => this.child(field_frame(over, &palette).child(
                            Textarea::new(&input).disabled(state.saving).font_family(mono_font(cx)).text_size(r(12.)),
                        )),
                        None => this,
                    }
                }
            })
            .when(show_raw && !has_draft, |this| {
                let key = key.clone();
                this.child(
                    link_button(name("hide"), "Hide raw text".into(), &palette).ml(r(-8.)).focus_ring().on_click(
                        cx.listener(move |this, _, _, cx| {
                            this.instructions.raw_open.remove(&key);
                            cx.notify();
                        }),
                    ),
                )
            })
            .into_any_element()
    }

    /// Cancels the open confirm dialog; true when there was one.
    pub fn cancel_confirm(&mut self, cx: &mut Context<Self>) -> bool {
        if self.confirm.take().is_some() {
            self.restore_focus = true;
            cx.notify();
            true
        } else {
            false
        }
    }

    fn answer_confirm(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        let Some(kind) = self.confirm.take() else { return };
        self.restore_focus = true;
        match kind {
            ConfirmKind::RestoreDefaults => self.restore_default_sections(cx),
            ConfirmKind::DroppedTools(_) => self.save_instructions(cx),
            ConfirmKind::CloseWindow => {
                self.flush_draft_save_now();
                self.flush_latex_save_now();
                window.remove_window();
            }
            ConfirmKind::DeleteProjectFile(path) => {
                self.delete_project_entry_now(&path, window, cx);
            }
        }
        cx.notify();
    }

    pub fn render_confirm(&self, cx: &mut Context<Self>) -> Option<AnyElement> {
        let kind = self.confirm.clone()?;
        let palette = *cx.palette();
        let paragraph = |text: String| div().child(text).into_any_element();
        let (title, body, cancel_label, confirm_label): (&str, Vec<AnyElement>, &str, &str) = match kind {
            ConfirmKind::RestoreDefaults => {
                let names: Vec<String> = self.custom_sections().iter().map(|s| format!("“{}”", s.label)).collect();
                let verb = if names.len() == 1 { "goes" } else { "go" };
                (
                    "Restore the default instructions?",
                    vec![
                        paragraph(format!(
                            "{} {verb} back to Cowriter’s text, including edits you haven’t saved.",
                            names.join(", ")
                        )),
                        paragraph("Nothing changes for the chat until you save.".into()),
                    ],
                    "Keep my text",
                    "Restore defaults",
                )
            }
            ConfirmKind::DroppedTools(dropped) => {
                let items = dropped.iter().flat_map(|(label, tools)| {
                    tools.iter().map(move |tool| {
                        div()
                            .child(format!("{} ", rules::tool_phrase(tool)))
                            .child(div().text_color(palette.text_3).child(format!("({label})")))
                            .flex()
                            .flex_wrap()
                            .into_any_element()
                    })
                });
                (
                    "Save without these instructions?",
                    vec![
                        paragraph("Your edits remove what tells the chat how to:".into()),
                        bullets(items.collect::<Vec<_>>(), &palette).into_any_element(),
                        paragraph(
                            "The chat may stop doing these, for example stop citing your sources. Reset a section to \
                             get its instructions back."
                                .into(),
                        ),
                    ],
                    "Keep editing",
                    "Save anyway",
                )
            }
            ConfirmKind::CloseWindow => {
                let count = self.unsaved_instruction_count();
                let text = if count == 1 {
                    "One project has instruction changes you haven't saved. Closing Cowriter loses them.".to_owned()
                } else {
                    format!("{count} projects have instruction changes you haven't saved. Closing Cowriter loses them.")
                };
                ("Close with unsaved instructions?", vec![paragraph(text)], "Keep editing", "Close without saving")
            }
            ConfirmKind::DeleteProjectFile(path) => (
                "Delete from project folder?",
                vec![paragraph(format!("“{path}” will be removed permanently from disk."))],
                "Cancel",
                "Delete",
            ),
        };
        let app = cx.entity().downgrade();
        let app_confirm = app.clone();
        Some(confirm_dialog(
            Confirm {
                title: SharedString::from(title.to_owned()),
                body: div().flex().flex_col().gap(r(8.)).children(body).into_any_element(),
                cancel_label,
                confirm_label,
                on_cancel: Rc::new(move |_, cx| {
                    app.update(cx, |this, cx| {
                        this.cancel_confirm(cx);
                    })
                    .ok();
                }),
                on_confirm: Rc::new(move |window, cx| {
                    app_confirm.update(cx, |this, cx| this.answer_confirm(window, cx)).ok();
                }),
            },
            &palette,
        ))
    }
}

/// Whether a save error is about the project's name (`/\bname\b/i`).
fn mentions_name(message: &str) -> bool {
    let lower = message.to_lowercase();
    let bytes = lower.as_bytes();
    lower.match_indices("name").any(|(start, _)| {
        let end = start + 4;
        let word = |b: u8| b.is_ascii_alphanumeric() || b == b'_';
        (start == 0 || !word(bytes[start - 1])) && (end == bytes.len() || !word(bytes[end]))
    })
}

fn label_row(label: &'static str, count: Option<Div>, palette: &Palette) -> Div {
    div()
        .flex()
        .items_baseline()
        .justify_between()
        .gap(r(12.))
        .child(div().text_size(r(12.)).font_weight(FontWeight::SEMIBOLD).text_color(palette.text_2).child(label))
        .children(count)
}

/// Wraps an input, outlining it red when its text can't be saved.
fn field_frame(invalid: bool, palette: &Palette) -> Div {
    div().rounded(r(RADIUS_CONTROL + 1.)).when(invalid, |this| this.border_1().border_color(palette.status_failed))
}

fn accent_badge(text: String, color: gpui_kit::Hsla) -> Div {
    div()
        .flex_none()
        .px(r(7.))
        .py(r(1.))
        .rounded_full()
        .border_1()
        .border_color(fade(color, 0.45))
        .text_size(r(11.))
        .font_weight(FontWeight::MEDIUM)
        .text_color(color)
        .child(text)
}

fn saved_note(text: &str, palette: &Palette) -> AnyElement {
    div().text_size(r(13.)).text_color(palette.status_completed).child(text.to_owned()).into_any_element()
}

/// Placeholder bars while the sections load.
fn skeleton(palette: &Palette) -> AnyElement {
    let bar =
        |width: f32, height: f32| div().w(gpui_kit::relative(width)).h(r(height)).rounded(r(4.)).bg(palette.hover);
    div()
        .flex()
        .flex_col()
        .gap(r(22.))
        .children((0..3).map(|_| {
            div().flex().flex_col().gap(r(8.)).child(bar(0.22, 13.)).child(bar(0.68, 12.)).child(bar(0.54, 12.))
        }))
        // `instructions-skeleton-pulse`: dims to 45 % and back every 1.4 s.
        .with_animation(
            "skeleton-pulse",
            gpui_kit::Animation::new(std::time::Duration::from_millis(1400)).repeat(),
            |this, t| this.opacity(1. - 0.55 * (1. - (t * 2. - 1.).abs())),
        )
        .into_any_element()
}

#[cfg(test)]
mod tests {
    use super::mentions_name;

    #[test]
    fn name_errors_are_matched_as_a_word() {
        assert!(mentions_name("A project with this Name already exists."));
        assert!(!mentions_name("Could not rename the folder."));
    }
}
