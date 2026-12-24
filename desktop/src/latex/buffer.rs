use std::ops::Range;
use std::time::{Duration, Instant};

use crate::api::IssueType;
use crate::draft::text::Change;
use crate::latex::parser::{VisualBlock, parse_visual};

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct ActiveVisualState {
    pub bold: bool,
    pub italic: bool,
    pub underline: bool,
    pub heading_level: Option<u8>,
    pub bullet_list: bool,
    pub ordered_list: bool,
}

const GROUP_DELAY: Duration = Duration::from_millis(500);
const HISTORY_DEPTH: usize = 100;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum LatexViewMode {
    #[default]
    Visual,
    Source,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct LatexHighlight {
    pub id: String,
    pub kind: IssueType,
    pub start: usize,
    pub end: usize,
    pub quote: String,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum EditKind {
    Typing,
    Other,
}

#[derive(Clone, Debug)]
struct Snapshot {
    text: String,
    anchor: usize,
    head: usize,
}

#[derive(Clone, Debug)]
pub struct LatexBufferState {
    pub text: String,
    pub anchor: usize,
    pub head: usize,
    pub highlights: Vec<LatexHighlight>,
    pub active: Option<String>,
    pub read_only: bool,
    pub version: u64,
    pub saved_version: u64,
    undo: Vec<Snapshot>,
    redo: Vec<Snapshot>,
    last_edit: Option<(Instant, EditKind)>,
}

impl LatexBufferState {
    pub fn new(text: String) -> Self {
        Self {
            text,
            anchor: 0,
            head: 0,
            highlights: Vec::new(),
            active: None,
            read_only: false,
            version: 0,
            saved_version: 0,
            undo: Vec::new(),
            redo: Vec::new(),
            last_edit: None,
        }
    }

    pub fn is_dirty(&self) -> bool {
        self.version != self.saved_version
    }

    pub fn mark_saved(&mut self, version: u64) {
        if version > self.saved_version {
            self.saved_version = version.min(self.version);
        }
    }

    pub fn clamp(&self, mut offset: usize) -> usize {
        offset = offset.min(self.text.len());
        while offset > 0 && !self.text.is_char_boundary(offset) {
            offset -= 1;
        }
        offset
    }

    pub fn selection(&self) -> (usize, usize) {
        if self.anchor <= self.head { (self.anchor, self.head) } else { (self.head, self.anchor) }
    }

    pub fn is_collapsed(&self) -> bool {
        self.anchor == self.head
    }

    pub fn selected_text(&self) -> &str {
        let (s, e) = self.selection();
        &self.text[s..e]
    }

    pub fn set_selection(&mut self, anchor: usize, head: usize) {
        self.anchor = self.clamp(anchor);
        self.head = self.clamp(head);
    }

    pub fn set_cursor(&mut self, offset: usize) {
        self.set_selection(offset, offset);
    }

    pub fn move_head(&mut self, offset: usize, extend: bool) {
        let anchor = if extend { self.anchor } else { offset };
        self.set_selection(anchor, offset);
    }

    pub fn select_all(&mut self) {
        self.set_selection(0, self.text.len());
    }

    fn record_undo(&mut self, kind: EditKind) {
        let now = Instant::now();
        let group = kind == EditKind::Typing
            && self
                .last_edit
                .is_some_and(|(at, prev)| prev == EditKind::Typing && now.duration_since(at) < GROUP_DELAY);
        if !group {
            self.undo.push(Snapshot { text: self.text.clone(), anchor: self.anchor, head: self.head });
            if self.undo.len() > HISTORY_DEPTH {
                self.undo.remove(0);
            }
        }
        self.redo.clear();
        self.last_edit = Some((now, kind));
    }

    fn map_highlights_after_change(&mut self, change: Change) {
        let text = &self.text;
        self.highlights.retain_mut(|h| {
            let new_start = change.map(h.start, 1).min(text.len());
            let new_end = change.map(h.end, -1).min(text.len());
            if new_start >= new_end || !text.is_char_boundary(new_start) || !text.is_char_boundary(new_end) {
                return false;
            }
            if text[new_start..new_end] != h.quote {
                return false;
            }
            h.start = new_start;
            h.end = new_end;
            true
        });
    }

    fn apply_replacement(&mut self, range: Range<usize>, replacement: &str, kind: EditKind) -> bool {
        if self.read_only {
            return false;
        }
        let s = self.clamp(range.start);
        let e = self.clamp(range.end).max(s);
        if s == e && replacement.is_empty() {
            return false;
        }
        if &self.text[s..e] == replacement {
            return false;
        }
        self.record_undo(kind);
        let change = Change { start: s, old_end: e, new_end: s + replacement.len() };
        self.text.replace_range(s..e, replacement);
        let cursor = s + replacement.len();
        self.anchor = cursor;
        self.head = cursor;
        self.version += 1;
        self.map_highlights_after_change(change);
        true
    }

    pub fn insert_text(&mut self, text: &str) -> bool {
        if text.is_empty() {
            return false;
        }
        let (s, e) = self.selection();
        let kind = if text.chars().count() == 1 && text != "\n" { EditKind::Typing } else { EditKind::Other };
        self.apply_replacement(s..e, text, kind)
    }

    pub fn replace_range(&mut self, range: Range<usize>, text: &str) -> bool {
        self.apply_replacement(range, text, EditKind::Other)
    }

    pub fn backspace(&mut self, by_word: bool) -> bool {
        if self.read_only {
            return false;
        }
        let (s, e) = self.selection();
        if s < e {
            return self.apply_replacement(s..e, "", EditKind::Other);
        }
        if s == 0 {
            return false;
        }
        let start = if by_word { word_start(&self.text, s) } else { prev_boundary(&self.text, s) };
        self.apply_replacement(start..s, "", EditKind::Typing)
    }

    pub fn delete(&mut self, by_word: bool) -> bool {
        if self.read_only {
            return false;
        }
        let (s, e) = self.selection();
        if s < e {
            return self.apply_replacement(s..e, "", EditKind::Other);
        }
        if s >= self.text.len() {
            return false;
        }
        let end = if by_word { word_end(&self.text, s) } else { next_boundary(&self.text, s) };
        self.apply_replacement(s..end, "", EditKind::Typing)
    }

    pub fn enter(&mut self, auto_indent: bool) -> bool {
        if self.read_only {
            return false;
        }
        let (s, e) = self.selection();
        if !auto_indent {
            return self.apply_replacement(s..e, "\n", EditKind::Other);
        }
        let line_start = self.text[..s].rfind('\n').map_or(0, |n| n + 1);
        let indent: String = self.text[line_start..s].chars().take_while(|c| *c == ' ' || *c == '\t').collect();
        let insert = format!("\n{indent}");
        self.apply_replacement(s..e, &insert, EditKind::Other)
    }

    pub fn indent(&mut self) -> bool {
        self.insert_text("  ")
    }

    pub fn outdent(&mut self) -> bool {
        if self.read_only {
            return false;
        }
        let (s, _) = self.selection();
        let line_start = self.text[..s].rfind('\n').map_or(0, |n| n + 1);
        let line = &self.text[line_start..];
        let remove = if line.starts_with("  ") {
            2
        } else if line.starts_with(' ') || line.starts_with('\t') {
            1
        } else {
            return false;
        };
        let old_head = self.head;
        let old_anchor = self.anchor;
        let ok = self.apply_replacement(line_start..line_start + remove, "", EditKind::Other);
        if ok {
            self.anchor = old_anchor.saturating_sub(remove).max(line_start);
            self.head = old_head.saturating_sub(remove).max(line_start);
        }
        ok
    }

    pub fn undo(&mut self) -> bool {
        if self.read_only {
            return false;
        }
        let Some(prev) = self.undo.pop() else { return false };
        self.redo.push(Snapshot { text: self.text.clone(), anchor: self.anchor, head: self.head });
        self.text = prev.text;
        self.anchor = self.clamp(prev.anchor);
        self.head = self.clamp(prev.head);
        self.version += 1;
        self.last_edit = None;
        self.highlights.retain(|h| {
            h.end <= self.text.len()
                && self.text.is_char_boundary(h.start)
                && self.text.is_char_boundary(h.end)
                && self.text[h.start..h.end] == h.quote
        });
        true
    }

    pub fn redo(&mut self) -> bool {
        if self.read_only {
            return false;
        }
        let Some(next) = self.redo.pop() else { return false };
        self.undo.push(Snapshot { text: self.text.clone(), anchor: self.anchor, head: self.head });
        self.text = next.text;
        self.anchor = self.clamp(next.anchor);
        self.head = self.clamp(next.head);
        self.version += 1;
        self.last_edit = None;
        self.highlights.retain(|h| {
            h.end <= self.text.len()
                && self.text.is_char_boundary(h.start)
                && self.text.is_char_boundary(h.end)
                && self.text[h.start..h.end] == h.quote
        });
        true
    }

    pub fn move_horizontally(&mut self, forward: bool, extend: bool, by_word: bool) {
        if !extend && !self.is_collapsed() {
            let (s, e) = self.selection();
            self.set_cursor(if forward { e } else { s });
            return;
        }
        let next = if forward {
            if by_word { word_end(&self.text, self.head) } else { next_boundary(&self.text, self.head) }
        } else if by_word {
            word_start(&self.text, self.head)
        } else {
            prev_boundary(&self.text, self.head)
        };
        self.move_head(next, extend);
    }

    pub fn word_at(&self, offset: usize) -> (usize, usize) {
        let pos = self.clamp(offset);
        let start = word_start(&self.text, pos);
        let end = word_end(&self.text, pos);
        (start, end)
    }

    pub fn line_range_at(&self, offset: usize) -> Range<usize> {
        let pos = self.clamp(offset);
        let start = self.text[..pos].rfind('\n').map_or(0, |n| n + 1);
        let end = self.text[pos..].find('\n').map_or(self.text.len(), |n| pos + n);
        start..end
    }

    pub fn line_col(&self, offset: usize) -> (usize, usize) {
        let pos = self.clamp(offset);
        let before = &self.text[..pos];
        let line = before.bytes().filter(|&b| b == b'\n').count() + 1;
        let col = before.rfind('\n').map_or(before.chars().count(), |n| before[n + 1..].chars().count()) + 1;
        (line, col)
    }

    pub fn word_count(&self) -> usize {
        self.text.split_whitespace().count()
    }

    pub fn toggle_wrap(&mut self, prefix: &str, suffix: &str) -> bool {
        if self.read_only {
            return false;
        }
        if suffix == "}"
            && let Some(aliases) = format_aliases(prefix)
        {
            return self.toggle_format_command(prefix, aliases);
        }
        let (s, e) = self.selection();
        let selected = &self.text[s..e];
        if selected.starts_with(prefix) && selected.ends_with(suffix) && selected.len() >= prefix.len() + suffix.len() {
            let inner = selected[prefix.len()..selected.len() - suffix.len()].to_owned();
            let ok = self.apply_replacement(s..e, &inner, EditKind::Other);
            if ok {
                self.set_selection(s, s + inner.len());
            }
            return ok;
        }
        if s >= prefix.len()
            && e + suffix.len() <= self.text.len()
            && self.text[s - prefix.len()..s] == *prefix
            && self.text[e..e + suffix.len()] == *suffix
        {
            let inner = selected.to_owned();
            let ws = s - prefix.len();
            let we = e + suffix.len();
            let ok = self.apply_replacement(ws..we, &inner, EditKind::Other);
            if ok {
                self.set_selection(ws, ws + inner.len());
            }
            return ok;
        }
        let wrapped = format!("{prefix}{selected}{suffix}");
        let ok = self.apply_replacement(s..e, &wrapped, EditKind::Other);
        if ok {
            if s == e {
                self.set_cursor(s + prefix.len());
            } else {
                self.set_selection(s + prefix.len(), s + prefix.len() + (e - s));
            }
        }
        ok
    }

    fn toggle_format_command(&mut self, prefix: &str, aliases: &[&str]) -> bool {
        let (raw_s, raw_e) = self.selection();
        let (s, e) = normalize_format_selection(&self.text, raw_s, raw_e);
        let wrap = find_enclosing_wrap(&self.text, s, e, aliases)
            .or_else(|| find_peeled_inner_wrap(&self.text, s, e, aliases));
        if let Some(wrap) = wrap {
            let unwrap_whole = s == e
                || (s <= wrap.content_start && e >= wrap.content_end)
                || is_pure_format_shell(&self.text, wrap.content_start, s, e, wrap.content_end);
            if !unwrap_whole
                && s >= wrap.content_start
                && e <= wrap.content_end
                && let Some(inner_stack) = inner_open_wraps(&self.text, wrap.content_start, s, e)
            {
                let open_inner = inner_stack.concat();
                let close_inner = "}".repeat(inner_stack.len());
                let before_raw = &self.text[wrap.content_start..s];
                let mid_raw = &self.text[s..e];
                let after_raw = &self.text[e..wrap.content_end];
                let before_piece = if before_raw == open_inner {
                    String::new()
                } else {
                    format!("{}{}{}}}", wrap.prefix, before_raw, close_inner)
                };
                let mid_piece = format!("{open_inner}{mid_raw}{close_inner}");
                let after_piece = if after_raw == close_inner {
                    String::new()
                } else {
                    format!("{}{}{}}}", wrap.prefix, open_inner, after_raw)
                };
                let replacement = format!("{before_piece}{mid_piece}{after_piece}");
                let new_s = wrap.cmd_start + before_piece.len() + open_inner.len();
                let new_e = new_s + mid_raw.len();
                let ok = self.apply_replacement(wrap.cmd_start..wrap.cmd_end, &replacement, EditKind::Other);
                if ok {
                    self.set_selection(new_s, new_e);
                }
                return ok;
            }
            let inner = self.text[wrap.content_start..wrap.content_end].to_owned();
            let prefix_len = wrap.content_start - wrap.cmd_start;
            let ok = self.apply_replacement(wrap.cmd_start..wrap.cmd_end, &inner, EditKind::Other);
            if ok {
                if s == e {
                    let pos = s.saturating_sub(prefix_len).clamp(wrap.cmd_start, wrap.cmd_start + inner.len());
                    self.set_cursor(pos);
                } else if s >= wrap.content_start && e <= wrap.content_end {
                    self.set_selection(s - prefix_len, e - prefix_len);
                } else {
                    self.set_selection(wrap.cmd_start, wrap.cmd_start + inner.len());
                }
            }
            return ok;
        }
        let selected = self.text[s..e].to_owned();
        let wrapped = format!("{prefix}{selected}}}");
        let ok = self.apply_replacement(s..e, &wrapped, EditKind::Other);
        if ok {
            if s == e {
                self.set_cursor(s + prefix.len());
            } else {
                self.set_selection(s + prefix.len(), s + prefix.len() + selected.len());
            }
        }
        ok
    }

    pub fn insert_heading(&mut self, cmd: &str) -> bool {
        if self.read_only {
            return false;
        }
        let (s, e) = self.selection();
        let selected = self.text[s..e].to_owned();
        let snippet = format!("\\{cmd}{{{selected}}}");
        let ok = self.apply_replacement(s..e, &snippet, EditKind::Other);
        if ok && selected.is_empty() {
            self.set_cursor(s + cmd.len() + 2);
        }
        ok
    }

    pub fn insert_list(&mut self, env: &str) -> bool {
        if self.read_only {
            return false;
        }
        let (s, e) = self.selection();
        let body = if s < e { self.text[s..e].to_owned() } else { String::new() };
        let snippet = format!("\\begin{{{env}}}\n  \\item {body}\n\\end{{{env}}}");
        let ok = self.apply_replacement(s..e, &snippet, EditKind::Other);
        if ok && body.is_empty() {
            let cursor = s + format!("\\begin{{{env}}}\n  \\item ").len();
            self.set_cursor(cursor);
        }
        ok
    }

    pub fn insert_display_math(&mut self) -> bool {
        if self.read_only {
            return false;
        }
        let (s, e) = self.selection();
        let body = self.text[s..e].to_owned();
        let snippet = format!("\\[\n  {body}\n\\]");
        let ok = self.apply_replacement(s..e, &snippet, EditKind::Other);
        if ok && body.is_empty() {
            self.set_cursor(s + 5);
        }
        ok
    }

    pub fn merge_highlights(
        &mut self,
        remove_existing: impl Fn(&LatexHighlight) -> bool,
        incoming: Vec<(String, IssueType, usize, usize)>,
    ) {
        self.highlights.retain(|h| !remove_existing(h));
        for (id, kind, start, end) in incoming {
            let s = self.clamp(start);
            let e = self.clamp(end);
            if s < e {
                let quote = self.text[s..e].to_owned();
                self.highlights.push(LatexHighlight { id, kind, start: s, end: e, quote });
            }
        }
        self.highlights.sort_by_key(|h| (h.start, h.end));
    }

    pub fn remove_highlight(&mut self, id: &str) {
        self.highlights.retain(|h| h.id != id);
        if self.active.as_deref() == Some(id) {
            self.active = None;
        }
    }

    pub fn highlight_at(&self, offset: usize) -> Option<&LatexHighlight> {
        self.highlights.iter().find(|h| offset >= h.start && offset < h.end)
    }

    pub fn highlight_range(&self, id: &str) -> Option<(usize, usize)> {
        self.highlights.iter().find(|h| h.id == id).map(|h| (h.start, h.end))
    }

    pub fn apply_suggestion(&mut self, id: &str, replacement: &str) -> bool {
        let Some((s, e)) = self.highlight_range(id) else { return false };
        self.remove_highlight(id);
        self.apply_replacement(s..e, replacement, EditKind::Other)
    }

    pub fn insert_citation_for_highlight(&mut self, id: &str, number: i64, cite_key: Option<&str>) -> bool {
        let Some((s, e)) = self.highlight_range(id) else { return false };
        let at = self.clamp(crate::citations::sentence_citation_offset(&self.text, s, e, true));
        let mark = crate::citations::latex_citation_mark(&self.text[..at], number, cite_key);
        self.remove_highlight(id);
        self.apply_replacement(at..at, &mark, EditKind::Other)
    }

    pub fn active_visual_state(&self) -> ActiveVisualState {
        let mut active = ActiveVisualState::default();
        let pos = self.clamp(self.head);
        let doc = parse_visual(&self.text);
        for block in &doc.blocks {
            match block {
                VisualBlock::Heading { level, content_range, command_range, .. }
                    if pos >= command_range.start && pos <= command_range.end =>
                {
                    active.heading_level = Some(*level);
                    let _ = content_range;
                }
                VisualBlock::ListItem { ordered, item_range, .. }
                    if pos >= item_range.start && pos <= item_range.end =>
                {
                    if *ordered {
                        active.ordered_list = true;
                    } else {
                        active.bullet_list = true;
                    }
                }
                _ => {}
            }
        }
        let (raw_s, raw_e) = self.selection();
        let (s, e) = normalize_format_selection(&self.text, raw_s, raw_e);
        let has_format = |aliases: &[&str]| {
            if s == e {
                is_wrapped_at(&self.text, s, aliases)
            } else {
                find_enclosing_wrap(&self.text, s, e, aliases).is_some()
                    || find_peeled_inner_wrap(&self.text, s, e, aliases).is_some()
            }
        };
        active.bold = has_format(&["\\textbf{", "\\bf{"]);
        active.italic = has_format(&["\\textit{", "\\emph{", "\\it{"]);
        active.underline = has_format(&["\\underline{"]);
        active
    }

    pub fn set_heading_level(&mut self, level: u8) -> bool {
        if self.read_only {
            return false;
        }
        let target_cmd = match level {
            0 => "chapter",
            1 => "section",
            2 => "subsection",
            3 => "subsubsection",
            _ => "paragraph",
        };
        let pos = self.clamp(self.head);
        let doc = parse_visual(&self.text);
        for block in &doc.blocks {
            if let VisualBlock::Heading { level: cur_level, command_range, content_range, .. } = block
                && pos >= command_range.start
                && pos <= command_range.end
            {
                let inner = self.text[content_range.clone()].to_owned();
                let rel = pos.saturating_sub(content_range.start).min(inner.len());
                if *cur_level == level {
                    let ok = self.apply_replacement(command_range.clone(), &inner, EditKind::Other);
                    if ok {
                        self.set_cursor(command_range.start + rel);
                    }
                    return ok;
                }
                let replacement = format!("\\{target_cmd}{{{inner}}}");
                let ok = self.apply_replacement(command_range.clone(), &replacement, EditKind::Other);
                if ok {
                    self.set_cursor(command_range.start + target_cmd.len() + 2 + rel);
                }
                return ok;
            }
        }
        let (s, e) = self.selection();
        if s < e {
            let selected = self.text[s..e].to_owned();
            let snippet = format!("\\{target_cmd}{{{selected}}}");
            let ok = self.apply_replacement(s..e, &snippet, EditKind::Other);
            if ok {
                self.set_selection(s + target_cmd.len() + 2, s + target_cmd.len() + 2 + selected.len());
            }
            return ok;
        }
        let line = self.line_range_at(pos);
        let trimmed = self.text[line.clone()].trim().to_owned();
        if trimmed.is_empty() {
            let snippet = format!("\\{target_cmd}{{}}");
            let ok = self.apply_replacement(line.clone(), &snippet, EditKind::Other);
            if ok {
                self.set_cursor(line.start + target_cmd.len() + 2);
            }
            return ok;
        }
        let snippet = format!("\\{target_cmd}{{{trimmed}}}");
        let ok = self.apply_replacement(line.clone(), &snippet, EditKind::Other);
        if ok {
            self.set_cursor(line.start + target_cmd.len() + 2 + trimmed.len());
        }
        ok
    }

    pub fn visual_enter(&mut self) -> bool {
        if self.read_only {
            return false;
        }
        let (s, e) = self.selection();
        if s < e {
            return self.apply_replacement(s..e, "\n\n", EditKind::Other);
        }
        let doc = parse_visual(&self.text);
        for block in &doc.blocks {
            if let VisualBlock::Heading { command_range, content_range, .. } = block
                && s >= content_range.start
                && s <= content_range.end
            {
                let before = self.text[content_range.start..s].to_owned();
                let after = self.text[s..content_range.end].trim_start().to_owned();
                let head_cmd = &self.text[command_range.start..content_range.start];
                let replacement = format!("{head_cmd}{before}}}\n\n{after}");
                let cursor = command_range.start + head_cmd.len() + before.len() + 3;
                let ok = self.apply_replacement(command_range.clone(), &replacement, EditKind::Other);
                if ok {
                    self.set_cursor(cursor);
                }
                return ok;
            }
            if let VisualBlock::ListItem { ordered, item_range, content_range, .. } = block
                && s >= item_range.start
                && s <= item_range.end
            {
                let inner = self.text[content_range.clone()].trim().to_owned();
                if inner.is_empty() {
                    let env = if *ordered { "enumerate" } else { "itemize" };
                    let end_tag = format!("\\end{{{env}}}");
                    let remove_end = if let Some(rel) = self.text[item_range.end..].find(&end_tag) {
                        item_range.end + rel + end_tag.len()
                    } else {
                        item_range.end
                    };
                    if let Some(rel) = self.text[item_range.end..].find(&end_tag) {
                        let tail = self.text[item_range.end..item_range.end + rel].to_owned();
                        let replacement = format!("{tail}{end_tag}\n\n");
                        let ok = self.apply_replacement(item_range.start..remove_end, &replacement, EditKind::Other);
                        return ok;
                    }
                    return self.apply_replacement(item_range.clone(), "\n", EditKind::Other);
                }
                return self.apply_replacement(s..s, "\n    \\item ", EditKind::Other);
            }
        }
        self.apply_replacement(s..s, "\n\n", EditKind::Other)
    }

    pub fn visual_backspace(&mut self, by_word: bool) -> bool {
        if self.read_only {
            return false;
        }
        if !self.is_collapsed() {
            return self.backspace(by_word);
        }
        let pos = self.clamp(self.head);
        let doc = parse_visual(&self.text);
        for block in &doc.blocks {
            if let VisualBlock::Heading { command_range, content_range, .. } = block
                && pos == content_range.start
            {
                let inner = self.text[content_range.clone()].to_owned();
                let ok = self.apply_replacement(command_range.clone(), &inner, EditKind::Other);
                if ok {
                    self.set_cursor(command_range.start);
                }
                return ok;
            }
            if let VisualBlock::ListItem { item_range, content_range, .. } = block
                && pos == content_range.start
                && item_range.start < content_range.start
            {
                return self.apply_replacement(item_range.start..content_range.start, "", EditKind::Other);
            }
        }
        self.backspace(by_word)
    }
}

const ALL_FORMAT_PREFIXES: &[&str] = &["\\textbf{", "\\bf{", "\\textit{", "\\emph{", "\\it{", "\\underline{"];

fn format_aliases(prefix: &str) -> Option<&'static [&'static str]> {
    match prefix {
        "\\textbf{" | "\\bf{" => Some(&["\\textbf{", "\\bf{"]),
        "\\textit{" | "\\emph{" | "\\it{" => Some(&["\\textit{", "\\emph{", "\\it{"]),
        "\\underline{" => Some(&["\\underline{"]),
        _ => None,
    }
}

struct WrapSpan {
    cmd_start: usize,
    content_start: usize,
    content_end: usize,
    cmd_end: usize,
    prefix: String,
}

fn find_matching_brace(text: &str, open_brace: usize) -> Option<usize> {
    let bytes = text.as_bytes();
    if bytes.get(open_brace) != Some(&b'{') {
        return None;
    }
    let mut depth = 0usize;
    let mut i = open_brace;
    while i < bytes.len() {
        if bytes[i] == b'\\' {
            i += if bytes.get(i + 1).is_some_and(|b| !b.is_ascii_alphabetic()) { 2 } else { 1 };
            continue;
        }
        if bytes[i] == b'{' {
            depth += 1;
        } else if bytes[i] == b'}' {
            depth -= 1;
            if depth == 0 {
                return Some(i);
            }
        }
        i += 1;
    }
    None
}

fn find_matching_open_brace(text: &str, close_brace: usize) -> Option<usize> {
    let bytes = text.as_bytes();
    if bytes.get(close_brace) != Some(&b'}') {
        return None;
    }
    let mut stack = Vec::new();
    let mut i = 0;
    while i <= close_brace {
        if bytes[i] == b'\\' {
            i += if bytes.get(i + 1).is_some_and(|b| !b.is_ascii_alphabetic()) { 2 } else { 1 };
            continue;
        }
        if bytes[i] == b'{' {
            stack.push(i);
        } else if bytes[i] == b'}' {
            let open = stack.pop();
            if i == close_brace {
                return open;
            }
        }
        i += 1;
    }
    None
}

fn is_escaped(text: &str, pos: usize) -> bool {
    let bytes = text.as_bytes();
    let mut backslashes = 0usize;
    let mut k = pos;
    while k > 0 && bytes[k - 1] == b'\\' {
        backslashes += 1;
        k -= 1;
    }
    backslashes % 2 == 1
}

fn normalize_format_selection(text: &str, mut s: usize, mut e: usize) -> (usize, usize) {
    if s >= e {
        return (s, e);
    }
    while e > s
        && text.as_bytes().get(e - 1) == Some(&b'}')
        && find_matching_open_brace(text, e - 1).is_some_and(|open| open < s)
    {
        e -= 1;
    }
    while s < e {
        let mut peeled = false;
        for prefix in ALL_FORMAT_PREFIXES {
            if text[s..].starts_with(prefix)
                && !is_escaped(text, s)
                && find_matching_brace(text, s + prefix.len() - 1).is_some_and(|close| close >= e)
            {
                s += prefix.len();
                peeled = true;
                break;
            }
        }
        if !peeled {
            break;
        }
    }
    (s, e)
}

fn find_enclosing_wrap(text: &str, s: usize, e: usize, aliases: &[&str]) -> Option<WrapSpan> {
    let mut best: Option<WrapSpan> = None;
    for prefix in aliases {
        let mut search = 0;
        while let Some(rel) = text[search..].find(prefix) {
            let cmd_start = search + rel;
            if cmd_start > s {
                break;
            }
            let open = cmd_start + prefix.len() - 1;
            let content_start = cmd_start + prefix.len();
            if !is_escaped(text, cmd_start)
                && let Some(content_end) = find_matching_brace(text, open)
            {
                let cmd_end = content_end + 1;
                let matches = if s == e { s >= content_start && s <= content_end } else { cmd_end >= e };
                if matches && best.as_ref().is_none_or(|b| cmd_start > b.cmd_start) {
                    best = Some(WrapSpan { cmd_start, content_start, content_end, cmd_end, prefix: (*prefix).into() });
                }
            }
            search = open + 1;
        }
    }
    best
}

fn find_peeled_inner_wrap(text: &str, s: usize, e: usize, aliases: &[&str]) -> Option<WrapSpan> {
    if s >= e {
        return None;
    }
    let mut cur_s = s;
    let mut cur_e = e;
    while cur_s < cur_e {
        let mut matched = None;
        for prefix in ALL_FORMAT_PREFIXES {
            if text[cur_s..].starts_with(prefix)
                && !is_escaped(text, cur_s)
                && find_matching_brace(text, cur_s + prefix.len() - 1) == Some(cur_e - 1)
            {
                matched = Some(*prefix);
                break;
            }
        }
        let prefix = matched?;
        if aliases.contains(&prefix) {
            return Some(WrapSpan {
                cmd_start: cur_s,
                content_start: cur_s + prefix.len(),
                content_end: cur_e - 1,
                cmd_end: cur_e,
                prefix: prefix.to_owned(),
            });
        }
        cur_s += prefix.len();
        cur_e -= 1;
    }
    None
}

fn is_pure_format_shell(
    text: &str,
    outer_start: usize,
    inner_start: usize,
    inner_end: usize,
    outer_end: usize,
) -> bool {
    let mut cur_s = outer_start;
    let mut cur_e = outer_end;
    while cur_s < inner_start && cur_e > inner_end {
        let mut peeled = false;
        for prefix in ALL_FORMAT_PREFIXES {
            if text[cur_s..].starts_with(prefix)
                && !is_escaped(text, cur_s)
                && find_matching_brace(text, cur_s + prefix.len() - 1) == Some(cur_e - 1)
            {
                cur_s += prefix.len();
                cur_e -= 1;
                peeled = true;
                break;
            }
        }
        if !peeled {
            return false;
        }
    }
    cur_s == inner_start && cur_e == inner_end
}

fn braces_balanced(text: &str) -> bool {
    let bytes = text.as_bytes();
    let mut depth = 0isize;
    let mut i = 0;
    while i < bytes.len() {
        if bytes[i] == b'\\' {
            i += if bytes.get(i + 1).is_some_and(|b| !b.is_ascii_alphabetic()) { 2 } else { 1 };
            continue;
        }
        if bytes[i] == b'{' {
            depth += 1;
        } else if bytes[i] == b'}' {
            depth -= 1;
            if depth < 0 {
                return false;
            }
        }
        i += 1;
    }
    depth == 0
}

fn inner_open_wraps(text: &str, range_start: usize, s: usize, e: usize) -> Option<Vec<&'static str>> {
    if !braces_balanced(&text[s..e]) {
        return None;
    }
    let bytes = text.as_bytes();
    let mut open_stack = Vec::new();
    let mut i = range_start;
    while i < s {
        let mut matched_prefix = None;
        for prefix in ALL_FORMAT_PREFIXES {
            if text[i..].starts_with(prefix) && !is_escaped(text, i) {
                matched_prefix = Some(*prefix);
                break;
            }
        }
        if let Some(prefix) = matched_prefix
            && let Some(close) = find_matching_brace(text, i + prefix.len() - 1)
        {
            if close >= e {
                open_stack.push(prefix);
                i += prefix.len();
                continue;
            }
            if close < s {
                i = close + 1;
                continue;
            }
            return None;
        }
        if bytes[i] == b'\\' {
            i += if bytes.get(i + 1).is_some_and(|b| !b.is_ascii_alphabetic()) { 2 } else { 1 };
            continue;
        }
        if bytes[i] == b'{' {
            if let Some(close) = find_matching_brace(text, i)
                && close < s
            {
                i = close + 1;
                continue;
            }
            return None;
        }
        if bytes[i] == b'}' {
            return None;
        }
        i += 1;
    }
    Some(open_stack)
}

fn is_wrapped_at(text: &str, pos: usize, prefixes: &[&str]) -> bool {
    find_enclosing_wrap(text, pos, pos, prefixes).is_some()
}

fn prev_boundary(text: &str, offset: usize) -> usize {
    if offset == 0 {
        return 0;
    }
    let mut i = offset - 1;
    while i > 0 && !text.is_char_boundary(i) {
        i -= 1;
    }
    i
}

fn next_boundary(text: &str, offset: usize) -> usize {
    if offset >= text.len() {
        return text.len();
    }
    let mut i = offset + 1;
    while i < text.len() && !text.is_char_boundary(i) {
        i += 1;
    }
    i
}

fn is_word_char(c: char) -> bool {
    c.is_alphanumeric() || c == '_'
}

fn word_start(text: &str, offset: usize) -> usize {
    let mut i = offset;
    let before = &text[..i];
    let mut iter = before.char_indices().rev().peekable();
    while let Some((idx, ch)) = iter.peek().copied() {
        if !is_word_char(ch) {
            i = idx;
            iter.next();
            if ch == '\n' {
                return i;
            }
        } else {
            break;
        }
    }
    for (idx, ch) in iter {
        if is_word_char(ch) {
            i = idx;
        } else {
            break;
        }
    }
    i
}

fn word_end(text: &str, offset: usize) -> usize {
    let mut i = offset;
    let after = &text[i..];
    let mut iter = after.char_indices().peekable();
    while let Some((rel, ch)) = iter.peek().copied() {
        if !is_word_char(ch) {
            i = offset + rel + ch.len_utf8();
            iter.next();
            if ch == '\n' {
                return i;
            }
        } else {
            break;
        }
    }
    for (rel, ch) in iter {
        if is_word_char(ch) {
            i = offset + rel + ch.len_utf8();
        } else {
            break;
        }
    }
    i
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn toggle_wrap_wraps_and_unwraps() {
        let mut buf = LatexBufferState::new("hello world".into());
        buf.set_selection(6, 11);
        assert!(buf.toggle_wrap("\\textbf{", "}"));
        assert_eq!(buf.text, "hello \\textbf{world}");
        assert!(buf.toggle_wrap("\\textbf{", "}"));
        assert_eq!(buf.text, "hello world");
    }

    #[test]
    fn highlights_shift_and_drop_when_edited() {
        let mut buf = LatexBufferState::new("Alpha typo beta.".into());
        let typo_start = buf.text.find("typo").unwrap();
        buf.merge_highlights(|_| true, vec![("i1".into(), IssueType::Spelling, typo_start, typo_start + 4)]);
        buf.set_cursor(0);
        buf.insert_text("XX ");
        assert_eq!(buf.highlight_range("i1"), Some((typo_start + 3, typo_start + 7)));
        assert!(buf.apply_suggestion("i1", "fixed"));
        assert_eq!(buf.text, "XX Alpha fixed beta.");
        assert!(buf.highlights.is_empty());
    }

    #[test]
    fn undo_and_redo_work() {
        let mut buf = LatexBufferState::new("abc".into());
        buf.set_cursor(3);
        buf.insert_text(" def");
        assert_eq!(buf.text, "abc def");
        assert!(buf.undo());
        assert_eq!(buf.text, "abc");
        assert!(buf.redo());
        assert_eq!(buf.text, "abc def");
    }

    #[test]
    fn active_visual_state_and_heading_transitions() {
        let mut buf = LatexBufferState::new("\\section{Intro}\nHello \\textbf{bold} world.".into());
        buf.set_cursor(10);
        let st = buf.active_visual_state();
        assert_eq!(st.heading_level, Some(1));
        assert!(buf.set_heading_level(2));
        assert!(buf.text.starts_with("\\subsection{Intro}"));
        assert!(buf.set_heading_level(2));
        assert!(buf.text.starts_with("Intro\n"));

        let bold_pos = buf.text.find("bold").unwrap() + 1;
        buf.set_cursor(bold_pos);
        assert!(buf.active_visual_state().bold);
    }

    #[test]
    fn visual_enter_and_backspace_handle_headings_and_lists() {
        let mut buf = LatexBufferState::new("\\section{Hello World}".into());
        let split = buf.text.find("World").unwrap();
        buf.set_cursor(split);
        assert!(buf.visual_enter());
        assert_eq!(buf.text, "\\section{Hello }\n\nWorld");

        let start_in = buf.text.find("Hello").unwrap();
        buf.set_cursor(start_in);
        assert!(buf.visual_backspace(false));
        assert_eq!(buf.text, "Hello \n\nWorld");

        let mut list = LatexBufferState::new("\\begin{itemize}\n    \\item First\n\\end{itemize}".into());
        let end_first = list.text.find("First").unwrap() + 5;
        list.set_cursor(end_first);
        assert!(list.visual_enter());
        assert!(list.text.contains("\\item First\n    \\item "));
    }

    #[test]
    fn insert_citation_appends_at_sentence_end() {
        let src = "Rivers carry sediment during severe floods. Next sentence.".to_owned();
        let mut buf = LatexBufferState::new(src.clone());
        let start = src.find("Rivers").unwrap();
        let end = src.find("sediment").unwrap() + "sediment".len();
        buf.highlights.push(LatexHighlight {
            id: "c1".into(),
            kind: IssueType::Source,
            start,
            end,
            quote: src[start..end].to_owned(),
        });
        assert!(buf.insert_citation_for_highlight("c1", 1, Some("rivers2022")));
        assert_eq!(buf.text, "Rivers carry sediment during severe floods~\\cite{rivers2022}. Next sentence.");
        assert!(buf.highlights.is_empty());
    }

    #[test]
    fn toggles_nested_bold_italic_underline_and_visual_selections() {
        let mut buf = LatexBufferState::new("\\textbf{\\textit{word}}".into());
        let w = buf.text.find("word").unwrap();
        buf.set_selection(w, w + 4);
        assert!(buf.active_visual_state().bold);
        assert!(buf.active_visual_state().italic);
        assert!(buf.toggle_wrap("\\textbf{", "}"));
        assert_eq!(buf.text, "\\textit{word}");
        assert_eq!(buf.selected_text(), "word");
        assert!(buf.toggle_wrap("\\textit{", "}"));
        assert_eq!(buf.text, "word");
        assert_eq!(buf.selected_text(), "word");

        let mut visual_sel = LatexBufferState::new("Hello \\textbf{\\textit{word}} world".into());
        let vs = visual_sel.text.find("word").unwrap();
        visual_sel.set_selection(vs, vs + 6);
        let st = visual_sel.active_visual_state();
        assert!(st.bold);
        assert!(st.italic);
        assert!(visual_sel.toggle_wrap("\\textit{", "}"));
        assert_eq!(visual_sel.text, "Hello \\textbf{word} world");
        assert_eq!(visual_sel.selected_text(), "word");
        assert!(visual_sel.toggle_wrap("\\textbf{", "}"));
        assert_eq!(visual_sel.text, "Hello word world");
        assert_eq!(visual_sel.selected_text(), "word");

        let mut triple = LatexBufferState::new("\\textbf{\\underline{\\textit{word}}}".into());
        let tw = triple.text.find("word").unwrap();
        triple.set_selection(tw, tw + 4);
        assert!(triple.toggle_wrap("\\underline{", "}"));
        assert_eq!(triple.text, "\\textbf{\\textit{word}}");
        assert!(triple.toggle_wrap("\\textbf{", "}"));
        assert_eq!(triple.text, "\\textit{word}");

        let mut emph = LatexBufferState::new("\\emph{word}".into());
        let ew = emph.text.find("word").unwrap();
        emph.set_selection(ew, ew + 4);
        assert!(emph.active_visual_state().italic);
        assert!(emph.toggle_wrap("\\textit{", "}"));
        assert_eq!(emph.text, "word");

        let mut full_sel = LatexBufferState::new("\\textbf{\\textit{word}}".into());
        let end = full_sel.text.len();
        full_sel.set_selection(0, end);
        assert!(full_sel.active_visual_state().bold);
        assert!(full_sel.active_visual_state().italic);
        assert!(full_sel.toggle_wrap("\\textit{", "}"));
        assert_eq!(full_sel.text, "\\textbf{word}");

        let mut cursor_in = LatexBufferState::new("\\textbf{\\textit{word}}".into());
        let cw = cursor_in.text.find("word").unwrap() + 2;
        cursor_in.set_cursor(cw);
        assert!(cursor_in.toggle_wrap("\\textbf{", "}"));
        assert_eq!(cursor_in.text, "\\textit{word}");
        assert_eq!(cursor_in.head, cursor_in.text.find("word").unwrap() + 2);

        let mut partial = LatexBufferState::new("\\textbf{one two three}".into());
        let ps = partial.text.find("two").unwrap();
        partial.set_selection(ps, ps + 3);
        assert!(partial.toggle_wrap("\\textbf{", "}"));
        assert_eq!(partial.text, "\\textbf{one }two\\textbf{ three}");
        assert_eq!(partial.selected_text(), "two");

        let mut nested_partial = LatexBufferState::new("\\textbf{\\textit{one two}}".into());
        let ns = nested_partial.text.find("two").unwrap();
        nested_partial.set_selection(ns, ns + 3);
        assert!(nested_partial.toggle_wrap("\\textbf{", "}"));
        assert_eq!(nested_partial.text, "\\textbf{\\textit{one }}\\textit{two}");
        assert_eq!(nested_partial.selected_text(), "two");
    }
}
