//! Settings (`components/settings/`): a dialog with two sections. "AI model":
//! a card per provider, chosen like a radio button once connected, and that
//! provider's models. The connect panel (`providers/ProviderAuthPanel.tsx`)
//! opens beside it: choose a way to connect, then an API key, a Google
//! sign-in in the browser, or the Ollama server address; and disconnect.
//! "Appearance" (native app only): the theme, light, dark or the system's, or a
//! custom one from a terminal colour scheme (`custom_theme`).

use std::time::Duration;

use gpui_kit::AnimationExt as _;
use gpui_kit::component::input::{Input, InputEvent, InputState};
use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    AnyElement, AppContext as _, BoxShadow, Context, Div, ElementId, Entity, FontWeight, HighlightStyle,
    InteractiveElement, InteractiveText, IntoElement, MouseButton, ParentElement, SharedString, Stateful,
    StatefulInteractiveElement, Styled, StyledText, Subscription, Task, UnderlineStyle, Window, div, point, px, rgba,
};

use crate::api::{
    ApiError, ConnectProviderInput, ConnectResult, ConnectableAuthMethod, OAuthState, ProviderModel, SupportedProvider,
};
use crate::app::CowriterApp;
use crate::providers::{self, DEFAULT_OLLAMA_SERVER_URL};
use crate::theme::{EditorThemeChoice, Palette, PaletteExt, RADIUS_CONTROL, RADIUS_LG, RADIUS_MD, ThemeChoice};
use crate::ui::FocusRing as _;
use crate::ui::{StatusTone, fade, icon, mix, r, status_glyph};

/// OAuth sign-in is checked every 2 s, for up to 5 minutes.
const OAUTH_POLL: Duration = Duration::from_secs(2);
const OAUTH_ATTEMPTS: usize = 150;

/// The dialog's sections, listed in its sidebar.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum SettingsSection {
    #[default]
    AiModel,
    Appearance,
}

impl SettingsSection {
    const ALL: [SettingsSection; 2] = [SettingsSection::AiModel, SettingsSection::Appearance];

    fn label(self) -> &'static str {
        match self {
            SettingsSection::AiModel => "AI model",
            SettingsSection::Appearance => "Appearance",
        }
    }

    fn icon(self) -> &'static str {
        match self {
            SettingsSection::AiModel => "data",
            SettingsSection::Appearance => "appearance",
        }
    }
}

#[derive(Default)]
pub struct SettingsDialog {
    pub section: SettingsSection,
    /// The themes folder's files, read when Appearance opens.
    themes: Option<Vec<crate::custom_theme::ThemeFile>>,
    /// Why a custom theme couldn't be chosen or added.
    theme_error: Option<String>,
    pub panel: Option<ProviderPanel>,
    /// The folded "can't use tools" models, opened or closed by the user.
    models_more_open: Option<bool>,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum AuthStep {
    Method,
    Credentials,
}

/// The connect panel for one provider. Dropping it cancels a connection
/// under way (its task).
pub struct ProviderPanel {
    provider_id: String,
    step: AuthStep,
    method: Option<ConnectableAuthMethod>,
    /// There was only one way to connect, so no method step.
    only_method: bool,
    oauth_waiting: bool,
    confirming_disconnect: bool,
    error: Option<String>,
    connecting: bool,
    disconnecting: bool,
    authorization_url: Option<String>,
    api_key: Entity<InputState>,
    server_url: Entity<InputState>,
    url_error: Option<&'static str>,
    _task: Option<Task<()>>,
    _subscriptions: Vec<Subscription>,
}

#[derive(Clone, Copy)]
pub enum ButtonKind {
    Primary,
    Secondary,
    Danger,
}

impl CowriterApp {
    fn chat_providers(&self) -> Vec<SupportedProvider> {
        let mut providers: Vec<SupportedProvider> =
            self.models.providers.iter().filter(|p| p.chat_supported).cloned().collect();
        providers.sort_by(|a, b| a.name.cmp(&b.name));
        providers
    }

    fn panel_mut(&mut self) -> Option<&mut ProviderPanel> {
        self.settings.as_mut()?.panel.as_mut()
    }

    fn open_provider_panel(&mut self, provider: &SupportedProvider, window: &mut Window, cx: &mut Context<Self>) {
        let methods = providers::connectable_methods(provider);
        let only = (methods.len() == 1).then(|| methods[0]);
        let connection = providers::connection_for(&provider.id, &self.models.connections);
        let api_key = cx.new(|cx| {
            InputState::new(window, cx).masked(true).placeholder(format!("Paste your {} API key", provider.name))
        });
        let initial_url = connection.and_then(|c| c.endpoint_url.clone()).unwrap_or(DEFAULT_OLLAMA_SERVER_URL.into());
        let server_url =
            cx.new(|cx| InputState::new(window, cx).placeholder(DEFAULT_OLLAMA_SERVER_URL).default_value(initial_url));
        let subscriptions = vec![
            cx.subscribe_in(&api_key, window, |this, _, event: &InputEvent, window, cx| match event {
                InputEvent::PressEnter { .. } => this.submit_credentials(window, cx),
                InputEvent::Change => cx.notify(),
                _ => {}
            }),
            cx.subscribe_in(&server_url, window, |this, _, event: &InputEvent, window, cx| match event {
                InputEvent::PressEnter { .. } => this.submit_credentials(window, cx),
                InputEvent::Change => {
                    if let Some(panel) = this.panel_mut() {
                        panel.url_error = None;
                    }
                    cx.notify();
                }
                _ => {}
            }),
        ];
        if let Some(only) = only {
            match only {
                ConnectableAuthMethod::ApiKey => api_key.update(cx, |s, cx| s.focus(window, cx)),
                ConnectableAuthMethod::Local => server_url.update(cx, |s, cx| s.focus(window, cx)),
                ConnectableAuthMethod::OAuth => {}
            }
        }
        let Some(settings) = &mut self.settings else { return };
        settings.panel = Some(ProviderPanel {
            provider_id: provider.id.clone(),
            step: if only.is_some() { AuthStep::Credentials } else { AuthStep::Method },
            method: only,
            only_method: only.is_some(),
            oauth_waiting: false,
            confirming_disconnect: false,
            error: None,
            connecting: false,
            disconnecting: false,
            authorization_url: None,
            api_key,
            server_url,
            url_error: None,
            _task: None,
            _subscriptions: subscriptions,
        });
        cx.notify();
    }

    fn close_provider_panel(&mut self, cx: &mut Context<Self>) {
        if let Some(settings) = &mut self.settings {
            settings.panel = None;
        }
        self.restore_focus = true;
        cx.notify();
    }

    /// Enter in a field, or the step's main button.
    fn submit_credentials(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        let Some(panel) = self.settings.as_ref().and_then(|s| s.panel.as_ref()) else { return };
        if panel.connecting || panel.step != AuthStep::Credentials {
            return;
        }
        let provider_id = panel.provider_id.clone();
        let mut input = ConnectProviderInput {
            provider_id,
            auth_method: match panel.method {
                Some(method) => method,
                None => return,
            },
            api_key: None,
            account_label: None,
            server_url: None,
        };
        match input.auth_method {
            ConnectableAuthMethod::ApiKey => {
                let key = panel.api_key.read(cx).value().trim().to_owned();
                if key.is_empty() {
                    return;
                }
                // The key isn't kept in the field once sent.
                panel.api_key.update(cx, |s, cx| s.set_value("", window, cx));
                input.api_key = Some(key);
            }
            ConnectableAuthMethod::Local => {
                let url = panel.server_url.read(cx).value().trim().to_owned();
                if url.is_empty() {
                    return;
                }
                if let Err(message) = providers::validate_server_url(&url) {
                    if let Some(panel) = self.panel_mut() {
                        panel.url_error = Some(message);
                    }
                    cx.notify();
                    return;
                }
                input.server_url = Some(url);
            }
            ConnectableAuthMethod::OAuth => {
                if let Some(panel) = self.panel_mut() {
                    panel.oauth_waiting = true;
                }
            }
        }
        self.connect(input, cx);
    }

    fn connect(&mut self, input: ConnectProviderInput, cx: &mut Context<Self>) {
        let client = self.client.clone();
        let provider_id = input.provider_id.clone();
        let task = cx.spawn(async move |this, cx| {
            let outcome: Result<(), String> = async {
                let connect_client = client.clone();
                let result = cx
                    .background_spawn(async move { connect_client.connect_provider(&input) })
                    .await
                    .map_err(|e| e.to_string())?;
                if let ConnectResult::Authorize(auth) = result {
                    let url = auth.authorization_url.clone();
                    this.update(cx, |this, cx| {
                        if let Some(panel) = this.panel_mut() {
                            panel.authorization_url = Some(url.clone());
                        }
                        cx.open_url(&url);
                        cx.notify();
                    })
                    .map_err(|e| e.to_string())?;
                    let mut connected = false;
                    for _ in 0..OAUTH_ATTEMPTS {
                        cx.background_executor().timer(OAUTH_POLL).await;
                        let (poll_client, provider, attempt) =
                            (client.clone(), auth.provider_id.clone(), auth.attempt_id.clone());
                        let status = cx
                            .background_spawn(async move { poll_client.oauth_connection_status(&provider, &attempt) })
                            .await
                            .map_err(|e| e.to_string())?;
                        match status.status {
                            OAuthState::Connected => {
                                connected = true;
                                break;
                            }
                            OAuthState::Error => {
                                return Err(status.error.unwrap_or_else(|| {
                                    "The provider reported an authentication error. Start sign-in again to retry."
                                        .into()
                                }));
                            }
                            OAuthState::Connecting => {}
                        }
                    }
                    if !connected {
                        return Err("Provider sign-in is still pending. Complete it in your browser, then refresh \
                                    providers."
                            .into());
                    }
                }
                // Reload rather than merge: a new key replaces the provider's old connection.
                let list_client = client.clone();
                let connections = cx
                    .background_spawn(async move { list_client.list_provider_connections() })
                    .await
                    .map_err(|e: ApiError| e.to_string())?;
                this.update(cx, |this, cx| this.set_connections(connections, cx)).map_err(|e| e.to_string())?;
                Ok(())
            }
            .await;
            this.update(cx, |this, cx| {
                let Some(panel) = this.panel_mut() else { return };
                if panel.provider_id != provider_id {
                    return;
                }
                match outcome {
                    Ok(()) => this.close_provider_panel(cx),
                    Err(message) => {
                        panel.connecting = false;
                        panel.oauth_waiting = false;
                        panel.authorization_url = None;
                        panel.error = Some(message);
                        cx.notify();
                    }
                }
            })
            .ok();
        });
        if let Some(panel) = self.panel_mut() {
            panel.connecting = true;
            panel.error = None;
            panel.authorization_url = None;
            panel._task = Some(task);
        }
        cx.notify();
    }

    fn disconnect(&mut self, connection_id: i64, cx: &mut Context<Self>) {
        let client = self.client.clone();
        let task = cx.spawn(async move |this, cx| {
            let result = cx
                .background_spawn(async move {
                    client.delete_provider_connection(connection_id)?;
                    client.list_provider_connections()
                })
                .await;
            this.update(cx, |this, cx| match result {
                Ok(connections) => {
                    this.set_connections(connections, cx);
                    this.close_provider_panel(cx);
                }
                Err(error) => {
                    if let Some(panel) = this.panel_mut() {
                        panel.disconnecting = false;
                        panel.error = Some(error.to_string());
                    }
                    cx.notify();
                }
            })
            .ok();
        });
        if let Some(panel) = self.panel_mut() {
            panel.disconnecting = true;
            panel.error = None;
            panel._task = Some(task);
        }
        cx.notify();
    }

    // Rendering

    /// The section list; the open section is highlighted.
    fn settings_sidebar(&self, palette: &Palette, cx: &mut Context<Self>) -> Div {
        let palette = *palette;
        let current = self.settings.as_ref().map(|s| s.section).unwrap_or_default();
        div()
            .w(r(190.))
            .flex_none()
            .flex()
            .flex_col()
            .gap(r(2.))
            .py(r(24.))
            .px(r(10.))
            .border_r_1()
            .border_color(palette.border_soft)
            .bg(palette.sidebar)
            .child(
                div()
                    .mx(r(10.))
                    .mb(r(16.))
                    .text_size(r(18.))
                    .font_weight(FontWeight::SEMIBOLD)
                    .text_color(palette.text)
                    .child("Settings"),
            )
            .children(SettingsSection::ALL.into_iter().map(|section| {
                let active = section == current;
                div()
                    .id(SharedString::from(format!("settings-section-{}", section.label())))
                    .min_h(r(34.))
                    .flex()
                    .items_center()
                    .gap(r(9.))
                    .px(r(10.))
                    .rounded(r(RADIUS_CONTROL))
                    .text_size(r(13.5))
                    .font_weight(FontWeight::MEDIUM)
                    .cursor_pointer()
                    .map(|this| {
                        if active {
                            this.bg(palette.active).text_color(palette.text)
                        } else {
                            this.text_color(palette.text_2).hover(move |s| s.bg(palette.hover).text_color(palette.text))
                        }
                    })
                    .focus_ring()
                    .on_click(cx.listener(move |this, _, _, cx| {
                        if let Some(settings) = &mut this.settings {
                            settings.section = section;
                            if section == SettingsSection::Appearance {
                                settings.themes = Some(crate::custom_theme::list());
                                settings.theme_error = None;
                            }
                            // The connect panel belongs to the AI model section.
                            if section != SettingsSection::AiModel {
                                settings.panel = None;
                            }
                        }
                        cx.notify();
                    }))
                    .child(icon(section.icon()).size(16.))
                    .child(section.label())
            }))
    }

    fn choose_theme(&mut self, choice: ThemeChoice, window: &mut Window, cx: &mut Context<Self>) {
        let error = self.set_theme(choice, window, cx).err();
        if let Some(settings) = &mut self.settings {
            settings.theme_error = error;
        }
        cx.notify();
    }

    /// Picks a theme file, copies it into the themes folder and switches to it.
    fn add_theme_file(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        let paths = cx.prompt_for_paths(gpui_kit::PathPromptOptions {
            files: true,
            directories: false,
            multiple: false,
            prompt: Some("Add theme".into()),
        });
        cx.spawn_in(window, async move |this, cx| {
            let Ok(Ok(Some(paths))) = paths.await else { return };
            let Some(path) = paths.into_iter().next() else { return };
            this.update_in(cx, |this, window, cx| {
                match crate::custom_theme::import(&path) {
                    Ok(name) => this.choose_theme(ThemeChoice::Custom(name), window, cx),
                    Err(error) => {
                        if let Some(settings) = &mut this.settings {
                            settings.theme_error = Some(format!("Couldn't add that theme. {error}"));
                        }
                    }
                }
                if let Some(settings) = &mut this.settings {
                    settings.themes = Some(crate::custom_theme::list());
                }
                cx.notify();
            })
            .ok();
        })
        .detach();
    }

    /// Settings → Appearance: the theme, as choices that work like radio buttons:
    /// the built-in ones, then the custom themes in the themes folder.
    fn render_appearance_settings(&self, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let chosen = self.theme_choice().clone();
        let dialog = self.settings.as_ref();
        let themes = dialog.and_then(|d| d.themes.clone()).unwrap_or_default();
        let error = dialog.and_then(|d| d.theme_error.clone());
        let card = |id: SharedString, choice: Option<ThemeChoice>, title: String, text: String, swatch: Div| {
            let selected = choice.as_ref() == Some(&chosen);
            let usable = choice.is_some();
            div()
                .id(id)
                .w(r(176.))
                .flex()
                .flex_col()
                .gap(r(10.))
                .p(r(12.))
                .rounded(r(RADIUS_MD))
                .border_1()
                .border_color(if selected { palette.accent } else { palette.border })
                .when(selected, |this| this.bg(fade(palette.accent, 0.08)))
                .when(usable, |this| {
                    this.cursor_pointer().when(!selected, |this| this.hover(move |s| s.bg(palette.hover))).focus_ring()
                })
                .when(!usable, |this| this.opacity(0.7))
                .when_some(choice, |this, choice| {
                    this.on_click(cx.listener(move |this, _, window, cx| this.choose_theme(choice.clone(), window, cx)))
                })
                .child(swatch)
                .child(
                    div()
                        .flex()
                        .items_center()
                        .justify_between()
                        .gap(r(6.))
                        .child(
                            div()
                                .min_w_0()
                                .truncate()
                                .text_size(r(13.5))
                                .font_weight(FontWeight::SEMIBOLD)
                                .text_color(palette.text)
                                .child(title),
                        )
                        .when(selected, |this| this.child(icon("check").size(14.).color(palette.accent))),
                )
                .child(div().text_size(r(12.5)).line_height(r(17.)).text_color(palette.text_2).child(text))
        };
        let built_in = ThemeChoice::BUILT_IN.map(|choice| {
            let (title, text) = match choice {
                ThemeChoice::Light => ("Light", "Dark text on a light background."),
                ThemeChoice::Dark => ("Dark", "Light text on a dark background."),
                _ => ("Match system", "Light or dark, following your computer's setting."),
            };
            let swatch = match choice {
                ThemeChoice::Light => theme_swatch(&[Palette::light()]),
                ThemeChoice::Dark => theme_swatch(&[Palette::dark()]),
                _ => theme_swatch(&[Palette::light(), Palette::dark()]),
            };
            card(format!("theme-{title}").into(), Some(choice), title.into(), text.into(), swatch)
        });
        let custom: Vec<_> = themes
            .iter()
            .map(|theme| match &theme.palette {
                Ok(colors) => card(
                    format!("theme-custom-{}", theme.name).into(),
                    Some(ThemeChoice::Custom(theme.name.clone())),
                    theme.name.clone(),
                    if colors.dark { "Custom, dark." } else { "Custom, light." }.into(),
                    theme_swatch(&[*colors]),
                ),
                Err(problem) => card(
                    format!("theme-custom-{}", theme.name).into(),
                    None,
                    theme.name.clone(),
                    format!("Can't be used: {problem}"),
                    div().h(r(64.)).rounded(r(6.)).border_1().border_dashed().border_color(palette.border),
                ),
            })
            .collect();
        // A chosen custom theme whose file is gone or broken: the system's look stands in.
        let missing = match &chosen {
            ThemeChoice::Custom(name) => match themes.iter().find(|t| &t.name == name) {
                None => Some(format!(
                    "The theme “{name}” isn't in the themes folder any more, so the system's look is used."
                )),
                Some(theme) if theme.palette.is_err() => {
                    Some(format!("The theme “{name}” can't be read, so the system's look is used."))
                }
                _ => None,
            },
            _ => None,
        };
        let folder = crate::custom_theme::themes_dir();
        let folder_label = folder
            .as_ref()
            .map_or("the themes folder".to_owned(), |dir| crate::format::display_path(&dir.to_string_lossy()));
        let small = |id: &'static str, label: &'static str| {
            div()
                .id(id)
                .h(r(30.))
                .px(r(12.))
                .flex()
                .items_center()
                .rounded(r(RADIUS_CONTROL))
                .border_1()
                .border_color(palette.border)
                .text_size(r(13.))
                .text_color(palette.text_2)
                .cursor_pointer()
                .hover(move |s| s.bg(palette.hover).text_color(palette.text))
                .child(label)
        };
        let app_palette = palette;
        let editor_chosen = self.editor_theme_choice();
        let editor_choices = EditorThemeChoice::ALL.map(|choice| {
            let selected = choice == editor_chosen;
            let text = match choice {
                EditorThemeChoice::White => "Pure white page with dark serif ink.",
                EditorThemeChoice::Sepia => "Soft warm paper for long reading.",
                EditorThemeChoice::Dark => "Low-glare dark editing canvas.",
                EditorThemeChoice::MatchApp => "Follows the main app theme.",
            };
            let swatch = theme_swatch(&[Palette::for_editor(choice, app_palette)]);
            div()
                .id(SharedString::from(format!("editor-theme-{}", choice.short_label())))
                .w(r(176.))
                .flex()
                .flex_col()
                .gap(r(10.))
                .p(r(12.))
                .rounded(r(RADIUS_MD))
                .border_1()
                .border_color(if selected { palette.accent } else { palette.border })
                .when(selected, |this| this.bg(fade(palette.accent, 0.08)))
                .cursor_pointer()
                .when(!selected, |this| this.hover(move |s| s.bg(palette.hover)))
                .focus_ring()
                .on_click(cx.listener(move |this, _, window, cx| this.set_editor_theme(choice, window, cx)))
                .child(swatch)
                .child(
                    div()
                        .flex()
                        .items_center()
                        .justify_between()
                        .gap(r(6.))
                        .child(
                            div()
                                .min_w_0()
                                .truncate()
                                .text_size(r(13.5))
                                .font_weight(FontWeight::SEMIBOLD)
                                .text_color(palette.text)
                                .child(choice.label()),
                        )
                        .when(selected, |this| this.child(icon("check").size(14.).color(palette.accent))),
                )
                .child(div().text_size(r(12.5)).line_height(r(17.)).text_color(palette.text_2).child(text))
        });
        div()
            .flex()
            .flex_col()
            .child(
                div()
                    .text_size(r(22.))
                    .font_weight(FontWeight::SEMIBOLD)
                    .text_color(palette.text)
                    .child("Appearance"),
            )
            .child(
                div()
                    .mt(r(6.))
                    .text_size(r(13.5))
                    .text_color(palette.text_2)
                    .child("How Cowriter looks on this computer."),
            )
            .child(
                div()
                    .mt(r(26.))
                    .child(legend("Theme", &palette))
                    .child(div().flex().flex_wrap().gap(r(10.)).children(built_in)),
            )
            .child(
                div()
                    .mt(r(26.))
                    .child(legend("Editor colour scheme", &palette))
                    .child(div().flex().flex_wrap().gap(r(10.)).children(editor_choices)),
            )
            .child(
                div()
                    .mt(r(26.))
                    .flex()
                    .flex_col()
                    .gap(r(10.))
                    .child(legend("Custom themes", &palette).mb(r(0.)))
                    .child(
                        div()
                            .text_size(r(13.))
                            .line_height(r(19.))
                            .text_color(palette.text_2)
                            .child(format!(
                                "Terminal colour schemes in Ghostty's format (lines like “background = #282a36” and “palette = 4=#bd93f9”). Add one here, or put the files in {folder_label}."
                            )),
                    )
                    .children(missing.map(|text| callout_owned("Custom theme unavailable".into(), text.into(), None, &palette)))
                    .children(error.map(|text| callout_owned("Theme not added".into(), text.into(), None, &palette)))
                    .when(!custom.is_empty(), |this| this.child(div().flex().flex_wrap().gap(r(10.)).children(custom)))
                    .child(
                        div()
                            .flex()
                            .gap(r(8.))
                            .child(
                                small("theme-add", "Add theme file…")
                                    .focus_ring()
                                    .on_click(cx.listener(|this, _, window, cx| this.add_theme_file(window, cx))),
                            )
                            .when_some(folder, |this, folder| {
                                this.child(small("theme-folder", "Open themes folder").focus_ring().on_click(cx.listener(
                                    move |_, _, _, cx| {
                                        std::fs::create_dir_all(&folder).ok();
                                        cx.open_with_system(&folder);
                                    },
                                )))
                            })
                            .child(small("theme-reload", "Reload").focus_ring().on_click(cx.listener(|this, _, _, cx| {
                                if let Some(settings) = &mut this.settings {
                                    settings.themes = Some(crate::custom_theme::list());
                                    settings.theme_error = None;
                                }
                                cx.notify();
                            }))),
                    ),
            )
            .into_any_element()
    }

    pub fn render_settings(&mut self, window: &mut Window, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let viewport = window.viewport_size();
        let (vw, vh) =
            (f32::from(viewport.width) / self.zoom_factor(), f32::from(viewport.height) / self.zoom_factor());
        let panel_open = self.settings.as_ref().is_some_and(|s| s.panel.is_some());
        let stage_width = if panel_open { (vw - 48.).min(1240.) } else { (vw - 48.).min(840.) };
        let max_height = vh - 48.;

        let settings_panel = div()
            .flex_1()
            .min_w_0()
            .max_w(r(840.))
            .flex()
            .overflow_hidden()
            .border_1()
            .border_color(palette.dialog_border)
            .bg(palette.dialog)
            .map(|this| if panel_open { this.rounded_l(r(RADIUS_LG)) } else { this.rounded(r(RADIUS_LG)) })
            .child(self.settings_sidebar(&palette, cx))
            .child(
                div()
                    .id("settings-content")
                    .relative()
                    .flex_1()
                    .min_w_0()
                    .overflow_y_scroll()
                    .pt(r(28.))
                    .px(r(30.))
                    .pb(r(30.))
                    .child(match self.settings.as_ref().map(|s| s.section).unwrap_or_default() {
                        SettingsSection::AiModel => self.render_ai_settings(window, cx),
                        SettingsSection::Appearance => self.render_appearance_settings(cx),
                    })
                    .when(!panel_open, |this| {
                        this.child(
                            close_button("settings-close", &palette)
                                .absolute()
                                .top(r(14.))
                                .right(r(14.))
                                .focus_ring()
                                .on_click(cx.listener(|this, _, _, cx| this.close_settings(cx))),
                        )
                    }),
            );

        let provider_panel = if panel_open { Some(self.render_provider_panel(cx)) } else { None };

        div()
            .absolute()
            .inset_0()
            .flex()
            .items_center()
            .justify_center()
            .p(r(24.))
            .child(
                // With the connect panel open, a stray click outside must not throw away a
                // half-typed key or address: it closes through Cancel, × or Escape instead.
                div().id("settings-mask").absolute().inset_0().bg(rgba(0x0505_079e)).on_mouse_down(
                    MouseButton::Left,
                    cx.listener(|this, _, _, cx| {
                        if this.settings.as_ref().is_some_and(|s| s.panel.is_none()) {
                            this.close_settings(cx);
                        }
                    }),
                ),
            )
            .child(
                div()
                    .id("settings-stage")
                    .occlude()
                    .w(r(stage_width))
                    .h(r(max_height.min(640.)))
                    .max_h(r(max_height))
                    .flex()
                    .shadow(vec![BoxShadow {
                        color: fade(gpui_kit::black(), 0.48),
                        offset: point(px(0.), px(28.)),
                        blur_radius: px(70.),
                        spread_radius: px(0.),
                        inset: false,
                    }])
                    .rounded(r(RADIUS_LG))
                    .child(settings_panel)
                    .children(provider_panel),
            )
            .into_any_element()
    }

    fn render_ai_settings(&mut self, _: &mut Window, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let mut page =
            div()
                .flex()
                .flex_col()
                .child(
                    div()
                        .mr(r(40.))
                        .mb(r(6.))
                        .text_size(r(20.))
                        .font_weight(FontWeight::SEMIBOLD)
                        .text_color(palette.text)
                        .child("Which AI writes with you"),
                )
                .child(div().text_color(palette.text_2).text_size(r(13.5)).line_height(r(20.)).child(
                    "It answers your questions in the chat and proofreads your drafts. The writing stays yours.",
                ));

        if let Some(error) = self.models.providers_error.clone() {
            // Nothing below can be trusted without the providers: say so once, with a way forward.
            let retry = self.retry_button(cx);
            return page
                .child(div().mt(r(22.)).child(callout(
                    "Can't load your AI settings.",
                    error.into(),
                    Some(retry),
                    &palette,
                )))
                .into_any_element();
        }

        // Where it runs.
        let loading = self.models.providers_loading && !self.models.refreshing;
        let mut places = div().mt(r(26.)).flex().flex_col().child(legend("Where it runs", &palette));
        if loading {
            places = places.child(status_text("Loading…", &palette));
        } else {
            let cards: Vec<AnyElement> =
                self.chat_providers().iter().map(|provider| self.render_place(provider, cx)).collect();
            places = places.child(div().flex().flex_wrap().gap(r(10.)).children(cards));
        }
        page = page.child(places);
        if !loading {
            page = page.child(self.render_models(cx));
        }
        page.into_any_element()
    }

    fn render_place(&self, provider: &SupportedProvider, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let place = providers::place_of(provider);
        let connection = providers::connection_for(&provider.id, &self.models.connections).cloned();
        let chosen = connection.as_ref().is_some_and(|c| Some(c.id) == self.active_connection_id());
        let connecting = self
            .settings
            .as_ref()
            .and_then(|s| s.panel.as_ref())
            .is_some_and(|p| p.provider_id == provider.id && p.connecting);

        let body = div()
            .flex_1()
            .flex()
            .flex_col()
            .gap(r(3.))
            .pt(r(14.))
            .px(r(14.))
            .pb(r(10.))
            .child(
                div()
                    .flex()
                    .items_center()
                    .gap(r(7.))
                    .text_color(palette.text)
                    .text_size(r(14.5))
                    .font_weight(FontWeight::SEMIBOLD)
                    .child(icon(if place.local { "local" } else { "cloud" }).size(16.).color(palette.text_2))
                    .child(provider.name.clone()),
            )
            .child(
                div()
                    .text_color(palette.text_2)
                    .text_size(r(13.))
                    .font_weight(FontWeight::MEDIUM)
                    .child(if place.local { "On this computer" } else { "Cloud service" }),
            )
            .child(
                div().mt(r(4.)).text_color(palette.text_2).text_size(r(13.)).line_height(r(18.8)).child(place.privacy),
            );

        let open_provider = {
            let provider = provider.clone();
            cx.listener(move |this, _, window, cx| this.open_provider_panel(&provider, window, cx))
        };
        let actions = div()
            .min_h(r(40.))
            .flex()
            .items_center()
            .justify_between()
            .gap(r(8.))
            .pl(r(14.))
            .pr(r(8.))
            .pb(r(8.))
            .child(
                div()
                    .text_size(r(12.5))
                    .map(|this| {
                        if chosen {
                            this.text_color(palette.accent).font_weight(FontWeight::MEDIUM)
                        } else {
                            this.text_color(palette.text_3)
                        }
                    })
                    .child(match (&connection, chosen) {
                        (Some(_), true) => "In use",
                        (Some(_), false) => "Connected",
                        (None, _) => "Not connected",
                    }),
            )
            .child(match &connection {
                Some(c) => small_button(
                    SharedString::from(format!("manage-{}", provider.id)),
                    providers::manage_label(provider, c),
                    false,
                    &palette,
                )
                .focus_ring()
                .on_click(open_provider)
                .into_any_element(),
                None => small_button(
                    SharedString::from(format!("connect-{}", provider.id)),
                    if connecting { "Connecting…" } else { "Connect" },
                    true,
                    &palette,
                )
                .when(connecting, |this| this.opacity(0.6))
                .when(!connecting, |this| this.focus_ring().on_click(open_provider))
                .into_any_element(),
            });

        let card = div()
            .id(SharedString::from(format!("place-{}", provider.id)))
            .flex_grow(1.)
            .flex_basis(r(220.))
            .min_w(r(220.))
            .flex()
            .flex_col()
            .border_1()
            .rounded(r(RADIUS_MD))
            .map(|this| {
                if chosen {
                    this.border_color(palette.accent).bg(mix(palette.accent, palette.elevated, 0.09))
                } else {
                    this.border_color(palette.border).bg(palette.elevated)
                }
            });
        match connection {
            Some(c) => {
                let id = c.id;
                card.child(
                    div()
                        .id(SharedString::from(format!("choose-{}", provider.id)))
                        .flex_1()
                        .flex()
                        .cursor_pointer()
                        .focus_ring()
                        .on_click(cx.listener(move |this, _, _, cx| this.select_connection(id, cx)))
                        .child(body),
                )
                .when(!chosen, |this| this.hover(move |style| style.border_color(palette.field_border)))
                .child(actions)
                .into_any_element()
            }
            None => card.child(body).child(actions).into_any_element(),
        }
    }

    fn render_models(&self, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let active = self.active_connection().cloned();
        let provider = active.as_ref().and_then(|c| self.models.providers.iter().find(|p| p.id == c.provider_id));
        let is_ollama = provider.is_some_and(|p| p.id == "ollama");
        let models: &[ProviderModel] = if self.models.models_connection.is_some() { &self.models.models } else { &[] };
        let selected = self.selected_model_id();
        let groups = providers::group_models(models, selected);

        let mut section = div().mt(r(26.)).flex().flex_col().gap(r(8.)).child(legend("Model", &palette));
        if let Some(error) = self.models.models_error.clone() {
            let (title, text): (String, SharedString) = if is_ollama {
                (
                    "Can't reach Ollama.".into(),
                    "Check that it's running: open the Ollama app, or run `ollama serve` in a terminal.".into(),
                )
            } else {
                (format!("Can't load {} models.", provider.map_or("the", |p| p.name.as_str())), error.into())
            };
            let retry = self.retry_button(cx);
            section = section.child(callout_owned(title, text, Some(retry), &palette));
        }
        if groups.selected_no_tools {
            section = section.child(callout(
                "This model can't use tools, so chat and proofreading won't work with it.",
                "Cowriter uses tools to search your sources and read your project's files. Choose another model."
                    .into(),
                None,
                &palette,
            ));
        }
        if active.is_none() {
            return section
                .child(status_text("Connect where it runs, above, to choose a model.", &palette))
                .into_any_element();
        }
        if self.models.models_loading || (self.models.models_connection.is_none() && self.models.models_error.is_none())
        {
            return section.child(status_text("Loading models…", &palette)).into_any_element();
        }
        if models.is_empty() {
            if self.models.models_error.is_none() {
                let text = if is_ollama {
                    "Ollama has no chat models yet. Download one in a terminal, for example `ollama pull qwen3.5:4b`."
                        .to_owned()
                } else {
                    format!("{} offers no chat models.", provider.map_or("This provider", |p| p.name.as_str()))
                };
                section = section.child(status_text(text, &palette));
            }
            return section.into_any_element();
        }

        if !groups.shown.is_empty() {
            section = section.child(
                div()
                    .flex()
                    .flex_col()
                    .gap(r(2.))
                    .children(groups.shown.iter().map(|model| model_row(model, selected, &palette, cx))),
            );
        }
        if groups.usable == 0 && !groups.selected_no_tools {
            section = section
                .child(status_text("None of these models can use tools, which chat and proofreading need.", &palette));
        }
        if !groups.folded.is_empty() {
            let open = self.settings.as_ref().and_then(|s| s.models_more_open).unwrap_or(groups.usable == 0);
            let count = groups.folded.len();
            let label = if count == 1 {
                "1 model can't use tools".to_owned()
            } else {
                format!("{count} models can't use tools")
            };
            section = section.child(
                div()
                    .id("models-more")
                    .mt(r(6.))
                    .flex()
                    .items_center()
                    .gap(r(6.))
                    .self_start()
                    .px(r(12.))
                    .py(r(6.))
                    .rounded(r(RADIUS_CONTROL))
                    .text_color(palette.text_3)
                    .text_size(r(13.))
                    .cursor_pointer()
                    .hover(move |style| style.bg(palette.hover).text_color(palette.text_2))
                    .focus_ring()
                    .on_click(cx.listener(move |this, _, _, cx| {
                        if let Some(settings) = &mut this.settings {
                            settings.models_more_open = Some(!open);
                        }
                        cx.notify();
                    }))
                    .child(icon(if open { "chevron-down" } else { "chevron-right" }).size(14.))
                    .child(label),
            );
            if open {
                section = section.child(
                    div()
                        .flex()
                        .flex_col()
                        .gap(r(2.))
                        .children(groups.folded.iter().map(|model| model_row(model, selected, &palette, cx))),
                );
            }
        }
        section.into_any_element()
    }

    fn retry_button(&self, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let refreshing = self.models.refreshing;
        div()
            .id("settings-retry")
            .mt(r(8.))
            .self_start()
            .h(r(28.))
            .px(r(10.))
            .flex()
            .items_center()
            .gap(r(6.))
            .rounded(r(RADIUS_CONTROL))
            .border_1()
            .border_color(palette.border)
            .text_color(palette.text)
            .text_size(r(12.5))
            .font_weight(FontWeight::MEDIUM)
            .cursor_pointer()
            .hover(move |style| style.bg(palette.hover))
            .when(refreshing, |this| this.opacity(0.6))
            .when(!refreshing, |this| {
                this.focus_ring().on_click(cx.listener(|this, _, _, cx| this.refresh_ai_settings(cx)))
            })
            .child(icon("refresh").size(14.))
            .child(if refreshing { "Checking…" } else { "Try again" })
            .into_any_element()
    }

    fn render_provider_panel(&self, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let Some(panel) = self.settings.as_ref().and_then(|s| s.panel.as_ref()) else {
            return div().into_any_element();
        };
        let Some(provider) = self.models.providers.iter().find(|p| p.id == panel.provider_id).cloned() else {
            return div().into_any_element();
        };
        let connection = providers::connection_for(&provider.id, &self.models.connections).cloned();
        let title = providers::panel_title(&provider, connection.as_ref(), panel.method);

        let header = div()
            .min_h(r(60.))
            .flex_none()
            .flex()
            .items_center()
            .justify_between()
            .gap(r(15.))
            .px(r(16.))
            .py(r(13.))
            .border_b_1()
            .border_color(palette.border_soft)
            .child(div().text_size(r(16.)).font_weight(FontWeight::SEMIBOLD).child(title))
            .child(
                close_button("provider-close", &palette)
                    .focus_ring()
                    .on_click(cx.listener(|this, _, _, cx| this.close_provider_panel(cx))),
            );

        let error = panel.error.clone().map(|error| {
            div()
                .mt(r(12.))
                .mx(r(16.))
                .px(r(11.))
                .py(r(10.))
                .border_1()
                .border_color(palette.danger_border)
                .rounded(r(RADIUS_MD))
                .bg(palette.danger_surface)
                .text_color(palette.danger)
                .text_size(r(12.5))
                .line_height(r(18.8))
                .child(
                    div()
                        .flex()
                        .flex_wrap()
                        .gap(r(4.))
                        .child(div().font_weight(FontWeight::SEMIBOLD).child(if panel.confirming_disconnect {
                            "Couldn't disconnect."
                        } else {
                            "Couldn't connect."
                        }))
                        .child(error),
                )
        });

        let step = match (panel.step, panel.method) {
            (AuthStep::Method, _) => self.render_method_step(&provider, cx),
            (AuthStep::Credentials, Some(ConnectableAuthMethod::ApiKey)) => {
                self.render_api_key_step(&provider, connection.is_some(), cx)
            }
            (AuthStep::Credentials, Some(ConnectableAuthMethod::OAuth)) => self.render_oauth_step(&provider, cx),
            (AuthStep::Credentials, Some(ConnectableAuthMethod::Local)) => {
                self.render_server_step(connection.as_ref().and_then(|c| c.endpoint_url.as_ref()).is_some(), cx)
            }
            (AuthStep::Credentials, None) => div().into_any_element(),
        };

        let disconnect = connection.map(|connection| {
            let id = connection.id;
            let section =
                div().flex_none().pt(r(12.)).px(r(18.)).pb(r(16.)).border_t_1().border_color(palette.border_soft);
            if panel.confirming_disconnect {
                section
                    .child(div().mb(r(10.)).text_color(palette.text_2).text_size(r(13.)).line_height(r(19.5)).child({
                        let question = format!("Disconnect {}?", provider.name);
                        let bold = 0..question.len();
                        let text = format!(
                            "{question} {} Projects that search their documents with it will need a search \
                                     model chosen again.",
                            providers::disconnect_consequence(&provider)
                        );
                        let style = HighlightStyle {
                            color: Some(palette.text),
                            font_weight: Some(FontWeight::SEMIBOLD),
                            ..Default::default()
                        };
                        StyledText::new(text).with_highlights([(bold, style)])
                    }))
                    .child(
                        div()
                            .flex()
                            .justify_end()
                            .gap(r(7.))
                            .child(
                                button("keep-it", "Keep it", ButtonKind::Secondary, panel.disconnecting, &palette)
                                    .when(!panel.disconnecting, |this| {
                                        this.focus_ring().on_click(cx.listener(|this, _, _, cx| {
                                            if let Some(panel) = this.panel_mut() {
                                                panel.error = None;
                                                panel.confirming_disconnect = false;
                                            }
                                            cx.notify();
                                        }))
                                    }),
                            )
                            .child(
                                button(
                                    "disconnect",
                                    if panel.disconnecting { "Disconnecting…" } else { "Disconnect" },
                                    ButtonKind::Danger,
                                    panel.disconnecting,
                                    &palette,
                                )
                                .when(!panel.disconnecting, |this| {
                                    this.focus_ring()
                                        .on_click(cx.listener(move |this, _, _, cx| this.disconnect(id, cx)))
                                }),
                            ),
                    )
            } else {
                section.child(
                    div()
                        .id("disconnect-start")
                        .ml(r(-10.))
                        .self_start()
                        .h(r(30.))
                        .px(r(10.))
                        .flex()
                        .items_center()
                        .rounded(r(RADIUS_CONTROL))
                        .text_color(palette.danger)
                        .text_size(r(13.))
                        .font_weight(FontWeight::MEDIUM)
                        .cursor_pointer()
                        .hover(move |style| style.bg(palette.hover))
                        .focus_ring()
                        .on_click(cx.listener(|this, _, _, cx| {
                            if let Some(panel) = this.panel_mut() {
                                panel.error = None;
                                panel.confirming_disconnect = true;
                            }
                            cx.notify();
                        }))
                        .child(format!("Disconnect {}…", provider.name)),
                )
            }
        });

        div()
            .w(r(380.))
            .flex_none()
            .flex()
            .flex_col()
            .overflow_hidden()
            .border_1()
            .border_l_0()
            .border_color(palette.dialog_border)
            .rounded_r(r(RADIUS_LG))
            .bg(palette.dialog)
            .child(header)
            .children(error)
            .child(div().id("provider-step").flex_1().min_h_0().overflow_y_scroll().child(step))
            .children(disconnect)
            // `provider-panel-in`: it slides out from behind the dialog.
            .relative()
            .with_animation(
                SharedString::from(format!("provider-panel-{}", provider.id)),
                crate::motion::EASE_OUT.animation(160),
                |panel, t| panel.opacity(t).left(px(-18. * (1. - t))),
            )
            .into_any_element()
    }

    fn render_method_step(&self, provider: &SupportedProvider, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let Some(panel) = self.settings.as_ref().and_then(|s| s.panel.as_ref()) else {
            return div().into_any_element();
        };
        let selected = panel.method;
        let options = provider.auth_methods.iter().map(|method| {
            let connectable = providers::connectable(method, &provider.id);
            let checked = connectable.is_some() && connectable == selected;
            div()
                .id(SharedString::from(format!("method-{method}")))
                .flex()
                .items_start()
                .gap(r(10.))
                .p(r(11.))
                .border_1()
                .rounded(r(RADIUS_MD))
                .map(|this| {
                    if checked {
                        this.border_color(palette.field_border).bg(palette.active)
                    } else {
                        this.border_color(palette.border).bg(palette.elevated)
                    }
                })
                .map(|this| match connectable {
                    Some(method) => this.cursor_pointer().focus_ring().on_click(cx.listener(move |this, _, _, cx| {
                        if let Some(panel) = this.panel_mut() {
                            panel.error = None;
                            panel.method = Some(method);
                        }
                        cx.notify();
                    })),
                    None => this.opacity(0.5),
                })
                .child(radio(checked, &palette).mt(r(2.)))
                .child(
                    div()
                        .flex()
                        .flex_col()
                        .gap(r(3.))
                        .child(
                            div()
                                .text_size(r(13.5))
                                .font_weight(FontWeight::SEMIBOLD)
                                .child(providers::auth_method_label(method)),
                        )
                        .child(
                            div().text_color(palette.text_3).text_size(r(12.5)).line_height(r(18.)).child(
                                connectable.map_or(
                                    "This flow is not available in the app.",
                                    providers::auth_method_description,
                                ),
                            ),
                        ),
                )
        });
        step_body()
            .child(step_heading(Some("Step 1 of 2"), "How do you want to connect?", None, &palette))
            .child(div().mt(r(20.)).flex().flex_col().gap(r(7.)).children(options))
            .child(
                actions_row()
                    .child(
                        button("method-cancel", "Cancel", ButtonKind::Secondary, false, &palette)
                            .focus_ring()
                            .on_click(cx.listener(|this, _, _, cx| this.close_provider_panel(cx))),
                    )
                    .child(
                        button("method-continue", "Continue", ButtonKind::Primary, selected.is_none(), &palette).when(
                            selected.is_some(),
                            |this| {
                                this.focus_ring().on_click(cx.listener(|this, _, window, cx| {
                                    let Some(panel) = this.panel_mut() else { return };
                                    panel.step = AuthStep::Credentials;
                                    match panel.method {
                                        Some(ConnectableAuthMethod::ApiKey) => {
                                            let input = panel.api_key.clone();
                                            input.update(cx, |s, cx| s.focus(window, cx));
                                        }
                                        Some(ConnectableAuthMethod::Local) => {
                                            let input = panel.server_url.clone();
                                            input.update(cx, |s, cx| s.focus(window, cx));
                                        }
                                        _ => {}
                                    }
                                    cx.notify();
                                }))
                            },
                        ),
                    ),
            )
            .into_any_element()
    }

    /// Back to the method step, or Cancel when there was only one method.
    fn back_button(&self, id: &'static str, disabled: bool, cx: &mut Context<Self>) -> Stateful<Div> {
        let palette = *cx.palette();
        let only = self.settings.as_ref().and_then(|s| s.panel.as_ref()).is_none_or(|p| p.only_method);
        button(id, if only { "Cancel" } else { "Back" }, ButtonKind::Secondary, disabled, &palette).when(
            !disabled,
            |this| {
                this.focus_ring().on_click(cx.listener(move |this, _, _, cx| {
                    if only {
                        this.close_provider_panel(cx);
                    } else if let Some(panel) = this.panel_mut() {
                        panel.error = None;
                        panel.oauth_waiting = false;
                        panel.step = AuthStep::Method;
                        cx.notify();
                    }
                }))
            },
        )
    }

    fn step_label(&self) -> Option<&'static str> {
        let only = self.settings.as_ref().and_then(|s| s.panel.as_ref()).is_none_or(|p| p.only_method);
        (!only).then_some("Step 2 of 2")
    }

    fn render_api_key_step(&self, provider: &SupportedProvider, replacing: bool, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let Some(panel) = self.settings.as_ref().and_then(|s| s.panel.as_ref()) else {
            return div().into_any_element();
        };
        let name = provider.name.clone();
        let empty = panel.api_key.read(cx).value().trim().is_empty();
        let connecting = panel.connecting;
        let help: AnyElement = match providers::key_help(&provider.id) {
            // One sentence with the address as a link, wrapping like prose.
            Some((url, label)) => {
                let before = "Create one at ";
                let text =
                    format!("{before}{label}, which opens in your browser. Using {name} is billed to that account.");
                let link = before.len()..before.len() + label.len();
                let style = HighlightStyle {
                    color: Some(palette.accent),
                    underline: Some(UnderlineStyle { thickness: px(1.), color: Some(palette.accent), wavy: false }),
                    ..Default::default()
                };
                InteractiveText::new("key-help", StyledText::new(text).with_highlights([(link.clone(), style)]))
                    .on_click(vec![link], move |_, _, cx| cx.open_url(url))
                    .into_any_element()
            }
            None => div()
                .child(format!("Create one in your {name} account. Using {name} is billed to that account."))
                .into_any_element(),
        };
        step_body()
            .gap(r(14.))
            .child(step_heading(
                self.step_label(),
                &if replacing { format!("Paste a new {name} API key") } else { format!("Paste your {name} API key") },
                Some(help),
                &palette,
            ))
            .child(field("API key", Input::new(&panel.api_key).disabled(connecting).into_any_element(), &palette))
            .child(field_note(
                if replacing {
                    "Cowriter keeps the key in your system's keychain on this computer, not in its own files. The old \
                     key is removed once the new one works."
                } else {
                    "Cowriter keeps the key in your system's keychain on this computer, not in its own files."
                },
                &palette,
            ))
            .child(
                actions_row().child(self.back_button("key-back", connecting, cx)).child(
                    button(
                        "key-submit",
                        if connecting {
                            "Checking key…"
                        } else if replacing {
                            "Save key"
                        } else {
                            "Connect"
                        },
                        ButtonKind::Primary,
                        connecting || empty,
                        &palette,
                    )
                    .when(!connecting && !empty, |this| {
                        this.focus_ring()
                            .on_click(cx.listener(|this, _, window, cx| this.submit_credentials(window, cx)))
                    }),
                ),
            )
            .into_any_element()
    }

    fn render_server_step(&self, editing: bool, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let Some(panel) = self.settings.as_ref().and_then(|s| s.panel.as_ref()) else {
            return div().into_any_element();
        };
        let connecting = panel.connecting;
        let empty = panel.server_url.read(cx).value().trim().is_empty();
        step_body()
            .gap(r(14.))
            .child(step_heading(
                self.step_label(),
                "Ollama server address",
                Some(
                    div()
                        .child(
                            "Ollama runs your models on this computer. If it isn't installed yet, get it from \
                             ollama.com, open it, and leave the address below as it is unless you changed it.",
                        )
                        .into_any_element(),
                ),
                &palette,
            ))
            .child(field("Server URL", Input::new(&panel.server_url).disabled(connecting).into_any_element(), &palette))
            .when_some(panel.url_error, |this, error| {
                this.child(field_note(error, &palette).text_color(palette.danger))
            })
            .child(field_note("Cowriter checks that the server answers. No key or password is needed.", &palette))
            .child(
                actions_row().child(self.back_button("server-back", connecting, cx)).child(
                    button(
                        "server-submit",
                        if connecting {
                            "Checking server…"
                        } else if editing {
                            "Save"
                        } else {
                            "Connect"
                        },
                        ButtonKind::Primary,
                        connecting || empty,
                        &palette,
                    )
                    .when(!connecting && !empty, |this| {
                        this.focus_ring()
                            .on_click(cx.listener(|this, _, window, cx| this.submit_credentials(window, cx)))
                    }),
                ),
            )
            .into_any_element()
    }

    fn render_oauth_step(&self, provider: &SupportedProvider, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let Some(panel) = self.settings.as_ref().and_then(|s| s.panel.as_ref()) else {
            return div().into_any_element();
        };
        let account = providers::oauth_provider_name(&provider.name);
        let visual = |waiting: bool| {
            div()
                .size(r(60.))
                .mt(r(16.))
                .mb(r(18.))
                .flex()
                .items_center()
                .justify_center()
                .border_1()
                .border_color(palette.border)
                .rounded(r(16.))
                .bg(palette.elevated)
                .child(if waiting {
                    status_glyph(StatusTone::Running, 26., palette.accent)
                } else {
                    div().size(r(24.)).rounded_full().border_2().border_color(palette.text_3).into_any_element()
                })
        };
        let body = step_body().items_center().text_center();
        if panel.oauth_waiting {
            let url = panel.authorization_url.clone();
            return body
                .child(visual(true))
                .child(step_heading(
                    None,
                    "Waiting for you to sign in",
                    Some(
                        div()
                            .child("Finish signing in in your browser. This panel updates by itself when you're done.")
                            .into_any_element(),
                    ),
                    &palette,
                ))
                .child(
                    div()
                        .mt(r(14.))
                        .text_color(palette.text_3)
                        .text_size(r(12.5))
                        .child("Don't see the sign-in page? Open it again below."),
                )
                .child(
                    actions_row()
                        .justify_center()
                        .when_some(url, |this, url| {
                            this.child(
                                button("oauth-reopen", "Open browser again", ButtonKind::Secondary, false, &palette)
                                    .focus_ring()
                                    .on_click(move |_, _, cx| cx.open_url(&url)),
                            )
                        })
                        .child(
                            button("oauth-cancel", "Cancel", ButtonKind::Secondary, false, &palette)
                                .focus_ring()
                                .on_click(cx.listener(|this, _, _, cx| this.close_provider_panel(cx))),
                        ),
                )
                .into_any_element();
        }
        let connecting = panel.connecting;
        body.child(visual(false))
            .child(step_heading(
                self.step_label(),
                "Sign in using your browser",
                Some(
                    div()
                        .child(format!(
                            "You'll be redirected to your browser to sign in with {account} and authorize Cowriter."
                        ))
                        .into_any_element(),
                ),
                &palette,
            ))
            .child(
                div()
                    .mt(r(14.))
                    .text_color(palette.text_3)
                    .text_size(r(12.5))
                    .child(format!("You sign in on {account}'s own page. Cowriter never sees your password.")),
            )
            .child(
                actions_row().justify_center().child(self.back_button("oauth-back", connecting, cx)).child(
                    button(
                        "oauth-sign-in",
                        if connecting { "Opening browser…".to_owned() } else { format!("Sign in with {account}") },
                        ButtonKind::Primary,
                        connecting,
                        &palette,
                    )
                    .when(!connecting, |this| {
                        this.focus_ring()
                            .on_click(cx.listener(|this, _, window, cx| this.submit_credentials(window, cx)))
                    }),
                ),
            )
            .into_any_element()
    }

    pub fn zoom_factor(&self) -> f32 {
        self.zoom_level()
    }
}

/// A small picture of a theme: a window in its colours, side by side for the system choice.
fn theme_swatch(palettes: &[Palette]) -> Div {
    let preview = |palette: Palette| {
        div()
            .flex_1()
            .h_full()
            .flex()
            .bg(palette.bg)
            .child(div().w(r(18.)).h_full().bg(palette.sidebar).border_r_1().border_color(palette.border_soft))
            .child(
                div()
                    .flex_1()
                    .flex()
                    .flex_col()
                    .gap(r(5.))
                    .p(r(8.))
                    .child(div().w(r(34.)).h(r(5.)).rounded(r(3.)).bg(palette.text))
                    .child(div().w(r(52.)).h(r(4.)).rounded(r(3.)).bg(palette.text_3))
                    .child(div().w(r(44.)).h(r(4.)).rounded(r(3.)).bg(palette.text_3))
                    .child(div().mt(r(3.)).w(r(22.)).h(r(7.)).rounded(r(4.)).bg(palette.accent)),
            )
    };
    div()
        .h(r(64.))
        .flex()
        .overflow_hidden()
        .rounded(r(6.))
        .border_1()
        .border_color(Palette::dark().border.opacity(0.5))
        .children(palettes.iter().map(|palette| preview(*palette)))
}

fn legend(text: &'static str, palette: &Palette) -> Div {
    div().mb(r(10.)).text_color(palette.text).text_size(r(14.)).font_weight(FontWeight::SEMIBOLD).child(text)
}

fn status_text(text: impl Into<SharedString>, palette: &Palette) -> Div {
    div().my(r(4.)).text_color(palette.text_3).text_size(r(13.)).line_height(r(19.5)).child(text.into())
}

/// One problem, what it means, and the next step.
fn callout(title: &'static str, text: SharedString, action: Option<AnyElement>, palette: &Palette) -> Div {
    callout_owned(title.to_owned(), text, action, palette)
}

fn callout_owned(title: String, text: SharedString, action: Option<AnyElement>, palette: &Palette) -> Div {
    div()
        .flex()
        .gap(r(10.))
        .p(r(12.))
        .border_1()
        .border_color(fade(palette.status_warning, 0.45))
        .rounded(r(RADIUS_MD))
        .bg(fade(palette.status_warning, 0.08))
        .text_color(palette.text_2)
        .text_size(r(13.))
        .line_height(r(19.5))
        .child(div().mt(r(2.)).child(icon("warning").size(16.).color(palette.status_warning)))
        .child(
            div()
                .flex_1()
                .min_w_0()
                .flex()
                .flex_col()
                .child(div().text_color(palette.text).font_weight(FontWeight::SEMIBOLD).child(title))
                .child(div().child(text))
                .children(action),
        )
}

fn model_row(
    model: &ProviderModel,
    selected: Option<&str>,
    palette: &Palette,
    cx: &mut Context<CowriterApp>,
) -> AnyElement {
    let palette = *palette;
    let is_selected = Some(model.id.as_str()) == selected;
    let id = model.id.clone();
    let mut tip = crate::ui::Tip::text(model.id.clone());
    if !model.can_use_tools() {
        tip = tip.warning("Can't use tools");
    }
    div()
        .id(ElementId::Name(format!("model-{}", model.id).into()))
        .min_h(r(38.))
        .flex()
        .items_center()
        .gap(r(10.))
        .pl(r(12.))
        .pr(r(10.))
        .border_1()
        .rounded(r(RADIUS_CONTROL))
        .text_size(r(13.5))
        .cursor_pointer()
        .map(|this| {
            if is_selected {
                this.border_color(fade(palette.accent, 0.45))
                    .bg(fade(palette.accent, 0.10))
                    .text_color(palette.text)
                    .font_weight(FontWeight::MEDIUM)
            } else {
                this.border_color(gpui_kit::transparent_black())
                    .text_color(palette.text_2)
                    .hover(move |style| style.bg(palette.hover).text_color(palette.text))
            }
        })
        .tooltip(tip.build())
        .focus_ring()
        .on_click(cx.listener(move |this, _, _, cx| this.select_model(id.clone(), cx)))
        .child(div().min_w_0().flex_1().truncate().child(providers::display_model_name(model)))
        .when(!model.can_use_tools(), |this| {
            this.child(
                div()
                    .flex_none()
                    .text_size(r(12.5))
                    .font_weight(FontWeight::NORMAL)
                    .text_color(palette.status_warning)
                    .child("can't use tools"),
            )
        })
        .when_some(model.parameter_size.clone(), |this, size| {
            this.child(
                div()
                    .flex_none()
                    .text_size(r(12.5))
                    .font_weight(FontWeight::NORMAL)
                    .text_color(palette.text_3)
                    .child(format!("{size} parameters")),
            )
        })
        .child(
            div()
                .w(r(14.))
                .flex_none()
                .when(is_selected, |this| this.child(icon("check").size(14.).color(palette.accent))),
        )
        .into_any_element()
}

fn radio(checked: bool, palette: &Palette) -> Div {
    div()
        .size(r(14.))
        .flex_none()
        .flex()
        .items_center()
        .justify_center()
        .rounded_full()
        .border_1()
        .border_color(if checked { palette.text } else { palette.field_border })
        .when(checked, |this| this.child(div().size(r(7.)).rounded_full().bg(palette.text)))
}

fn close_button(id: &'static str, palette: &Palette) -> Stateful<Div> {
    let palette = *palette;
    div()
        .id(id)
        .size(r(30.))
        .flex()
        .items_center()
        .justify_center()
        .rounded(r(RADIUS_CONTROL))
        .text_color(palette.text_3)
        .cursor_pointer()
        .hover(move |style| style.bg(palette.hover).text_color(palette.text))
        .child(icon("close").size(16.))
}

/// The card buttons: "Connect" (accent) or a quiet link-like button.
fn small_button(id: SharedString, label: &'static str, accent: bool, palette: &Palette) -> Stateful<Div> {
    let palette = *palette;
    div()
        .id(id)
        .min_h(r(30.))
        .px(r(12.))
        .flex()
        .items_center()
        .rounded(r(RADIUS_CONTROL))
        .text_size(r(13.))
        .font_weight(FontWeight::MEDIUM)
        .cursor_pointer()
        .map(|this| {
            if accent {
                this.bg(palette.accent)
                    .text_color(palette.accent_ink)
                    .hover(move |style| style.bg(mix(palette.accent, palette.text, 0.88)))
            } else {
                this.text_color(palette.text_2).hover(move |style| style.bg(palette.hover).text_color(palette.text))
            }
        })
        .child(label)
}

pub fn button(
    id: impl Into<ElementId>,
    label: impl Into<SharedString>,
    kind: ButtonKind,
    disabled: bool,
    palette: &Palette,
) -> Stateful<Div> {
    let palette = *palette;
    div()
        .id(id)
        .min_h(r(30.))
        .px(r(12.))
        .flex()
        .items_center()
        .justify_center()
        .border_1()
        .rounded(r(RADIUS_CONTROL))
        .text_size(r(13.))
        .font_weight(FontWeight::MEDIUM)
        .map(|this| match kind {
            ButtonKind::Primary => {
                this.border_color(palette.text).bg(palette.text).text_color(palette.bg).when(!disabled, |this| {
                    this.hover(move |style| style.bg(mix(palette.text, gpui_kit::white(), 0.6)))
                })
            }
            ButtonKind::Secondary => this
                .border_color(palette.border)
                .text_color(palette.text_2)
                .when(!disabled, |this| this.hover(move |style| style.bg(palette.hover))),
            ButtonKind::Danger => this
                .border_color(mix(palette.danger, palette.dialog, 0.35))
                .text_color(palette.danger)
                .when(!disabled, |this| this.hover(move |style| style.bg(palette.danger_surface))),
        })
        .map(|this| if disabled { this.opacity(0.55) } else { this.cursor_pointer() })
        .child(label.into())
}

fn step_body() -> Div {
    div().flex().flex_col().py(r(20.)).px(r(18.))
}

fn step_heading(label: Option<&'static str>, title: &str, text: Option<AnyElement>, palette: &Palette) -> Div {
    div()
        .flex()
        .flex_col()
        .when_some(label, |this, label| {
            this.child(div().text_color(palette.text_3).text_size(r(12.)).font_weight(FontWeight::MEDIUM).child(label))
        })
        .child(div().mt(r(7.)).mb(r(6.)).text_size(r(16.)).font_weight(FontWeight::SEMIBOLD).child(title.to_owned()))
        .when_some(text, |this, text| {
            this.child(div().text_color(palette.text_2).text_size(r(13.)).line_height(r(19.5)).child(text))
        })
}

fn field(label: &'static str, input: AnyElement, palette: &Palette) -> Div {
    div().flex().flex_col().gap(r(6.)).text_color(palette.text_2).text_size(r(13.)).child(label).child(input)
}

fn field_note(text: &'static str, palette: &Palette) -> Div {
    div().mt(r(-8.)).text_color(palette.text_3).text_size(r(12.5)).line_height(r(18.)).child(text)
}

fn actions_row() -> Div {
    div().mt(r(18.)).flex().justify_end().gap(r(7.))
}
