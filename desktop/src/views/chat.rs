//! The Chat tab (`components/chat/ChatTab.tsx`, `Conversation.tsx`,
//! `composer/Composer.tsx`, `conversation/*`, `ChatStatsPanel.tsx`): the
//! conversation with each reply's sources folded under it, the composer
//! (Enter sends, Shift+Enter adds a line, Stop), the reply streaming in on a
//! background thread, deleting the chat, and the statistics panel.

use std::collections::{HashSet, VecDeque};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use gpui_kit::component::input::{InputEvent, Textarea, TextareaState};
use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    Animation, AnimationExt as _, AnyElement, AppContext as _, BoxShadow, ClipboardItem, Context, Div, ElementId,
    Entity, FontWeight, InteractiveElement, IntoElement, ParentElement, ScrollHandle, SharedString, Stateful,
    StatefulInteractiveElement, Styled, Subscription, Task, Window, div, point, px,
};

use crate::api::{
    ApiError, Cancel, ChatRequest, ChatStreamEvent, ConversationItem, ConversationStats, HistoryMessage, Message,
    MessageStatus, Role, ToolCall, ToolCallStatus,
};
use crate::app::CowriterApp;
use crate::conversation::{self as conv, Block, CardKind, SourceCard, SourceResult};
use crate::format::parse_timestamp;
use crate::theme::{PROSE_FONT, Palette, PaletteExt, RADIUS_CONTROL};
use crate::ui::FocusRing as _;
use crate::ui::{Tip, fade, icon, r};
use crate::views::markdown::{MarkdownStyle, render_markdown};
use crate::views::project_views::{TabStatus, TabTone};

/// Local tools finish in milliseconds; each call's phrase stays up at least
/// this long so it can be read.
const MIN_ACTIVITY: Duration = Duration::from_millis(1200);
/// How close to the end counts as following the reply.
const NEAR_BOTTOM: f32 = 96.;
/// How often the stream's queued events are applied.
const STREAM_TICK: Duration = Duration::from_millis(16);

pub struct ChatState {
    pub composer: Entity<TextareaState>,
    /// The project a reply is streaming into.
    sending_project: Option<String>,
    cancel: Option<Cancel>,
    streaming_ids: Vec<String>,
    _stream: Option<Task<()>>,
    /// The newest tool call of this turn and when it appeared.
    activity: Option<(String, Instant)>,
    _activity_timer: Option<Task<()>>,
    scroll: ScrollHandle,
    /// Following the end of the chat; off once the user scrolls up.
    stick: bool,
    check_stick: bool,
    /// Scroll to the end on the next render (a sent message, a newly opened chat, "Jump to latest").
    pin: bool,
    /// What the conversation held at the last render: it scrolls along only when that grows.
    seen_content: (String, usize, usize),
    confirming_delete: bool,
    deleting: bool,
    /// The open project's statistics: `None` while loading.
    stats: Option<(String, Result<ConversationStats, String>)>,
    _stats_task: Option<Task<()>>,
    /// Opened disclosures: source strips, folded cards, "show more", stats rows, tool details.
    open: HashSet<String>,
    copied: Option<String>,
    _copied_timer: Option<Task<()>>,
    next_local_id: u64,
    _subscriptions: Vec<Subscription>,
}

impl ChatState {
    pub fn new(window: &mut Window, cx: &mut Context<CowriterApp>) -> Self {
        let composer = cx.new(|cx| {
            TextareaState::new(window, cx).auto_grow(1, 7).submit_on_enter(true).placeholder("Ask Cowriter anything...")
        });
        let subscriptions =
            vec![cx.subscribe_in(&composer, window, |this, _, event: &InputEvent, window, cx| match event {
                InputEvent::PressEnter { shift: false, .. } => this.send_from_composer(window, cx),
                InputEvent::Change => cx.notify(),
                _ => {}
            })];
        Self {
            composer,
            sending_project: None,
            cancel: None,
            streaming_ids: Vec::new(),
            _stream: None,
            activity: None,
            _activity_timer: None,
            scroll: ScrollHandle::new(),
            stick: true,
            check_stick: false,
            pin: true,
            seen_content: Default::default(),
            confirming_delete: false,
            deleting: false,
            stats: None,
            _stats_task: None,
            open: HashSet::new(),
            copied: None,
            _copied_timer: None,
            next_local_id: 0,
            _subscriptions: subscriptions,
        }
    }

    pub fn is_sending(&self) -> bool {
        self.sending_project.is_some()
    }

    /// A newly opened project starts at its latest message with nothing unfolded.
    pub fn reset_view(&mut self) {
        self.stick = true;
        self.pin = true;
        self.confirming_delete = false;
        self.open.clear();
    }

    fn toggle(&mut self, key: &str) {
        if !self.open.remove(key) {
            self.open.insert(key.to_owned());
        }
    }
}

fn now_iso() -> String {
    jiff::Timestamp::now().to_string()
}

fn message_time(created_at: &str) -> String {
    parse_timestamp(created_at)
        .map(|t| t.to_zoned_datetime(jiff::tz::TimeZone::system()).strftime("%H:%M").to_string())
        .unwrap_or_default()
}

impl CowriterApp {
    fn project_mut(&mut self, project_id: &str) -> Option<&mut crate::api::Project> {
        self.projects.items.iter_mut().find(|p| p.id == project_id)
    }

    /// The chat tab's live status in the sidebar.
    pub fn chat_tab_status(&self) -> Option<TabStatus> {
        (self.chat.sending_project.is_some() && self.chat.sending_project == self.selected).then(|| TabStatus {
            tone: TabTone::Running,
            count: None,
            label: "replying".into(),
        })
    }

    /// Loads the open project's statistics (again after a reply or a delete).
    pub fn load_chat_stats(&mut self, cx: &mut Context<Self>) {
        let Some(project_id) = self.selected.clone() else { return };
        if self.chat.stats.as_ref().is_some_and(|(id, _)| *id != project_id) {
            self.chat.stats = None;
        }
        let client = self.client.clone();
        let id = project_id.clone();
        let task = cx.background_spawn(async move { client.conversation_stats(&id) });
        self.chat._stats_task = Some(cx.spawn(async move |this, cx| {
            let result = task.await.map_err(|e| e.to_string());
            this.update(cx, |this, cx| {
                if this.selected.as_deref() == Some(project_id.as_str()) {
                    this.chat.stats = Some((project_id, result));
                    cx.notify();
                }
            })
            .ok();
        }));
    }

    fn send_from_composer(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        let text = self.chat.composer.read(cx).value().trim().to_owned();
        if text.is_empty() || self.chat.is_sending() || self.selected.is_none() {
            return;
        }
        let Some(model) = self.model_summary().filter(|_| !self.model_loading()) else {
            self.error = Some("Connect a provider and select a model before sending a message.".into());
            cx.notify();
            return;
        };
        self.chat.composer.update(cx, |s, cx| s.set_value("", window, cx));
        self.send_message(text, model.id, cx);
    }

    fn send_message(&mut self, text: String, model: String, cx: &mut Context<Self>) {
        let Some(project_id) = self.selected.clone() else { return };
        let Some(connection) = self.active_connection().cloned() else { return };
        let Some(project) = self.projects.items.iter().find(|p| p.id == project_id).cloned() else { return };

        self.chat.next_local_id += 1;
        let user = Message {
            id: format!("message-local-{}-{}", jiff::Timestamp::now().as_millisecond(), self.chat.next_local_id),
            role: Role::User,
            content: text.clone(),
            created_at: now_iso(),
            status: MessageStatus::Complete,
        };
        let rename = project.title == "Untitled project"
            && project.conversation_items.iter().all(|i| !matches!(i, ConversationItem::Message(_)));
        let history = project
            .conversation_items
            .iter()
            .filter_map(|item| match item {
                ConversationItem::Message(m) if !m.content.trim().is_empty() => {
                    Some(HistoryMessage { role: m.role, content: m.content.clone() })
                }
                _ => None,
            })
            .collect();
        let request = ChatRequest {
            project_id: project_id.clone(),
            connection_id: connection.id,
            provider: connection.provider_id.clone(),
            model,
            message: text.clone(),
            project_title: Some(project.title.clone()),
            project_description: project.writing_context.clone(),
            system_prompt: None,
            history,
        };
        if let Some(project) = self.project_mut(&project_id) {
            project.conversation_items.push(ConversationItem::Message(user));
            project.updated_at = now_iso();
            if rename {
                project.title = conv::title_from_message(&text);
            }
        }
        self.error = None;
        self.chat.stick = true;
        self.chat.pin = true;
        self.chat.activity = None;
        self.chat.streaming_ids.clear();
        self.chat.sending_project = Some(project_id.clone());

        // The stream runs on a background thread and queues its events; the
        // UI applies them every tick.
        let cancel = Cancel::default();
        self.chat.cancel = Some(cancel.clone());
        let queue: Arc<Mutex<VecDeque<ChatStreamEvent>>> = Default::default();
        let finished: Arc<Mutex<Option<Result<(), ApiError>>>> = Default::default();
        let client = self.client.clone();
        let (q, f) = (queue.clone(), finished.clone());
        cx.background_spawn(async move {
            let result = client.stream_chat(&request, &cancel, |event| {
                if let Ok(mut q) = q.lock() {
                    q.push_back(event);
                }
            });
            if let Ok(mut f) = f.lock() {
                *f = Some(result);
            }
        })
        .detach();
        self.chat._stream = Some(cx.spawn(async move |this, cx| {
            loop {
                cx.background_executor().timer(STREAM_TICK).await;
                // Completion first: every event queued before it is then in the drain.
                let done = finished.lock().ok().and_then(|mut f| f.take());
                let events: Vec<ChatStreamEvent> = queue.lock().map(|mut q| q.drain(..).collect()).unwrap_or_default();
                let finished_now = done.is_some();
                let still_sending = this
                    .update(cx, |this, cx| {
                        // Stopped: the reply was already closed.
                        if this.chat.sending_project.as_deref() != Some(project_id.as_str()) {
                            return false;
                        }
                        for event in events {
                            this.apply_stream_event(&project_id, event, cx);
                        }
                        if let Some(result) = done {
                            this.finish_stream(&project_id, result, cx);
                        }
                        cx.notify();
                        true
                    })
                    .unwrap_or(false);
                if !still_sending || finished_now {
                    break;
                }
            }
        }));
        cx.notify();
    }

    fn apply_stream_event(&mut self, project_id: &str, event: ChatStreamEvent, cx: &mut Context<Self>) {
        let streaming = &mut self.chat.streaming_ids;
        let mut new_tool_call = None;
        let mut settings_change = None;
        let usage = if let ChatStreamEvent::Usage(usage) = &event { Some(usage.clone()) } else { None };
        let Some(project) = self.projects.items.iter_mut().find(|p| p.id == project_id) else { return };
        let items = &mut project.conversation_items;
        fn message<'a>(items: &'a mut [ConversationItem], id: &str) -> Option<&'a mut Message> {
            items.iter_mut().find_map(|item| match item {
                ConversationItem::Message(m) if m.id == id => Some(m),
                _ => None,
            })
        }
        match event {
            ChatStreamEvent::AssistantStart { message_id, created_at } => {
                if message(items, &message_id).is_none() {
                    streaming.push(message_id.clone());
                    items.push(ConversationItem::Message(Message {
                        id: message_id,
                        role: Role::Assistant,
                        content: String::new(),
                        created_at,
                        status: MessageStatus::Streaming,
                    }));
                }
            }
            ChatStreamEvent::AssistantDelta { message_id, content } => {
                if let Some(m) = message(items, &message_id) {
                    m.content.push_str(&content);
                }
            }
            ChatStreamEvent::AssistantEnd { message_id, .. } => {
                streaming.retain(|id| *id != message_id);
                if let Some(m) = message(items, &message_id) {
                    m.status = MessageStatus::Complete;
                }
            }
            ChatStreamEvent::ToolCall(call) => {
                if call.tool_name == "update_project_settings" && call.status == ToolCallStatus::Completed {
                    settings_change = Some(call.output.clone());
                }
                match items.iter_mut().find(|i| i.id() == call.id) {
                    Some(slot) => *slot = ConversationItem::ToolCall(call),
                    None => {
                        new_tool_call = Some(call.id.clone());
                        items.push(ConversationItem::ToolCall(call));
                    }
                }
            }
            ChatStreamEvent::Done => {
                for id in streaming.drain(..) {
                    if let Some(m) = message(items, &id) {
                        m.status = MessageStatus::Complete;
                    }
                }
            }
            ChatStreamEvent::Usage(_) => {}
        }
        project.updated_at = now_iso();
        // A chat-made settings change applies to the next message.
        if let Some(serde_json::Value::Object(output)) = settings_change {
            if let Some(name) = output.get("name").and_then(|v| v.as_str()) {
                project.title = name.to_owned();
            }
            if let Some(description) = output.get("description").and_then(|v| v.as_str()) {
                project.writing_context = Some(description.to_owned());
            }
            if let Some(settings) = crate::api::normalize::project_settings(output.get("settings")) {
                project.settings = Some(settings);
            }
        }
        if let Some(usage) = usage
            && let Some((id, Ok(stats))) = &mut self.chat.stats
            && id == project_id
        {
            conv::add_usage(stats, &usage);
        }
        if let Some(id) = new_tool_call {
            self.chat.activity = Some((id, Instant::now()));
            self.chat._activity_timer = Some(cx.spawn(async move |this, cx| {
                cx.background_executor().timer(MIN_ACTIVITY).await;
                this.update(cx, |_, cx| cx.notify()).ok();
            }));
        }
    }

    fn mark_streaming(&mut self, project_id: &str, status: MessageStatus) {
        let ids = std::mem::take(&mut self.chat.streaming_ids);
        if let Some(project) = self.project_mut(project_id) {
            for item in &mut project.conversation_items {
                if let ConversationItem::Message(m) = item
                    && ids.contains(&m.id)
                {
                    m.status = status;
                }
            }
        }
    }

    fn finish_stream(&mut self, project_id: &str, result: Result<(), ApiError>, cx: &mut Context<Self>) {
        match result {
            Ok(()) => {}
            Err(ApiError::Cancelled) => self.mark_streaming(project_id, MessageStatus::Stopped),
            Err(error) => {
                self.mark_streaming(project_id, MessageStatus::Error);
                self.error = Some(error.to_string());
            }
        }
        self.chat.sending_project = None;
        self.chat.cancel = None;
        self.chat.activity = None;
        // The stored totals replace the live count.
        self.load_chat_stats(cx);
    }

    /// Stops the reply now; the background read ends at its next line.
    fn stop_reply(&mut self, cx: &mut Context<Self>) {
        let Some(project_id) = self.chat.sending_project.clone() else { return };
        if let Some(cancel) = self.chat.cancel.take() {
            cancel.cancel();
        }
        self.chat._stream = None;
        self.finish_stream(&project_id, Err(ApiError::Cancelled), cx);
        cx.notify();
    }

    fn delete_chat(&mut self, cx: &mut Context<Self>) {
        let Some(project_id) = self.selected.clone() else { return };
        if self.chat.is_sending() {
            return;
        }
        self.chat.deleting = true;
        cx.notify();
        let client = self.client.clone();
        let id = project_id.clone();
        let task = cx.background_spawn(async move { client.delete_chat(&id) });
        cx.spawn(async move |this, cx| {
            let result = task.await;
            this.update(cx, |this, cx| {
                this.chat.deleting = false;
                this.chat.confirming_delete = false;
                match result {
                    Ok(()) => {
                        this.error = None;
                        if let Some(project) = this.project_mut(&project_id) {
                            project.conversation_items.clear();
                        }
                        this.chat.open.clear();
                        this.load_chat_stats(cx);
                    }
                    Err(error) => this.error = Some(error.to_string()),
                }
                cx.notify();
            })
            .ok();
        })
        .detach();
    }

    fn copy_message(&mut self, message: &Message, cx: &mut Context<Self>) {
        cx.write_to_clipboard(ClipboardItem::new_string(message.content.clone()));
        self.chat.copied = Some(message.id.clone());
        self.chat._copied_timer = Some(cx.spawn(async move |this, cx| {
            cx.background_executor().timer(Duration::from_millis(1200)).await;
            this.update(cx, |this, cx| {
                this.chat.copied = None;
                cx.notify();
            })
            .ok();
        }));
        cx.notify();
    }

    fn toggle_open(&mut self, key: String, cx: &mut Context<Self>) {
        self.chat.toggle(&key);
        cx.notify();
    }

    fn toggle_stats_panel(&mut self, cx: &mut Context<Self>) {
        let open = !self.chat_stats_open();
        self.set_chat_stats_open(open);
        if open {
            self.load_chat_stats(cx);
        }
        cx.notify();
    }

    /// The tool call to describe: the newest one still running, or one that
    /// started moments ago.
    fn activity_call<'a>(&self, items: &'a [ConversationItem]) -> Option<&'a ToolCall> {
        let calls = conv::turn_tool_calls(items);
        let newest = *calls.last()?;
        let running =
            calls.iter().rev().find(|c| matches!(c.status, ToolCallStatus::Pending | ToolCallStatus::Running)).copied();
        running.or_else(|| {
            self.chat
                .activity
                .as_ref()
                .filter(|(id, seen)| *id == newest.id && seen.elapsed() < MIN_ACTIVITY)
                .map(|_| newest)
        })
    }

    // Rendering

    pub fn render_chat(&mut self, window: &mut Window, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let Some(project) = self.selected_project().cloned() else { return div().into_any_element() };
        let sending = self.chat.sending_project.as_deref() == Some(project.id.as_str());
        let items = &project.conversation_items;

        // Follow the end while the user hasn't scrolled away.
        let max = f32::from(self.chat.scroll.max_offset().y);
        let offset = -f32::from(self.chat.scroll.offset().y);
        let near_bottom = max - offset <= NEAR_BOTTOM * self.zoom_level();
        if std::mem::take(&mut self.chat.check_stick) {
            self.chat.stick = near_bottom;
        }
        // Content that grew (a delta, a tool call, an opened strip at the end) is followed.
        let content = (
            project.id.clone(),
            items.len(),
            items.last().map_or(0, |item| match item {
                ConversationItem::Message(m) => m.content.len(),
                ConversationItem::ToolCall(c) => c.status as usize,
            }),
        );
        let grew = content != self.chat.seen_content;
        self.chat.seen_content = content;
        if std::mem::take(&mut self.chat.pin) || (self.chat.stick && grew) {
            self.chat.stick = true;
            self.chat.scroll.scroll_to_bottom();
        }

        let conversation = self.render_conversation(items, sending, window, cx);
        let toolbar = self.render_chat_toolbar(!items.is_empty(), sending, cx);
        let composer = self.render_composer(sending, cx);

        let column = div()
            .relative()
            .flex_1()
            .min_w_0()
            .flex()
            .flex_col()
            .child(
                div()
                    .id("chat-scroll")
                    .flex_1()
                    .min_h_0()
                    .overflow_y_scroll()
                    .track_scroll(&self.chat.scroll)
                    .on_scroll(cx.listener(|this, _, _, cx| {
                        this.chat.check_stick = true;
                        cx.notify();
                    }))
                    .child(div().w_full().px(r(24.)).child(conversation)),
            )
            .child(toolbar)
            .child(
                div()
                    .relative()
                    .flex_none()
                    .px(r(24.))
                    .pt(r(18.))
                    .pb(r(22.))
                    .when(!self.chat.stick, |this| {
                        this.child(
                            div().absolute().top(r(-32.)).left_0().right_0().flex().justify_center().child(
                                div()
                                    .id("jump-to-latest")
                                    .size(r(30.))
                                    .flex()
                                    .items_center()
                                    .justify_center()
                                    .rounded_full()
                                    .border_1()
                                    .border_color(palette.border)
                                    .bg(palette.elevated)
                                    .text_color(palette.text_2)
                                    .cursor_pointer()
                                    .shadow(shadow(&palette, 6., 18.))
                                    .tooltip(Tip::text("Jump to latest message").build())
                                    .focus_ring()
                                    .on_click(cx.listener(|this, _, _, cx| {
                                        this.chat.pin = true;
                                        cx.notify();
                                    }))
                                    .child("↓"),
                            ),
                        )
                    })
                    .child(composer),
            );

        div()
            .relative()
            .flex_1()
            .min_h_0()
            .flex()
            .child(column)
            .when(self.chat_stats_open(), |this| this.child(self.render_stats_panel(items, cx)))
            .into_any_element()
    }

    fn render_conversation(
        &self,
        items: &[ConversationItem],
        sending: bool,
        _window: &mut Window,
        cx: &mut Context<Self>,
    ) -> AnyElement {
        let palette = *cx.palette();
        if items.is_empty() && !sending {
            return div()
                .max_w(r(520.))
                .mx_auto()
                .pt(r(120.))
                .pb(r(80.))
                .flex()
                .flex_col()
                .items_center()
                .gap(r(8.))
                .child(div().text_size(r(18.)).font_weight(FontWeight::MEDIUM).child("Start this project"))
                .child(
                    div()
                        .text_center()
                        .text_color(palette.text_3)
                        .text_size(r(13.))
                        .child("Ask a question, draft a paragraph, or paste notes into the composer below."),
                )
                .into_any_element();
        }
        let streaming =
            items.iter().any(|i| matches!(i, ConversationItem::Message(m) if m.status == MessageStatus::Streaming));
        let activity = if sending { self.activity_call(items) } else { None };
        let mut column = div()
            .max_w(r(748.))
            .w_full()
            .mx_auto()
            .pt(r(56.))
            .pb(r(22.))
            .flex()
            .flex_col()
            .font_family(PROSE_FONT)
            .text_size(r(16.));
        for block in conv::blocks(items, sending) {
            column = match block {
                Block::Message { message, sources } => {
                    let has_sources = !sources.is_empty() && !conv::deduped_results(&sources).is_empty();
                    column
                        .child(self.render_message(message, has_sources, cx))
                        .when(has_sources, |this| this.child(self.render_sources_strip(&message.id, &sources, cx)))
                }
                Block::Sources { id, sources } => column.child(self.render_sources_strip(&id, &sources, cx)),
            };
        }
        if let Some(call) = activity.filter(|_| !streaming) {
            column = column.child(
                div()
                    .mb(r(34.))
                    .min_h(r(28.))
                    .flex()
                    .items_center()
                    .gap(r(9.))
                    .font_family(crate::theme::UI_FONT)
                    .text_size(r(13.))
                    .text_color(palette.text_3)
                    .child(pulse_dot(palette.status_running, "activity-dot"))
                    // `tool-activity-in`: each new phrase fades in (the blur has no GPUI counterpart).
                    .child(div().child(conv::tool_activity(&call.tool_name)).with_animation(
                        SharedString::from(format!("activity-{}", call.id)),
                        crate::motion::EASE_OUT.animation(260),
                        |text, t| text.opacity(t),
                    )),
            );
        } else if sending && !streaming {
            column = column.child(div().mb(r(34.)).child(typing_indicator("Thinking", &palette)));
        }
        column.into_any_element()
    }

    fn render_message(&self, message: &Message, tight: bool, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let group: SharedString = format!("message-{}", message.id).into();
        let row = div().group(group.clone()).w_full().mb(r(if tight { 10. } else { 34. })).flex().flex_col();
        if message.role == Role::User {
            return row
                .items_end()
                .child(
                    div()
                        .max_w(r(560.))
                        .px(r(16.))
                        .py(r(10.))
                        .rounded(r(22.))
                        .bg(palette.active)
                        .text_color(palette.text)
                        .line_height(r(16. * 1.55))
                        .child(message.content.clone()),
                )
                .child(self.message_actions(message, Some(group), cx))
                .into_any_element();
        }
        let style = MarkdownStyle {
            font_family: PROSE_FONT.into(),
            font_size: 16.,
            line_height: 1.68,
            color: palette.text,
            block_gap: 15.,
        };
        let streaming = message.status == MessageStatus::Streaming;
        row.text_color(palette.text)
            .when(!message.content.is_empty(), |this| {
                this.child(render_markdown(&message.content, message.id.clone(), &style, &palette, cx))
            })
            .when(message.content.is_empty() && streaming, |this| this.child(typing_indicator("Drafting", &palette)))
            .when(streaming && !message.content.is_empty(), |this| {
                this.child(div().w(r(2.)).h(r(16.)).mt(r(2.)).bg(palette.text_3).with_animation(
                    "caret",
                    Animation::new(Duration::from_millis(900)).repeat(),
                    |caret, t| caret.opacity(if t < 0.5 { 1. } else { 0. }),
                ))
            })
            .when(message.status == MessageStatus::Stopped, |this| {
                this.child(status_line("Response stopped", palette.text_3))
            })
            .when(message.status == MessageStatus::Error, |this| {
                this.child(status_line("Response interrupted by an error", palette.danger))
            })
            .when(!streaming, |this| this.child(self.message_actions(message, None, cx)))
            .into_any_element()
    }

    /// Time and copy; on user messages only while hovered.
    fn message_actions(
        &self,
        message: &Message,
        hover_group: Option<SharedString>,
        cx: &mut Context<Self>,
    ) -> AnyElement {
        let palette = *cx.palette();
        if message.content.is_empty() {
            return div().into_any_element();
        }
        let copied = self.chat.copied.as_deref() == Some(message.id.as_str());
        let to_copy = message.clone();
        div()
            .min_h(r(26.))
            .mt(r(7.))
            .flex()
            .items_center()
            .gap(r(6.))
            .text_color(palette.text_3)
            .font_family(crate::theme::UI_FONT)
            .when_some(hover_group, |this, group| this.opacity(0.).group_hover(group, |s| s.opacity(1.)))
            .child(div().text_size(r(10.)).child(message_time(&message.created_at)))
            .child(
                div()
                    .id(ElementId::Name(format!("copy-{}", message.id).into()))
                    .size(r(26.))
                    .flex()
                    .items_center()
                    .justify_center()
                    .rounded(r(8.))
                    .cursor_pointer()
                    .hover(move |s| s.bg(palette.hover).text_color(palette.text))
                    .tooltip(Tip::text(if copied { "Copied" } else { "Copy message" }).build())
                    .focus_ring()
                    .on_click(cx.listener(move |this, _, _, cx| this.copy_message(&to_copy, cx)))
                    .child(icon(if copied { "check" } else { "copy" }).size(14.)),
            )
            .into_any_element()
    }

    fn render_sources_strip(&self, key: &str, calls: &[&ToolCall], cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let results = conv::deduped_results(calls);
        if results.is_empty() {
            return div().into_any_element();
        }
        let strip_key = format!("strip:{key}");
        let open = self.chat.open.contains(&strip_key);
        let (counts, files) = conv::sources_summary(&results, |card| self.source_name(card));
        let toggle_key = strip_key.clone();
        div()
            .mb(r(34.))
            .border_1()
            .border_color(palette.border_alpha)
            .rounded(r(14.))
            .bg(fade(palette.elevated, 0.6))
            .font_family(crate::theme::UI_FONT)
            .child(
                div()
                    .id(ElementId::Name(strip_key.clone().into()))
                    .m(r(4.))
                    .min_h(r(34.))
                    .flex()
                    .items_center()
                    .gap(r(8.))
                    .pl(r(6.))
                    .pr(r(10.))
                    .py(r(4.))
                    .rounded(r(10.))
                    .text_size(r(12.5))
                    .text_color(palette.text_2)
                    .cursor_pointer()
                    .hover(move |s| s.bg(palette.hover))
                    .focus_ring()
                    .on_click(cx.listener(move |this, _, _, cx| this.toggle_open(toggle_key.clone(), cx)))
                    .child(icon(if open { "chevron-down" } else { "chevron-right" }).size(14.).color(palette.text_3))
                    .child(div().text_color(palette.text).font_weight(FontWeight::SEMIBOLD).child("Sources"))
                    .child(div().whitespace_nowrap().child(counts))
                    .child(div().min_w_0().flex_1().truncate().text_right().text_color(palette.text_3).child(files)),
            )
            .when(open, |this| {
                this.child(
                    div().flex().flex_col().gap(r(10.)).pt(r(2.)).children(
                        results
                            .iter()
                            .enumerate()
                            .map(|(i, result)| self.render_source_cards(&format!("{strip_key}:{i}"), result, cx)),
                    ),
                )
            })
            .into_any_element()
    }

    fn render_source_cards(&self, key: &str, result: &SourceResult, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let more_key = format!("{key}:all");
        let show_all = self.chat.open.contains(&more_key);
        let visible = if show_all { result.cards.len() } else { result.cards.len().min(conv::VISIBLE_HITS) };
        let hidden = result.cards.len() - visible;
        let note_line = |text: String, color| div().px(r(6.)).text_size(r(12.)).text_color(color).child(text);
        div()
            .flex()
            .flex_col()
            .gap(r(8.))
            .px(r(8.))
            .pb(r(8.))
            .when_some(result.search.clone(), |this, s| this.child(note_line(s, palette.text_3)))
            .when_some(result.note.clone(), |this, n| this.child(note_line(n, palette.status_pending).italic()))
            .when(result.cards.is_empty() && result.note.is_none(), |this| {
                this.child(note_line("No matching passages.".into(), palette.text_3))
            })
            .children(result.cards[..visible].iter().map(|card| self.render_card(key, card, cx)))
            .when(hidden > 0, |this| {
                this.child(
                    link_button(
                        ElementId::Name(more_key.clone().into()),
                        format!("Show {hidden} more {}", if hidden == 1 { "result" } else { "results" }),
                        &palette,
                    )
                    .focus_ring()
                    .on_click(cx.listener(move |this, _, _, cx| this.toggle_open(more_key.clone(), cx))),
                )
            })
            .into_any_element()
    }

    fn render_card(&self, key: &str, card: &SourceCard, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let accent = match card.kind {
            CardKind::Table => palette.status_completed,
            CardKind::Formula => palette.grammar.ink,
            CardKind::Reading => palette.text_3,
            CardKind::Passage => palette.accent,
        };
        let fold_key = format!("{key}:card:{}", card.key);
        let foldable = card.kind != CardKind::Formula && card.text.chars().count() > conv::FOLD_CHARS;
        let folded = foldable && !self.chat.open.contains(&fold_key);
        let quote = matches!(card.kind, CardKind::Passage | CardKind::Reading);
        let style = MarkdownStyle {
            font_family: crate::theme::UI_FONT.into(),
            font_size: 13.5,
            line_height: 1.55,
            color: if quote { palette.text_2 } else { palette.text },
            block_gap: 10.,
        };
        let pad = if card.kind == CardKind::Table { 6. } else { 12. };
        div()
            .min_w_0()
            .overflow_hidden()
            .border_1()
            .border_color(palette.border_alpha)
            .rounded(r(6.))
            .bg(palette.bg)
            .child(
                div()
                    .flex()
                    .items_baseline()
                    .gap(r(8.))
                    .pt(r(8.))
                    .px(r(12.))
                    .text_size(r(11.5))
                    .text_color(palette.text_3)
                    .child(
                        div().text_color(accent).font_weight(FontWeight::BOLD).child(card.kind.label().to_uppercase()),
                    )
                    .child(self.card_source(card, cx))
                    .when_some(card.pages.clone(), |this, pages| this.child(div().flex_none().child(pages))),
            )
            .child(
                div()
                    .pt(r(6.))
                    .px(r(pad))
                    .pb(r(pad))
                    .when(folded, |this| this.max_h(r(180.)).overflow_hidden())
                    .child(render_markdown(&card.text, fold_key.clone(), &style, &palette, cx)),
            )
            .when(foldable || card.continues, |this| {
                this.child(
                    div()
                        .flex()
                        .items_center()
                        .gap(r(10.))
                        .px(r(6.))
                        .pb(r(6.))
                        .text_size(r(12.))
                        .when(foldable, |this| {
                            let key = fold_key.clone();
                            this.child(
                                link_button(
                                    ElementId::Name(format!("{fold_key}:toggle").into()),
                                    if folded { "Show more".into() } else { "Show less".into() },
                                    &palette,
                                )
                                .focus_ring()
                                .on_click(cx.listener(move |this, _, _, cx| this.toggle_open(key.clone(), cx))),
                            )
                        })
                        .when(card.continues, |this| {
                            this.child(div().text_color(palette.text_3).child("Continues in the document"))
                        }),
                )
            })
            .into_any_element()
    }

    /// How a card names its source: "Flores et al. 2021" once the source's details are known.
    fn source_name(&self, card: &SourceCard) -> String {
        self.docs
            .find(card.document_id, &card.filename)
            .map_or_else(|| card.filename.clone(), crate::sources::source_citation)
    }

    /// The card's source name, a link to its page in Documents when the project has it.
    fn card_source(&self, card: &SourceCard, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let name = self.source_name(card);
        let Some(source) = self.docs.find(card.document_id, &card.filename) else {
            return div().min_w_0().truncate().text_color(palette.text_2).child(name).into_any_element();
        };
        let (id, page) = (source.id, card.page);
        let tip = match page {
            Some(page) => format!("Open in Documents at page {page}"),
            None => "Open in Documents".to_owned(),
        };
        div()
            .id(ElementId::Name(format!("card-source-{}-{}", card.key, id).into()))
            .min_w_0()
            .truncate()
            .text_color(palette.text_2)
            .underline()
            .cursor_pointer()
            .hover(move |s| s.text_color(palette.accent))
            .tooltip(Tip::text(tip).title(source.title.clone().unwrap_or_else(|| card.filename.clone())).build())
            .focus_ring()
            .on_click(cx.listener(move |this, _, window, cx| this.open_source(id, page, window, cx)))
            .child(name)
            .into_any_element()
    }

    fn render_chat_toolbar(&self, has_chat: bool, sending: bool, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let stats_open = self.chat_stats_open();
        let delete: Option<AnyElement> = has_chat.then(|| {
            if self.chat.confirming_delete {
                let deleting = self.chat.deleting;
                div()
                    .flex()
                    .items_center()
                    .gap(r(8.))
                    .pl(r(12.))
                    .pr(r(4.))
                    .py(r(4.))
                    .border_1()
                    .border_color(palette.border)
                    .rounded_full()
                    .bg(palette.elevated)
                    .text_size(r(12.5))
                    .shadow(shadow(&palette, 6., 18.))
                    .child("Delete this chat and its tool history?")
                    .child(pill("chat-delete-cancel", "Cancel", deleting, &palette).when(!deleting, |this| {
                        this.focus_ring().on_click(cx.listener(|this, _, _, cx| {
                            this.chat.confirming_delete = false;
                            cx.notify();
                        }))
                    }))
                    .child(
                        pill("chat-delete-confirm", if deleting { "Deleting…" } else { "Delete" }, deleting, &palette)
                            .text_color(palette.danger)
                            .when(!deleting, |this| {
                                this.focus_ring().on_click(cx.listener(|this, _, _, cx| this.delete_chat(cx)))
                            }),
                    )
                    .into_any_element()
            } else {
                let mut button = pill("chat-delete", "Delete chat", sending, &palette);
                if sending {
                    button = button.tooltip(Tip::text("Wait for the reply to finish").build());
                } else {
                    button = button.focus_ring().on_click(cx.listener(|this, _, _, cx| {
                        this.chat.confirming_delete = true;
                        cx.notify();
                    }));
                }
                button.into_any_element()
            }
        });
        div()
            .absolute()
            .top(r(10.))
            .right(r(16.))
            .flex()
            .items_center()
            .gap(r(6.))
            .children(delete)
            .child(
                pill("chat-stats-toggle", "", false, &palette)
                    .w(r(28.))
                    .px_0()
                    .justify_center()
                    .when(stats_open, |this| this.bg(palette.active).text_color(palette.text))
                    .tooltip(
                        Tip::text(if stats_open {
                            "Hide chat statistics"
                        } else {
                            "Tokens and tools used in this chat"
                        })
                        .build(),
                    )
                    .focus_ring()
                    .on_click(cx.listener(|this, _, _, cx| this.toggle_stats_panel(cx)))
                    .child(icon("stats").size(15.)),
            )
            .into_any_element()
    }

    fn render_composer(&self, sending: bool, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let needs_model = self.model_summary().is_none() && !self.model_loading();
        let can_send = !needs_model && !self.model_loading();
        let empty = self.chat.composer.read(cx).value().trim().is_empty();
        let button = if sending {
            div()
                .id("chat-stop")
                .size(r(32.))
                .flex()
                .items_center()
                .justify_center()
                .rounded_full()
                .bg(palette.text)
                .cursor_pointer()
                .tooltip(Tip::text("Stop response").build())
                .focus_ring()
                .on_click(cx.listener(|this, _, _, cx| this.stop_reply(cx)))
                .child(div().size(r(9.)).rounded(r(2.)).bg(palette.bg))
        } else {
            let enabled = can_send && !empty;
            div()
                .id("chat-send")
                .size(r(32.))
                .flex()
                .items_center()
                .justify_center()
                .rounded_full()
                .map(|this| {
                    if enabled {
                        this.bg(palette.text)
                            .text_color(palette.bg)
                            .cursor_pointer()
                            .focus_ring()
                            .on_click(cx.listener(|this, _, window, cx| this.send_from_composer(window, cx)))
                    } else {
                        this.bg(palette.active).text_color(palette.text_3)
                    }
                })
                .tooltip(Tip::text("Send message").keys(&["Enter"]).build())
                .child(icon("send").size(15.))
        };
        div()
            .max_w(r(748.))
            .w_full()
            .mx_auto()
            .flex()
            .flex_col()
            .when(needs_model, |this| {
                this.child(
                    div()
                        .mb(r(8.))
                        .flex()
                        .justify_center()
                        .gap(r(4.))
                        .text_size(r(12.5))
                        .text_color(palette.text_3)
                        .child(
                            div()
                                .id("composer-settings")
                                .text_color(palette.accent)
                                .underline()
                                .cursor_pointer()
                                .focus_ring()
                                .on_click(cx.listener(|this, _, _, cx| this.open_settings(cx)))
                                .child("Choose a chat model in Settings"),
                        )
                        .child("to start chatting."),
                )
            })
            .child(
                div()
                    .relative()
                    .w_full()
                    .flex()
                    .items_end()
                    .gap(r(8.))
                    .pl(r(8.))
                    .pr(r(8.))
                    .py(r(8.))
                    .border_1()
                    .border_color(palette.border)
                    .rounded(r(24.))
                    .bg(palette.elevated)
                    .shadow(shadow(&palette, 14., 42.))
                    .child(
                        div().flex_1().min_w_0().py(r(2.)).child(Textarea::new(&self.chat.composer).appearance(false)),
                    )
                    .child(button),
            )
            .into_any_element()
    }

    fn render_stats_panel(&self, items: &[ConversationItem], cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let calls: Vec<&ToolCall> = items
            .iter()
            .filter_map(|i| match i {
                ConversationItem::ToolCall(c) => Some(c.as_ref()),
                _ => None,
            })
            .collect();
        let (stats, error) = match &self.chat.stats {
            Some((id, Ok(stats))) if Some(id) == self.selected.as_ref() => (Some(stats), None),
            Some((id, Err(e))) if Some(id) == self.selected.as_ref() => (None, Some(e.clone())),
            _ => (None, None),
        };
        let rows = conv::model_rows(stats, &calls);
        let tools = conv::count_tools(&calls);
        let eyebrow = |text: &'static str| {
            div()
                .px(r(6.))
                .mb(r(6.))
                .text_size(r(10.))
                .font_weight(FontWeight::SEMIBOLD)
                .text_color(palette.text_3)
                .child(text.to_uppercase())
        };

        let total = div()
            .mb(r(18.))
            .p(r(14.))
            .border_1()
            .border_color(palette.border_alpha)
            .rounded(r(14.))
            .bg(palette.elevated)
            .child(eyebrow("Tokens used").px_0().mb_0())
            .map(|this| match stats {
                Some(stats) => this
                    .child(
                        div()
                            .mt(r(4.))
                            .mb(r(2.))
                            .text_size(r(26.))
                            .font_weight(FontWeight::SEMIBOLD)
                            .text_color(palette.text)
                            .child(conv::group_digits(stats.total_tokens)),
                    )
                    .child(div().text_color(palette.text_3).child(format!(
                        "{} in · {} out",
                        conv::group_digits(stats.prompt_tokens),
                        conv::group_digits(stats.completion_tokens)
                    )))
                    .when(stats.untracked_replies > 0, |this| {
                        let n = stats.untracked_replies;
                        this.child(div().mt(r(10.)).text_size(r(11.5)).text_color(palette.text_3).child(format!(
                            "Not counted for {n} earlier {}, sent before token use was recorded.",
                            if n == 1 { "reply" } else { "replies" }
                        )))
                    }),
                None if error.is_none() => {
                    this.child(div().mt(r(4.)).text_size(r(26.)).text_color(palette.text_3).child("…"))
                }
                None => this,
            });

        let model_list = if rows.is_empty() {
            div().px(r(6.)).py(r(4.)).text_color(palette.text_3).child("No replies yet.").into_any_element()
        } else {
            div()
                .flex()
                .flex_col()
                .gap(r(2.))
                .children(rows.iter().map(|row| {
                    let key = format!("stats-model:{}", row.key);
                    let label = div()
                        .flex()
                        .flex_col()
                        .min_w_0()
                        .child(
                            div()
                                .truncate()
                                .text_color(palette.text)
                                .child(row.model.clone().unwrap_or("Earlier replies".into())),
                        )
                        .child(div().text_size(r(10.5)).text_color(palette.text_3).child(match &row.model {
                            Some(_) => row.provider.clone().unwrap_or_default(),
                            None => "model not recorded".into(),
                        }));
                    let detail = if row.calls > 0 {
                        format!("{} tokens", conv::compact(row.total_tokens))
                    } else {
                        "—".into()
                    };
                    let body = div()
                        .flex()
                        .flex_col()
                        .gap(r(4.))
                        .text_color(palette.text_3)
                        .when(row.calls > 0, |this| {
                            this.child(format!(
                                "{} in · {} out · {} {}",
                                conv::group_digits(row.prompt_tokens),
                                conv::group_digits(row.completion_tokens),
                                row.calls,
                                if row.calls == 1 { "call" } else { "calls" }
                            ))
                        })
                        .map(|this| {
                            if row.tools.is_empty() {
                                this.child("No tools used.")
                            } else {
                                this.children(row.tools.iter().map(|(name, count)| {
                                    div()
                                        .flex()
                                        .justify_between()
                                        .text_color(palette.text_2)
                                        .child(mono(name, cx))
                                        .child(format!("{count}×"))
                                }))
                            }
                        });
                    self.disclosure(key, label.into_any_element(), detail, body.into_any_element(), cx)
                }))
                .into_any_element()
        };

        let tool_list = if tools.is_empty() {
            div().px(r(6.)).py(r(4.)).text_color(palette.text_3).child("No tools used yet.").into_any_element()
        } else {
            div()
                .flex()
                .flex_col()
                .gap(r(2.))
                .children(tools.iter().map(|(name, count)| {
                    let key = format!("stats-tool:{name}");
                    let body = div().flex().flex_col().gap(r(6.)).ml(r(-16.)).children(
                        calls.iter().filter(|c| c.tool_name == *name).map(|call| self.render_tool_call(call, cx)),
                    );
                    self.disclosure(
                        key,
                        mono(name, cx).into_any_element(),
                        format!("{count}×"),
                        body.into_any_element(),
                        cx,
                    )
                }))
                .into_any_element()
        };

        div()
            .w(r(300.))
            .flex_none()
            .flex()
            .flex_col()
            .border_l_1()
            .border_color(palette.border_alpha)
            .bg(crate::ui::mix(palette.sidebar, palette.bg, 0.7))
            .font_family(crate::theme::UI_FONT)
            .text_size(r(12.5))
            .text_color(palette.text_2)
            .child(
                div()
                    .h(r(48.))
                    .flex_none()
                    .flex()
                    .items_center()
                    .justify_between()
                    .pl(r(16.))
                    .pr(r(10.))
                    .child(
                        div()
                            .text_size(r(13.))
                            .font_weight(FontWeight::SEMIBOLD)
                            .text_color(palette.text)
                            .child("This chat"),
                    )
                    .child(
                        div()
                            .id("chat-stats-close")
                            .size(r(28.))
                            .flex()
                            .items_center()
                            .justify_center()
                            .rounded(r(8.))
                            .text_color(palette.text_3)
                            .cursor_pointer()
                            .hover(move |s| s.bg(palette.hover).text_color(palette.text))
                            .focus_ring()
                            .on_click(cx.listener(|this, _, _, cx| this.toggle_stats_panel(cx)))
                            .child(icon("close").size(14.)),
                    ),
            )
            .child(
                div()
                    .id("chat-stats-scroll")
                    .flex_1()
                    .min_h_0()
                    .overflow_y_scroll()
                    .px(r(10.))
                    .pb(r(24.))
                    .when_some(error, |this, e| this.child(div().mb(r(12.)).text_color(palette.danger).child(e)))
                    .child(total)
                    .child(div().mb(r(18.)).child(eyebrow("By model")).child(model_list))
                    .child(div().mb(r(18.)).child(eyebrow("Tools used")).child(tool_list)),
            )
            .into_any_element()
    }

    fn disclosure(
        &self,
        key: String,
        label: AnyElement,
        detail: String,
        body: AnyElement,
        cx: &mut Context<Self>,
    ) -> AnyElement {
        let palette = *cx.palette();
        let open = self.chat.open.contains(&key);
        let toggle = key.clone();
        div()
            .flex()
            .flex_col()
            .child(
                div()
                    .id(ElementId::Name(key.into()))
                    .min_h(r(34.))
                    .flex()
                    .items_center()
                    .gap(r(6.))
                    .pl(r(4.))
                    .pr(r(8.))
                    .py(r(6.))
                    .rounded(r(9.))
                    .cursor_pointer()
                    .when(open, |this| this.bg(palette.hover))
                    .hover(move |s| s.bg(palette.hover))
                    .focus_ring()
                    .on_click(cx.listener(move |this, _, _, cx| this.toggle_open(toggle.clone(), cx)))
                    .child(icon(if open { "chevron-down" } else { "chevron-right" }).size(14.).color(palette.text_3))
                    .child(div().min_w_0().flex_1().child(label))
                    .child(div().flex_none().text_color(palette.text_3).child(detail)),
            )
            .when(open, |this| this.child(div().pt(r(6.)).pr(r(8.)).pb(r(10.)).pl(r(24.)).child(body)))
            .into_any_element()
    }

    fn render_tool_call(&self, call: &ToolCall, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let key = format!("tool:{}", call.id);
        let open = self.chat.open.contains(&key);
        let (label, color) = match call.status {
            ToolCallStatus::Pending => ("Pending", palette.status_pending),
            ToolCallStatus::Running => ("Running", palette.status_running),
            ToolCallStatus::Completed => ("Completed", palette.status_completed),
            ToolCallStatus::Failed => ("Failed", palette.status_failed),
        };
        let mark: AnyElement = match call.status {
            ToolCallStatus::Completed => icon("check").size(14.).into_any_element(),
            ToolCallStatus::Failed => icon("close").size(14.).into_any_element(),
            _ => div().size(r(7.)).rounded_full().bg(color).into_any_element(),
        };
        let meta = |name: &'static str, value: String| {
            div()
                .min_w_0()
                .flex()
                .flex_col()
                .child(
                    div()
                        .text_size(r(10.))
                        .font_weight(FontWeight::SEMIBOLD)
                        .text_color(palette.text_3)
                        .child(name.to_uppercase()),
                )
                .child(div().text_size(r(11.)).text_color(palette.text_2).child(value))
        };
        let data = |name: &'static str, value: Option<String>, missing: &'static str, color| {
            div()
                .mt(r(12.))
                .flex()
                .flex_col()
                .gap(r(3.))
                .child(
                    div()
                        .text_size(r(10.))
                        .font_weight(FontWeight::SEMIBOLD)
                        .text_color(palette.text_3)
                        .child(name.to_uppercase()),
                )
                .child(match value {
                    Some(text) => div()
                        .max_h(r(240.))
                        .overflow_hidden()
                        .p(r(10.))
                        .border_1()
                        .border_color(palette.border_soft)
                        .rounded(r(6.))
                        .bg(palette.sidebar)
                        .font_family(cx.theme_mono())
                        .text_size(r(11.))
                        .line_height(r(16.5))
                        .text_color(color)
                        .child(text)
                        .into_any_element(),
                    None => div().text_size(r(11.)).text_color(palette.text_3).child(missing).into_any_element(),
                })
        };
        let toggle = key.clone();
        div()
            .w_full()
            .overflow_hidden()
            .border_1()
            .border_color(if call.status == ToolCallStatus::Failed {
                fade(palette.status_failed, 0.42)
            } else {
                palette.border_alpha
            })
            .rounded(r(14.))
            .bg(fade(palette.elevated, 0.72))
            .text_size(r(12.))
            .child(
                div()
                    .id(ElementId::Name(key.clone().into()))
                    .min_h(r(36.))
                    .p(r(7.))
                    .flex()
                    .items_center()
                    .gap(r(8.))
                    .cursor_pointer()
                    .hover(move |s| s.bg(fade(palette.hover, 0.7)))
                    .focus_ring()
                    .on_click(cx.listener(move |this, _, _, cx| this.toggle_open(toggle.clone(), cx)))
                    .child(
                        div()
                            .size(r(22.))
                            .flex_none()
                            .flex()
                            .items_center()
                            .justify_center()
                            .rounded(r(7.))
                            .bg(palette.hover)
                            .child(icon("tool").size(13.)),
                    )
                    .child(
                        div()
                            .min_w_0()
                            .flex_1()
                            .truncate()
                            .font_weight(FontWeight::SEMIBOLD)
                            .text_color(palette.text)
                            .child(mono(&call.tool_name, cx)),
                    )
                    .child(
                        div()
                            .flex_none()
                            .flex()
                            .items_center()
                            .gap(r(5.))
                            .text_size(r(11.))
                            .font_weight(FontWeight::SEMIBOLD)
                            .text_color(color)
                            .child(mark)
                            .child(label),
                    )
                    .child(icon(if open { "chevron-down" } else { "chevron-right" }).size(14.).color(palette.text_3)),
            )
            .when(open, |this| {
                this.child(
                    div()
                        .p(r(12.))
                        .border_t_1()
                        .border_color(palette.border_alpha)
                        .child(
                            div()
                                .grid()
                                .grid_cols(2)
                                .gap(r(9.))
                                .child(meta("Status", label.into()))
                                .when_some(call.model.clone(), |this, m| this.child(meta("Model", m)))
                                .child(meta("Called", message_time(&call.called_at)))
                                .child(meta(
                                    "Duration",
                                    conv::format_duration(&call.called_at, call.finished_at.as_deref()),
                                )),
                        )
                        .child(data("Input", conv::structured(&call.input), "No input parameters.", palette.text_2))
                        .child(data(
                            "Output",
                            conv::structured(&call.output),
                            "No output available yet.",
                            palette.text_2,
                        ))
                        .when_some(call.error.clone(), |this, e| {
                            this.child(data("Error", Some(e), "", palette.status_failed))
                        }),
                )
            })
            .into_any_element()
    }
}

/// The theme's monospace font.
trait MonoFont {
    fn theme_mono(&self) -> SharedString;
}

impl<T> MonoFont for Context<'_, T> {
    fn theme_mono(&self) -> SharedString {
        use gpui_kit::component::ActiveTheme as _;
        self.theme().mono_font_family.clone()
    }
}

fn mono(text: &str, cx: &Context<CowriterApp>) -> Div {
    div().font_family(cx.theme_mono()).text_size(r(11.5)).child(text.to_owned())
}

pub fn shadow(palette: &Palette, y: f32, blur: f32) -> Vec<BoxShadow> {
    vec![BoxShadow {
        color: palette.shadow,
        offset: point(px(0.), px(y)),
        blur_radius: px(blur),
        spread_radius: px(0.),
        inset: false,
    }]
}

fn status_line(text: &'static str, color: gpui_kit::Hsla) -> Div {
    div().mt(r(8.)).font_family(crate::theme::UI_FONT).text_size(r(11.)).text_color(color).child(text)
}

/// "Drafting" or "Thinking" with three pulsing dots.
fn typing_indicator(label: &'static str, palette: &Palette) -> Div {
    let dot_color = palette.text_3;
    div()
        .min_h(r(28.))
        .flex()
        .items_center()
        .gap(r(5.))
        .font_family(crate::theme::UI_FONT)
        .text_size(r(12.))
        .text_color(palette.text_3)
        .child(div().mr(r(2.)).child(label))
        .children((0..3).map(move |i| {
            div().size(r(4.)).rounded_full().bg(dot_color).with_animation(
                ElementId::Name(format!("typing-{i}").into()),
                Animation::new(Duration::from_millis(1100)).repeat(),
                move |dot, t| {
                    let t = (t - i as f32 * 0.11).rem_euclid(1.);
                    dot.opacity(0.35 + 0.65 * (1. - (t * 2. - 1.).abs()))
                },
            )
        }))
}

fn pulse_dot(color: gpui_kit::Hsla, id: &'static str) -> AnyElement {
    div()
        .size(r(7.))
        .flex_none()
        .rounded_full()
        .bg(color)
        .with_animation(id, Animation::new(Duration::from_millis(1200)).repeat(), |dot, t| {
            dot.opacity(0.4 + 0.6 * (1. - (t * 2. - 1.).abs()))
        })
        .into_any_element()
}

/// The toolbar's rounded buttons.
fn pill(id: &'static str, label: &'static str, disabled: bool, palette: &Palette) -> Stateful<Div> {
    let palette = *palette;
    div()
        .id(id)
        .h(r(28.))
        .px(r(12.))
        .flex()
        .items_center()
        .border_1()
        .border_color(palette.border)
        .rounded_full()
        .bg(palette.elevated)
        .text_color(palette.text_3)
        .text_size(r(12.5))
        .map(|this| {
            if disabled {
                this.opacity(0.5)
            } else {
                this.cursor_pointer().hover(move |s| s.bg(palette.hover).text_color(palette.text))
            }
        })
        .when(!label.is_empty(), |this| this.child(label))
}

fn link_button(id: ElementId, label: String, palette: &Palette) -> Stateful<Div> {
    let palette = *palette;
    div()
        .id(id)
        .self_start()
        .px(r(8.))
        .py(r(3.))
        .rounded(r(RADIUS_CONTROL))
        .text_size(r(12.))
        .font_weight(FontWeight::SEMIBOLD)
        .text_color(palette.accent)
        .cursor_pointer()
        .hover(move |s| s.bg(fade(palette.accent, 0.12)))
        .child(label)
}
