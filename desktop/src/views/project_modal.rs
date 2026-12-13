//! The New project dialog (`components/projects/ProjectModal.tsx`): a title,
//! an optional project folder, "Fill with AI" (the chosen model suggests the
//! title and writing settings from the folder's essay and/or a description,
//! never the additional instructions), and the writing context fields.

use gpui_kit::component::input::{Input, InputEvent, InputState, Textarea, TextareaState};
use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    AnyElement, AppContext as _, BoxShadow, Context, Entity, FontWeight, InteractiveElement, IntoElement, MouseButton,
    ParentElement, PathPromptOptions, StatefulInteractiveElement, Styled, Subscription, Task, Window, div, point, px,
    rgba,
};

use crate::api::{CreateProjectInput, ProjectSettings, ProjectSettingsSuggestion, SuggestSettingsRequest};
use crate::app::CowriterApp;
use crate::instructions::{self as rules, MAX_ADDITIONAL_INSTRUCTIONS_LENGTH, MAX_TITLE_LENGTH, SettingField};
use crate::theme::{Palette, PaletteExt, RADIUS_LG, mono_font};
use crate::ui::FocusRing as _;
use crate::ui::{fade, icon, r};
use crate::views::controls::character_count;
use crate::views::instructions::SettingsForm;
use crate::views::settings::{ButtonKind, button};

/// Mirrors the brief's `maxLength` in the web dialog.
const MAX_BRIEF_LENGTH: usize = 1000;

pub struct NewProjectDialog {
    name: Entity<InputState>,
    brief: Entity<TextareaState>,
    additional: Entity<TextareaState>,
    pub settings: ProjectSettings,
    path: Option<String>,
    selecting: bool,
    suggesting: bool,
    submitting: bool,
    error: Option<String>,
    /// The title is missing or too long (outlined in red).
    name_invalid: bool,
    note: Option<String>,
    pub menu: Option<SettingField>,
    _suggestion: Option<Task<()>>,
    _subscriptions: Vec<Subscription>,
}

impl NewProjectDialog {
    fn busy(&self) -> bool {
        self.submitting || self.suggesting
    }
}

/// The text shown after the model filled the form in.
pub fn suggestion_note(suggestion: &ProjectSettingsSuggestion) -> String {
    match &suggestion.essay_file {
        Some(file) => format!("Filled from {file}. Review the fields before continuing."),
        None => "Filled from your description. Review the fields before continuing.".into(),
    }
}

/// Puts the model's suggestions into the settings; what it left out, and the
/// additional instructions, stay as they are.
pub fn apply_suggestion(settings: &mut ProjectSettings, suggestion: &ProjectSettingsSuggestion) {
    let suggested = &suggestion.settings;
    for (field, value) in [
        (SettingField::Tone, &suggested.tone),
        (SettingField::WritingStyle, &suggested.writing_style),
        (SettingField::AcademicLevel, &suggested.academic_level),
        (SettingField::Language, &suggested.language),
        (SettingField::EssayType, &suggested.essay_type),
    ] {
        if let Some(value) = value {
            field.set(settings, value);
        }
    }
}

impl CowriterApp {
    pub fn open_new_project(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        if self.new_project.is_some() || self.settings.is_some() {
            return;
        }
        let name = cx.new(|cx| InputState::new(window, cx).placeholder("Research Essay"));
        let brief = cx.new(|cx| {
            TextareaState::new(window, cx)
                .auto_grow(2, 6)
                .placeholder("e.g. A second-year sociology essay on how remote work changes city housing")
        });
        let additional = cx.new(|cx| {
            TextareaState::new(window, cx)
                .auto_grow(3, 12)
                .placeholder("Citation expectations, structural preferences, or other writing rules")
        });
        let subscriptions = vec![
            cx.subscribe_in(&name, window, |this, _, event: &InputEvent, window, cx| match event {
                InputEvent::Change => {
                    if let Some(dialog) = &mut this.new_project {
                        dialog.name_invalid = false;
                        dialog.error = None;
                    }
                    cx.notify();
                }
                InputEvent::PressEnter { .. } => this.create_project(window, cx),
                _ => {}
            }),
            cx.subscribe_in(&brief, window, |_, _, event: &InputEvent, _, cx| {
                if matches!(event, InputEvent::Change) {
                    cx.notify();
                }
            }),
            cx.subscribe_in(&additional, window, |this, input, event: &InputEvent, _, cx| {
                if matches!(event, InputEvent::Change) {
                    let value = input.read(cx).value().to_string();
                    if let Some(dialog) = &mut this.new_project {
                        dialog.settings.additional_instructions = value;
                    }
                    cx.notify();
                }
            }),
        ];
        name.update(cx, |state, cx| state.focus(window, cx));
        self.new_project = Some(NewProjectDialog {
            name,
            brief,
            additional,
            settings: rules::default_settings(),
            path: None,
            selecting: false,
            suggesting: false,
            submitting: false,
            error: None,
            name_invalid: false,
            note: None,
            menu: None,
            _suggestion: None,
            _subscriptions: subscriptions,
        });
        self.sidebar.switcher_open = false;
        self.sidebar.help_open = false;
        self.error = None;
        cx.notify();
    }

    /// Closes the dialog unless the project is being created; Escape closes an open menu first.
    pub fn dismiss_new_project(&mut self, cx: &mut Context<Self>) -> bool {
        let Some(dialog) = &mut self.new_project else { return false };
        if dialog.menu.take().is_none() && !dialog.submitting {
            self.new_project = None;
            self.restore_focus = true;
        }
        cx.notify();
        true
    }

    fn choose_project_folder(&mut self, cx: &mut Context<Self>) {
        let Some(dialog) = &mut self.new_project else { return };
        if dialog.selecting || dialog.busy() {
            return;
        }
        dialog.selecting = true;
        dialog.error = None;
        cx.notify();
        let paths = cx.prompt_for_paths(PathPromptOptions {
            files: false,
            directories: true,
            multiple: false,
            prompt: Some("Choose the project folder".into()),
        });
        cx.spawn(async move |this, cx| {
            let result = paths.await;
            this.update(cx, |this, cx| {
                let Some(dialog) = &mut this.new_project else { return };
                dialog.selecting = false;
                match result {
                    Ok(Ok(Some(paths))) => {
                        if let Some(folder) = paths.into_iter().next() {
                            dialog.path = Some(folder.to_string_lossy().into_owned());
                        }
                    }
                    Ok(Ok(None)) => {}
                    Ok(Err(error)) => dialog.error = Some(format!("Could not select the project directory. {error}")),
                    Err(_) => dialog.error = Some("Could not select the project directory.".into()),
                }
                cx.notify();
            })
            .ok();
        })
        .detach();
    }

    /// Why "Fill with AI" can't run yet, if it can't.
    fn fill_hint(&self, cx: &Context<Self>) -> Option<&'static str> {
        let dialog = self.new_project.as_ref()?;
        if self.model_target().is_none() {
            Some("Select a model in Settings to fill this in with AI.")
        } else if dialog.brief.read(cx).value().trim().is_empty() && dialog.path.is_none() {
            Some("Pick a project folder or describe the project first.")
        } else {
            None
        }
    }

    /// The chosen model, once its connection's models are loaded.
    pub fn model_target(&self) -> Option<(i64, String, String)> {
        if self.model_loading() {
            return None;
        }
        let connection = self.active_connection()?;
        let model = self.selected_model_id()?;
        Some((connection.id, connection.provider_id.clone(), model.to_owned()))
    }

    fn fill_with_ai(&mut self, cx: &mut Context<Self>) {
        if self.fill_hint(cx).is_some() {
            return;
        }
        let Some((connection_id, provider, model)) = self.model_target() else { return };
        let Some(dialog) = &mut self.new_project else { return };
        if dialog.busy() {
            return;
        }
        let brief = dialog.brief.read(cx).value().trim().to_owned();
        let request = SuggestSettingsRequest {
            connection_id,
            provider,
            model,
            brief: (!brief.is_empty()).then_some(brief),
            path: dialog.path.clone(),
        };
        dialog.suggesting = true;
        dialog.error = None;
        dialog.note = None;
        dialog.menu = None;
        cx.notify();
        let client = self.client.clone();
        let task = cx.background_spawn(async move { client.suggest_project_settings(&request) });
        // Closing the dialog drops this task, so a late answer is ignored.
        dialog._suggestion = Some(cx.spawn(async move |this, cx| {
            let result = task.await;
            this.update(cx, |this, cx| {
                let Some(dialog) = &mut this.new_project else { return };
                dialog.suggesting = false;
                match result {
                    Ok(suggestion) => {
                        if let Some(title) = &suggestion.title {
                            let title: String = title.chars().take(MAX_TITLE_LENGTH).collect();
                            let name = dialog.name.clone();
                            this.pending_title = Some((name, title));
                        }
                        let Some(dialog) = &mut this.new_project else { return };
                        apply_suggestion(&mut dialog.settings, &suggestion);
                        dialog.note = Some(suggestion_note(&suggestion));
                    }
                    Err(error) => {
                        let text = error.to_string();
                        dialog.error =
                            Some(if text.is_empty() { "Could not fill in the project.".into() } else { text });
                    }
                }
                cx.notify();
            })
            .ok();
        }));
    }

    fn create_project(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        let Some(dialog) = &mut self.new_project else { return };
        if dialog.busy() {
            return;
        }
        let name = dialog.name.read(cx).value().trim().to_owned();
        let problem = if name.is_empty() {
            Some(("Enter a title to continue.".to_owned(), true))
        } else if rules::is_over_limit(&name, MAX_TITLE_LENGTH) {
            Some((format!("Shorten the title to {MAX_TITLE_LENGTH} characters."), true))
        } else if rules::is_over_limit(&dialog.settings.additional_instructions, MAX_ADDITIONAL_INSTRUCTIONS_LENGTH) {
            Some(("Shorten the additional instructions to 1,000 characters.".to_owned(), false))
        } else {
            None
        };
        if let Some((message, on_title)) = problem {
            dialog.error = Some(message);
            dialog.name_invalid = on_title;
            if on_title {
                dialog.name.update(cx, |state, cx| state.focus(window, cx));
            }
            cx.notify();
            return;
        }
        dialog.submitting = true;
        dialog.error = None;
        dialog.menu = None;
        cx.notify();
        let input = CreateProjectInput { name, settings: Some(dialog.settings.clone()), path: dialog.path.clone() };
        let client = self.client.clone();
        let task = cx.background_spawn(async move { client.create_project(&input) });
        cx.spawn(async move |this, cx| {
            let result = task.await;
            this.update(cx, |this, cx| {
                match result {
                    Ok(project) => {
                        let id = project.id.clone();
                        this.projects.items.insert(0, project);
                        this.projects.error = None;
                        this.new_project = None;
                        this.restore_focus = true;
                        this.select_project(id, cx);
                    }
                    Err(error) => {
                        if let Some(dialog) = &mut this.new_project {
                            dialog.submitting = false;
                            let text = error.to_string();
                            dialog.error =
                                Some(if text.is_empty() { "Could not create the project.".into() } else { text });
                        }
                    }
                }
                cx.notify();
            })
            .ok();
        })
        .detach();
    }

    pub fn render_new_project(&mut self, window: &mut Window, cx: &mut Context<Self>) -> AnyElement {
        // A suggested title is set here, where a window is at hand.
        if let Some((input, title)) = self.pending_title.take() {
            input.update(cx, |state, cx| state.set_value(title, window, cx));
        }
        let Some(dialog) = &self.new_project else { return div().into_any_element() };
        let palette = *cx.palette();
        let busy = dialog.busy();
        let submitting = dialog.submitting;
        let name = dialog.name.read(cx).value().to_string();
        let brief = dialog.brief.read(cx).value().to_string();
        let fill_hint = self.fill_hint(cx);
        let can_fill = fill_hint.is_none() && !busy;
        let can_continue = !name.trim().is_empty() && !dialog.suggesting && !submitting;
        let settings = dialog.settings.clone();
        let additional = dialog.additional.clone();
        let error = dialog.error.clone();
        let note = dialog.note.clone();
        let path = dialog.path.clone();
        let name_invalid = dialog.name_invalid || rules::is_over_limit(&name, MAX_TITLE_LENGTH);
        let (name_input, brief_input) = (dialog.name.clone(), dialog.brief.clone());
        let selecting = dialog.selecting;
        let suggesting = dialog.suggesting;

        let small_button = |id: &'static str, label: &'static str, disabled: bool| {
            button(id, label, ButtonKind::Secondary, disabled, &palette)
                .flex_none()
                .h(r(34.))
                .text_size(r(11.5))
                .text_color(palette.text_2)
                .bg(palette.hover)
        };

        let header = div()
            .flex()
            .items_start()
            .justify_between()
            .gap(r(20.))
            .px(r(24.))
            .pt(r(24.))
            .pb(r(18.))
            .border_b_1()
            .border_color(palette.border_soft)
            .child(
                div().text_size(r(21.)).font_weight(FontWeight::SEMIBOLD).text_color(palette.text).child("New project"),
            )
            .child(
                div()
                    .id("new-project-close")
                    .size(r(30.))
                    .flex()
                    .items_center()
                    .justify_center()
                    .rounded(r(7.))
                    .text_color(palette.text_3)
                    .when(!submitting, |this| {
                        this.cursor_pointer()
                            .hover(move |s| s.bg(palette.hover).text_color(palette.text))
                            .focus_ring()
                            .on_click(cx.listener(|this, _, _, cx| {
                                this.dismiss_new_project(cx);
                            }))
                    })
                    .child(icon("close").size(16.)),
            );

        let title_field = div()
            .flex()
            .flex_col()
            .gap(r(7.))
            .child(
                div()
                    .flex()
                    .items_baseline()
                    .justify_between()
                    .gap(r(12.))
                    .child(
                        div()
                            .text_size(r(12.))
                            .font_weight(FontWeight::SEMIBOLD)
                            .text_color(palette.text_2)
                            .child("Title"),
                    )
                    .children(character_count(&name, MAX_TITLE_LENGTH, &palette)),
            )
            .child(
                div()
                    .rounded(r(8.))
                    .when(name_invalid, |this| this.border_1().border_color(palette.status_failed))
                    .child(Input::new(&name_input).disabled(busy)),
            );

        let folder_field = div()
            .flex()
            .flex_col()
            .gap(r(10.))
            .child(
                div()
                    .flex()
                    .items_center()
                    .gap(r(18.))
                    .child(
                        div()
                            .flex_1()
                            .min_w_0()
                            .flex()
                            .flex_col()
                            .gap(r(4.))
                            .child(
                                div()
                                    .text_size(r(12.5))
                                    .font_weight(FontWeight::SEMIBOLD)
                                    .text_color(palette.text)
                                    .child("Project directory"),
                            )
                            .child(
                                div()
                                    .text_size(r(11.))
                                    .text_color(palette.text_3)
                                    .child("Files in this folder will appear in the project sidebar."),
                            ),
                    )
                    .child(
                        small_button(
                            "new-project-folder",
                            if selecting {
                                "Selecting..."
                            } else if path.is_some() {
                                "Change folder"
                            } else {
                                "Select folder"
                            },
                            busy || selecting,
                        )
                        .when(!busy && !selecting, |this| {
                            this.focus_ring().on_click(cx.listener(|this, _, _, cx| this.choose_project_folder(cx)))
                        }),
                    ),
            )
            .when_some(path, |this, path| {
                this.child(
                    div()
                        .px(r(10.))
                        .py(r(9.))
                        .rounded(r(6.))
                        .bg(palette.bg)
                        .font_family(mono_font(cx))
                        .text_size(r(10.5))
                        .line_height(r(15.))
                        .text_color(palette.text_3)
                        .child(crate::sources::breakable(&path)),
                )
            });

        let autofill = div()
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
                    .child("Fill with AI"),
            )
            .child(div().mt(r(-3.)).text_size(r(11.)).line_height(r(15.)).text_color(palette.text_3).child(
                "The selected model suggests the title and writing context from the folder’s essay and/or your \
                 description. Additional instructions are left to you.",
            ))
            .child(
                div()
                    .flex()
                    .flex_col()
                    .gap(r(7.))
                    .child(
                        div()
                            .flex()
                            .items_baseline()
                            .justify_between()
                            .child(
                                div()
                                    .text_size(r(12.))
                                    .font_weight(FontWeight::SEMIBOLD)
                                    .text_color(palette.text_2)
                                    .child("Describe the project (optional)"),
                            )
                            .children(character_count(&brief, MAX_BRIEF_LENGTH, &palette)),
                    )
                    .child(Textarea::new(&brief_input).disabled(busy)),
            )
            .child(
                div()
                    .flex()
                    .items_center()
                    .gap(r(12.))
                    .child(
                        small_button(
                            "new-project-fill",
                            if suggesting { "Filling..." } else { "Fill with AI" },
                            !can_fill || rules::is_over_limit(&brief, MAX_BRIEF_LENGTH),
                        )
                        .when(can_fill && !rules::is_over_limit(&brief, MAX_BRIEF_LENGTH), |this| {
                            this.focus_ring().on_click(cx.listener(|this, _, _, cx| this.fill_with_ai(cx)))
                        }),
                    )
                    .when_some(fill_hint.map(str::to_owned).or(note), |this, text| {
                        this.child(div().text_size(r(11.)).line_height(r(15.)).text_color(palette.text_3).child(text))
                    }),
            );

        let context = self.render_context_fields(
            SettingsForm::NewProject,
            &settings,
            &additional,
            "Set a lightweight starting point for Cowriter's project-specific guidance.",
            busy,
            cx,
        );

        let footer = div()
            .flex()
            .justify_end()
            .gap(r(8.))
            .child(
                button("new-project-cancel", "Cancel", ButtonKind::Secondary, submitting, &palette)
                    .h(r(36.))
                    .px(r(14.))
                    .when(!submitting, |this| {
                        this.focus_ring().on_click(cx.listener(|this, _, _, cx| {
                            this.dismiss_new_project(cx);
                        }))
                    }),
            )
            .child(
                button(
                    "new-project-continue",
                    if submitting { "Creating..." } else { "Continue" },
                    ButtonKind::Primary,
                    !can_continue,
                    &palette,
                )
                .h(r(36.))
                .px(r(14.))
                .when(can_continue, |this| {
                    this.focus_ring().on_click(cx.listener(|this, _, window, cx| this.create_project(window, cx)))
                }),
            );

        let viewport = window.viewport_size();
        let max_height = (f32::from(viewport.height) / self.zoom_factor() - 48.).min(760.);
        div()
            .absolute()
            .inset_0()
            .flex()
            .items_center()
            .justify_center()
            .p(r(24.))
            .child(div().id("new-project-mask").absolute().inset_0().bg(rgba(0x0505_079e)).on_mouse_down(
                MouseButton::Left,
                cx.listener(|this, _, _, cx| {
                    if this.new_project.as_ref().is_some_and(|d| !d.submitting) {
                        this.new_project = None;
                        this.restore_focus = true;
                        cx.notify();
                    }
                }),
            ))
            .child(
                div()
                    .id("new-project-dialog")
                    .occlude()
                    .w(r(650.))
                    .max_h(r(max_height))
                    .flex()
                    .flex_col()
                    .overflow_hidden()
                    .rounded(r(RADIUS_LG))
                    .border_1()
                    .border_color(palette.dialog_border)
                    .bg(palette.dialog)
                    .shadow(vec![BoxShadow {
                        color: fade(gpui_kit::black(), 0.48),
                        offset: point(px(0.), px(28.)),
                        blur_radius: px(70.),
                        spread_radius: px(0.),
                        inset: false,
                    }])
                    .child(header)
                    .child(
                        div().id("new-project-body").flex_1().min_h_0().overflow_y_scroll().child(
                            div()
                                .flex()
                                .flex_col()
                                .gap(r(22.))
                                .px(r(24.))
                                .pt(r(22.))
                                .pb(r(22.))
                                .child(title_field)
                                .child(folder_field)
                                .child(autofill)
                                .child(context),
                        ),
                    )
                    // The error and the buttons stay in view however far the form is scrolled.
                    .child(
                        div()
                            .flex()
                            .flex_col()
                            .gap(r(14.))
                            .px(r(24.))
                            .pt(r(16.))
                            .pb(r(20.))
                            .border_t_1()
                            .border_color(palette.border_soft)
                            .when_some(error, |this, error| this.child(error_note(error, &palette)))
                            .child(footer),
                    ),
            )
            .into_any_element()
    }
}

fn error_note(text: String, palette: &Palette) -> AnyElement {
    div()
        .px(r(11.))
        .py(r(9.))
        .rounded(r(7.))
        .border_1()
        .border_color(fade(palette.danger, 0.35))
        .bg(fade(palette.danger, 0.13))
        .text_size(r(11.5))
        .text_color(palette.danger)
        .child(text)
        .into_any_element()
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::api::SuggestedSettings;

    #[test]
    fn suggestions_fill_only_what_the_model_gave() {
        let mut settings = rules::default_settings();
        settings.additional_instructions = "Mine".into();
        let suggestion = ProjectSettingsSuggestion {
            title: Some("Housing".into()),
            settings: SuggestedSettings {
                tone: Some("Neutral".into()),
                language: Some("Spanish".into()),
                ..Default::default()
            },
            essay_file: None,
        };
        apply_suggestion(&mut settings, &suggestion);
        assert_eq!((settings.tone.as_str(), settings.language.as_str()), ("Neutral", "Spanish"));
        assert_eq!(settings.writing_style, "Formal");
        assert_eq!(settings.additional_instructions, "Mine");
        assert_eq!(suggestion_note(&suggestion), "Filled from your description. Review the fields before continuing.");
    }
}
