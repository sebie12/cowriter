//! The Memories tab (`components/memories/MemoriesTab.tsx`,
//! `hooks/useMemories.ts`): what the chat remembers about the project. Each
//! memory can be edited, hidden from the model or deleted, and new ones added;
//! the list reloads each time the tab opens, so ones the chat saved appear.

use std::collections::{HashMap, HashSet};

use gpui_kit::component::Sizable as _;
use gpui_kit::component::input::{Input, InputEvent, InputState, Textarea, TextareaState};
use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    AnyElement, AppContext as _, Context, ElementId, Entity, Focusable as _, FontWeight, InteractiveElement,
    IntoElement, ParentElement, StatefulInteractiveElement, Styled, Subscription, Window, div,
};

use crate::api::{ApiError, Memory, MemoryChanges};
use crate::app::CowriterApp;
use crate::instructions::{self, MAX_MEMORY_LENGTH, MAX_TOPIC_LENGTH};
use crate::sources::format_added;
use crate::theme::{Palette, PaletteExt, RADIUS_LG};
use crate::ui::FocusRing as _;
use crate::ui::{fade, icon, r};
use crate::views::controls::{character_count, checkbox};
use crate::views::settings::{ButtonKind, button};

/// A memory being written: `None` is a new one, `Some(id)` an edit.
type FormTarget = Option<i64>;

struct MemoryForm {
    topic: Entity<InputState>,
    content: Entity<TextareaState>,
    saving: bool,
    _subscriptions: Vec<Subscription>,
}

pub struct MemoriesState {
    project_id: Option<String>,
    memories: Vec<Memory>,
    loading: bool,
    error: Option<String>,
    /// Memories with a change or deletion on its way.
    pending: HashSet<i64>,
    filter: Entity<InputState>,
    forms: HashMap<FormTarget, MemoryForm>,
    confirming_delete: HashSet<i64>,
    _subscriptions: Vec<Subscription>,
}

impl MemoriesState {
    pub fn new(window: &mut Window, cx: &mut Context<CowriterApp>) -> Self {
        let filter = cx.new(|cx| InputState::new(window, cx).placeholder("Filter memories…"));
        let subscriptions = vec![cx.subscribe_in(&filter, window, |_, _, event: &InputEvent, _, cx| {
            if matches!(event, InputEvent::Change) {
                cx.notify();
            }
        })];
        Self {
            project_id: None,
            memories: Vec::new(),
            loading: false,
            error: None,
            pending: HashSet::new(),
            filter,
            forms: HashMap::new(),
            confirming_delete: HashSet::new(),
            _subscriptions: subscriptions,
        }
    }

    pub fn project_id(&self) -> Option<&str> {
        self.project_id.as_deref()
    }
}

fn error_text(error: &ApiError, fallback: &str) -> String {
    let text = error.to_string();
    if text.is_empty() { fallback.to_owned() } else { text }
}

impl CowriterApp {
    /// Loads the open project's memories; the tab calls it each time it opens.
    pub fn load_memories(&mut self, cx: &mut Context<Self>) {
        let Some(project_id) = self.selected.clone() else { return };
        let state = &mut self.memories;
        if state.project_id.as_deref() != Some(project_id.as_str()) {
            state.project_id = Some(project_id.clone());
            state.memories.clear();
            state.error = None;
            state.forms.clear();
            state.confirming_delete.clear();
            state.pending.clear();
        }
        state.loading = true;
        let client = self.client.clone();
        let id = project_id.clone();
        let task = cx.background_spawn(async move { client.list_memories(&id) });
        cx.spawn(async move |this, cx| {
            let result = task.await;
            this.update(cx, |this, cx| {
                if this.memories.project_id.as_deref() != Some(project_id.as_str()) {
                    return;
                }
                this.memories.loading = false;
                match result {
                    Ok(memories) => {
                        this.memories.memories = memories;
                        this.memories.error = None;
                    }
                    Err(error) => this.memories.error = Some(error_text(&error, "Could not load memories.")),
                }
                cx.notify();
            })
            .ok();
        })
        .detach();
    }

    fn open_memory_form(&mut self, target: FormTarget, window: &mut Window, cx: &mut Context<Self>) {
        let existing = target.and_then(|id| self.memories.memories.iter().find(|m| m.id == id)).cloned();
        let (topic_text, content_text) = existing.map(|memory| (memory.topic, memory.content)).unwrap_or_default();
        let topic =
            cx.new(|cx| InputState::new(window, cx).placeholder("Topic, e.g. essay file").default_value(topic_text));
        let content = cx.new(|cx| {
            TextareaState::new(window, cx)
                .auto_grow(3, 12)
                .placeholder("What the model should remember, e.g. The essay is main.tex in the project root.")
                .default_value(content_text)
        });
        let subscriptions = vec![
            cx.subscribe_in(&topic, window, move |this, _, event: &InputEvent, _, cx| match event {
                InputEvent::Change => cx.notify(),
                InputEvent::PressEnter { .. } => this.submit_memory_form(target, cx),
                _ => {}
            }),
            cx.subscribe_in(&content, window, |_, _, event: &InputEvent, _, cx| {
                if matches!(event, InputEvent::Change) {
                    cx.notify();
                }
            }),
        ];
        topic.update(cx, |state, cx| state.focus(window, cx));
        self.memories.forms.insert(target, MemoryForm { topic, content, saving: false, _subscriptions: subscriptions });
        cx.notify();
    }

    fn close_memory_form(&mut self, target: FormTarget, cx: &mut Context<Self>) {
        self.memories.forms.remove(&target);
        self.restore_focus = true;
        cx.notify();
    }

    /// Escape in a memory's fields closes its form.
    pub fn dismiss_memory_form(&mut self, window: &Window, cx: &mut Context<Self>) -> bool {
        let focused = self.memories.forms.iter().find_map(|(target, form)| {
            let focused =
                form.topic.focus_handle(cx).is_focused(window) || form.content.focus_handle(cx).is_focused(window);
            focused.then_some(*target)
        });
        match focused {
            Some(target) => {
                self.close_memory_form(target, cx);
                true
            }
            None => false,
        }
    }

    /// The form's trimmed topic and content, when it can be saved.
    fn memory_form_values(&self, target: FormTarget, cx: &Context<Self>) -> Option<(String, String)> {
        let form = self.memories.forms.get(&target)?;
        let topic = form.topic.read(cx).value().trim().to_owned();
        let content = form.content.read(cx).value().trim().to_owned();
        let pending = target.is_some_and(|id| self.memories.pending.contains(&id));
        let valid = !topic.is_empty()
            && !content.is_empty()
            && !instructions::is_over_limit(&topic, MAX_TOPIC_LENGTH)
            && !instructions::is_over_limit(&content, MAX_MEMORY_LENGTH);
        (valid && !form.saving && !pending).then_some((topic, content))
    }

    fn submit_memory_form(&mut self, target: FormTarget, cx: &mut Context<Self>) {
        let Some(project_id) = self.selected.clone() else { return };
        let Some((topic, content)) = self.memory_form_values(target, cx) else { return };
        if let Some(form) = self.memories.forms.get_mut(&target) {
            form.saving = true;
        }
        if let Some(id) = target {
            self.memories.pending.insert(id);
        }
        cx.notify();
        let client = self.client.clone();
        let task = cx.background_spawn(async move {
            match target {
                Some(id) => {
                    let changes = MemoryChanges { topic: Some(topic), content: Some(content), hidden: None };
                    client.update_memory(&project_id, id, &changes)
                }
                None => client.create_memory(&project_id, &topic, &content, false),
            }
        });
        cx.spawn(async move |this, cx| {
            let result = task.await;
            this.update(cx, |this, cx| {
                if let Some(id) = target {
                    this.memories.pending.remove(&id);
                }
                match result {
                    Ok(memory) => {
                        this.put_memory(memory);
                        this.memories.error = None;
                        this.memories.forms.remove(&target);
                        this.restore_focus = true;
                    }
                    Err(error) => {
                        let fallback = if target.is_some() {
                            "Could not update the memory."
                        } else {
                            "Could not save the memory."
                        };
                        this.memories.error = Some(error_text(&error, fallback));
                        if let Some(form) = this.memories.forms.get_mut(&target) {
                            form.saving = false;
                        }
                    }
                }
                cx.notify();
            })
            .ok();
        })
        .detach();
    }

    /// Adds a new memory, or replaces the one with its id.
    fn put_memory(&mut self, memory: Memory) {
        match self.memories.memories.iter_mut().find(|m| m.id == memory.id) {
            Some(slot) => *slot = memory,
            None => self.memories.memories.push(memory),
        }
    }

    fn set_memory_hidden(&mut self, memory_id: i64, hidden: bool, cx: &mut Context<Self>) {
        let Some(project_id) = self.selected.clone() else { return };
        if !self.memories.pending.insert(memory_id) {
            return;
        }
        cx.notify();
        let client = self.client.clone();
        let changes = MemoryChanges { hidden: Some(hidden), ..Default::default() };
        let task = cx.background_spawn(async move { client.update_memory(&project_id, memory_id, &changes) });
        cx.spawn(async move |this, cx| {
            let result = task.await;
            this.update(cx, |this, cx| {
                this.memories.pending.remove(&memory_id);
                match result {
                    Ok(memory) => {
                        this.put_memory(memory);
                        this.memories.error = None;
                    }
                    Err(error) => this.memories.error = Some(error_text(&error, "Could not update the memory.")),
                }
                cx.notify();
            })
            .ok();
        })
        .detach();
    }

    fn delete_memory(&mut self, memory_id: i64, cx: &mut Context<Self>) {
        let Some(project_id) = self.selected.clone() else { return };
        if !self.memories.pending.insert(memory_id) {
            return;
        }
        cx.notify();
        let client = self.client.clone();
        let task = cx.background_spawn(async move { client.delete_memory(&project_id, memory_id) });
        cx.spawn(async move |this, cx| {
            let result = task.await;
            this.update(cx, |this, cx| {
                this.memories.pending.remove(&memory_id);
                match result {
                    Ok(()) => {
                        this.memories.memories.retain(|m| m.id != memory_id);
                        this.memories.confirming_delete.remove(&memory_id);
                        this.memories.error = None;
                        this.restore_focus = true;
                    }
                    Err(error) => this.memories.error = Some(error_text(&error, "Could not delete the memory.")),
                }
                cx.notify();
            })
            .ok();
        })
        .detach();
    }

    pub fn render_memories(&mut self, _: &mut Window, cx: &mut Context<Self>) -> AnyElement {
        if self.memories.project_id() != self.selected.as_deref() {
            self.load_memories(cx);
        }
        let palette = *cx.palette();
        let state = &self.memories;
        let query = state.filter.read(cx).value().to_string();
        let rows: Vec<Memory> = instructions::visible_memories(&state.memories, &query).into_iter().cloned().collect();
        let creating = state.forms.contains_key(&None);

        let toolbar = div()
            .flex()
            .flex_wrap()
            .items_center()
            .gap(r(16.))
            .px(r(18.))
            .py(r(12.))
            .border_b_1()
            .border_color(palette.border_soft)
            .child(
                div()
                    .text_size(r(12.))
                    .text_color(palette.text_3)
                    .child(instructions::memories_summary(&state.memories)),
            )
            .child(div().w(r(280.)).child(Input::new(&state.filter).prefix(icon("search").size(14.)).small()))
            .child(div().flex_1())
            .child(button("memory-new", "New memory", ButtonKind::Primary, creating, &palette).when(
                !creating,
                |this| {
                    this.focus_ring()
                        .on_click(cx.listener(|this, _, window, cx| this.open_memory_form(None, window, cx)))
                },
            ));

        let column = || div().w_full().max_w(r(760.)).mx_auto();
        let content: AnyElement = if state.loading && state.memories.is_empty() {
            column().text_size(r(13.)).text_color(palette.text_3).child("Loading memories…").into_any_element()
        } else if state.memories.is_empty() {
            if creating {
                div().into_any_element()
            } else {
                div()
                    .w(r(460.))
                    .mx_auto()
                    .pt(r(40.))
                    .pb(r(80.))
                    .flex()
                    .flex_col()
                    .items_center()
                    .gap(r(6.))
                    .text_center()
                    .child(
                        div().text_size(r(17.)).font_weight(FontWeight::MEDIUM).text_color(palette.text).child("No memories yet"),
                    )
                    .child(div().text_size(r(13.)).line_height(r(20.)).text_color(palette.text_3).child(
                        "As the chat learns about this project, such as which file is the essay, it saves what it found \
                         here and uses it in later chats. You can also add memories yourself.",
                    ))
                    .into_any_element()
            }
        } else if rows.is_empty() {
            column()
                .py(r(24.))
                .text_center()
                .text_size(r(13.))
                .text_color(palette.text_3)
                .child(format!("No memories match “{}”.", query))
                .into_any_element()
        } else {
            column()
                .flex()
                .flex_col()
                .gap(r(10.))
                .children(rows.iter().map(|memory| self.render_memory_card(memory, &palette, cx)))
                .into_any_element()
        };

        div()
            .flex_1()
            .min_h_0()
            .flex()
            .flex_col()
            .child(toolbar)
            .when_some(self.memories.error.clone(), |this, error| {
                this.child(div().mx(r(18.)).mt(r(10.)).child(error_box(error, &palette)))
            })
            .child(
                div()
                    .id("memories-scroll")
                    .flex_1()
                    .min_h_0()
                    .overflow_y_scroll()
                    .px(r(18.))
                    .pt(r(16.))
                    .pb(r(24.))
                    .flex()
                    .flex_col()
                    .gap(r(10.))
                    .when(creating, |this| {
                        this.child(column().child(
                            memory_card_frame(true, false, &palette).child(self.render_memory_form(
                                None,
                                "Add memory",
                                &palette,
                                cx,
                            )),
                        ))
                    })
                    .child(content),
            )
            .into_any_element()
    }

    fn render_memory_card(&self, memory: &Memory, palette: &Palette, cx: &mut Context<Self>) -> AnyElement {
        let id = memory.id;
        if self.memories.forms.contains_key(&Some(id)) {
            return memory_card_frame(true, false, palette)
                .child(self.render_memory_form(Some(id), "Save", palette, cx))
                .into_any_element();
        }
        let pending = self.memories.pending.contains(&id);
        let hidden = memory.hidden;
        let confirming = self.memories.confirming_delete.contains(&id);
        let name = |part: &str| ElementId::Name(format!("memory-{part}-{id}").into());
        let ink = if hidden { palette.text_3 } else { palette.text };

        let actions = div()
            .flex()
            .flex_wrap()
            .items_center()
            .justify_end()
            .gap(r(8.))
            .child(checkbox(name("hide"), hidden, "Hide from model", pending, palette).mr_auto().when(
                !pending,
                |this| {
                    this.focus_ring()
                        .on_click(cx.listener(move |this, _, _, cx| this.set_memory_hidden(id, !hidden, cx)))
                },
            ))
            .map(|this| {
                if confirming {
                    this.child(div().text_size(r(12.)).text_color(palette.danger).child("Delete this memory?"))
                        .child(
                            button(name("keep"), "Keep", ButtonKind::Secondary, false, palette).focus_ring().on_click(
                                cx.listener(move |this, _, _, cx| {
                                    this.memories.confirming_delete.remove(&id);
                                    cx.notify();
                                }),
                            ),
                        )
                        .child(button(name("delete"), "Delete", ButtonKind::Danger, pending, palette).when(
                            !pending,
                            |this| {
                                this.focus_ring()
                                    .on_click(cx.listener(move |this, _, _, cx| this.delete_memory(id, cx)))
                            },
                        ))
                } else {
                    this.child(button(name("edit"), "Edit", ButtonKind::Secondary, pending, palette).when(
                        !pending,
                        |this| {
                            this.focus_ring().on_click(
                                cx.listener(move |this, _, window, cx| this.open_memory_form(Some(id), window, cx)),
                            )
                        },
                    ))
                    .child(
                        button(name("ask-delete"), "Delete", ButtonKind::Danger, pending, palette).when(
                            !pending,
                            |this| {
                                this.focus_ring().on_click(cx.listener(move |this, _, _, cx| {
                                    this.memories.confirming_delete.insert(id);
                                    cx.notify();
                                }))
                            },
                        ),
                    )
                }
            });

        memory_card_frame(false, hidden, palette)
            .child(
                div()
                    .flex()
                    .items_baseline()
                    .gap(r(8.))
                    .min_w_0()
                    .child(
                        div()
                            .min_w_0()
                            .truncate()
                            .text_size(r(13.))
                            .font_weight(FontWeight::SEMIBOLD)
                            .text_color(ink)
                            .child(memory.topic.clone()),
                    )
                    .when(hidden, |this| {
                        this.child(
                            div()
                                .flex_none()
                                .px(r(7.))
                                .py(r(1.))
                                .rounded_full()
                                .border_1()
                                .border_color(palette.border)
                                .text_size(r(10.5))
                                .text_color(palette.text_3)
                                .child("Hidden from model"),
                        )
                    })
                    .child(
                        div()
                            .flex_none()
                            .ml_auto()
                            .text_size(r(11.))
                            .text_color(palette.text_3)
                            .child(format_added(&memory.updated_at)),
                    ),
            )
            .child(
                div()
                    .mt(r(6.))
                    .mb(r(10.))
                    .text_size(r(13.))
                    .line_height(r(19.5))
                    .text_color(if hidden { palette.text_3 } else { palette.text_2 })
                    .child(memory.content.clone()),
            )
            .child(actions)
            .into_any_element()
    }

    fn render_memory_form(
        &self,
        target: FormTarget,
        submit_label: &'static str,
        palette: &Palette,
        cx: &mut Context<Self>,
    ) -> AnyElement {
        let Some(form) = self.memories.forms.get(&target) else { return div().into_any_element() };
        let topic = form.topic.read(cx).value().to_string();
        let content = form.content.read(cx).value().to_string();
        let can_submit = self.memory_form_values(target, cx).is_some();
        let key = target.map_or("new".to_owned(), |id| id.to_string());
        let name = |part: &str| ElementId::Name(format!("memory-form-{part}-{key}").into());
        let content_length = instructions::text_length(&content);
        div()
            .flex()
            .flex_col()
            .gap(r(8.))
            .child(Input::new(&form.topic).disabled(form.saving))
            .when_some(character_count(&topic, MAX_TOPIC_LENGTH, palette), |this, count| this.child(count))
            .child(Textarea::new(&form.content).disabled(form.saving))
            .child(
                div()
                    .flex()
                    .flex_wrap()
                    .items_center()
                    .justify_end()
                    .gap(r(8.))
                    .child(
                        div()
                            .mr_auto()
                            .text_size(r(11.))
                            .map(|this| {
                                if content_length > MAX_MEMORY_LENGTH {
                                    this.text_color(palette.status_failed).font_weight(FontWeight::SEMIBOLD)
                                } else {
                                    this.text_color(palette.text_3)
                                }
                            })
                            .child(format!("{content_length}/{MAX_MEMORY_LENGTH}")),
                    )
                    .child(
                        button(name("cancel"), "Cancel", ButtonKind::Secondary, false, palette)
                            .focus_ring()
                            .on_click(cx.listener(move |this, _, _, cx| this.close_memory_form(target, cx))),
                    )
                    .child(
                        button(
                            name("submit"),
                            if form.saving { "Saving…" } else { submit_label },
                            ButtonKind::Primary,
                            !can_submit,
                            palette,
                        )
                        .when(can_submit, |this| {
                            this.focus_ring()
                                .on_click(cx.listener(move |this, _, _, cx| this.submit_memory_form(target, cx)))
                        }),
                    ),
            )
            .into_any_element()
    }
}

fn memory_card_frame(editing: bool, hidden: bool, palette: &Palette) -> gpui_kit::Div {
    div().px(r(14.)).py(r(12.)).rounded(r(RADIUS_LG)).border_1().map(|this| {
        if hidden {
            this.border_dashed().border_color(palette.border_soft)
        } else {
            this.bg(palette.elevated).border_color(if editing { palette.border } else { palette.border_soft })
        }
    })
}

/// An error in a tinted box (`.research-error`).
pub fn error_box(text: String, palette: &Palette) -> gpui_kit::Div {
    div()
        .px(r(12.))
        .py(r(9.))
        .rounded(r(8.))
        .border_1()
        .border_color(fade(palette.danger, 0.45))
        .bg(fade(palette.danger, 0.1))
        .text_size(r(12.))
        .text_color(palette.danger)
        .child(text)
}
