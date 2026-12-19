//! The draft editor without UI: the document, the selection, every editing
//! command, undo, and the review's highlights. Commands follow Tiptap's
//! StarterKit as the web app configures it (`WorkTab.tsx`): Enter, Backspace,
//! Tab and Shift-Tab in lists (`ListKeymap`), the Markdown-style input rules,
//! and the trailing paragraph.

use std::time::{Duration, Instant};

use serde_json::json;

use super::model::{Block, BlockKind, Container, ContainerKind, Doc, Marks, shared_depth};
use super::text::{Change, DraftText, Pos, from_linear, linear_text, text_between, to_linear};
use crate::api::IssueType;

/// Edits closer together than this undo as one step (ProseMirror's `newGroupDelay`).
const GROUP_DELAY: Duration = Duration::from_millis(500);
/// Undo steps kept (ProseMirror's history depth).
const HISTORY_DEPTH: usize = 100;

/// A review issue shown in the draft, in linear offsets (see `text.rs`).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Highlight {
    pub id: String,
    pub kind: IssueType,
    pub start: usize,
    pub end: usize,
    /// The text it covered when reviewed; once that changes, the issue is gone.
    pub quote: String,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum EditKind {
    /// Typing and deleting single characters, grouped in undo.
    Typing,
    Other,
}

#[derive(Clone, Debug)]
struct Snapshot {
    doc: Doc,
    anchor: Pos,
    head: Pos,
}

#[derive(Clone, Debug)]
pub struct EditorState {
    pub doc: Doc,
    pub anchor: Pos,
    pub head: Pos,
    /// Marks the next typed text takes, set by toggling a mark with nothing selected.
    stored_marks: Option<Marks>,
    pub highlights: Vec<Highlight>,
    pub active: Option<String>,
    /// While a review runs, the text must stay as it was sent.
    pub read_only: bool,
    undo: Vec<Snapshot>,
    redo: Vec<Snapshot>,
    last_edit: Option<(Instant, EditKind)>,
    /// Bumped on every change to the document's content.
    pub version: u64,
}

impl EditorState {
    pub fn new(doc: Doc) -> Self {
        let start = Pos::new(doc.blocks.iter().position(|b| b.kind.is_text()).unwrap_or(0), 0);
        Self {
            doc,
            anchor: start,
            head: start,
            stored_marks: None,
            highlights: Vec::new(),
            active: None,
            read_only: false,
            undo: Vec::new(),
            redo: Vec::new(),
            last_edit: None,
            version: 0,
        }
    }

    // Selection

    /// The selection, start first.
    pub fn selection(&self) -> (Pos, Pos) {
        if self.anchor <= self.head { (self.anchor, self.head) } else { (self.head, self.anchor) }
    }

    pub fn is_collapsed(&self) -> bool {
        self.anchor == self.head
    }

    pub fn set_selection(&mut self, anchor: Pos, head: Pos) {
        self.anchor = self.clamp(anchor);
        self.head = self.clamp(head);
        self.stored_marks = None;
    }

    pub fn set_cursor(&mut self, pos: Pos) {
        self.set_selection(pos, pos);
    }

    /// Moves the head, keeping the anchor when extending.
    pub fn move_head(&mut self, pos: Pos, extend: bool) {
        let anchor = if extend { self.anchor } else { pos };
        self.set_selection(anchor, pos);
    }

    pub fn select_all(&mut self) {
        let last = self.doc.blocks.len() - 1;
        self.set_selection(Pos::new(0, 0), Pos::new(last, self.doc.blocks[last].len()));
    }

    /// A position that exists: inside a text block, on a character boundary.
    pub fn clamp(&self, pos: Pos) -> Pos {
        let blocks = &self.doc.blocks;
        let mut index = pos.block.min(blocks.len() - 1);
        if !blocks[index].kind.is_text() {
            match self.text_block_from(index, true).or_else(|| self.text_block_from(index, false)) {
                Some(found) => index = found,
                None => return Pos::new(index, 0),
            }
            let offset = if index < pos.block { blocks[index].len() } else { 0 };
            return Pos::new(index, offset);
        }
        let text = &blocks[index].text;
        let mut offset = pos.offset.min(text.len());
        while !text.is_char_boundary(offset) {
            offset -= 1;
        }
        Pos::new(index, offset)
    }

    /// The nearest text block at or after (`forward`) or before `index`.
    fn text_block_from(&self, index: usize, forward: bool) -> Option<usize> {
        let blocks = &self.doc.blocks;
        if forward {
            (index..blocks.len()).find(|&i| blocks[i].kind.is_text())
        } else {
            (0..=index.min(blocks.len() - 1)).rev().find(|&i| blocks[i].kind.is_text())
        }
    }

    /// One character (or word) to the left or right, crossing into the neighbouring text block.
    pub fn step(&self, pos: Pos, forward: bool, by_word: bool) -> Pos {
        let text = &self.doc.blocks[pos.block].text;
        if forward {
            if pos.offset < text.len() {
                let offset = if by_word { word_end(text, pos.offset) } else { next_boundary(text, pos.offset) };
                return Pos::new(pos.block, offset);
            }
            match self.text_block_from(pos.block + 1, true) {
                Some(next) => Pos::new(next, 0),
                None => pos,
            }
        } else {
            if pos.offset > 0 {
                let offset = if by_word { word_start(text, pos.offset) } else { previous_boundary(text, pos.offset) };
                return Pos::new(pos.block, offset);
            }
            match pos.block.checked_sub(1).and_then(|i| self.text_block_from(i, false)) {
                Some(previous) => Pos::new(previous, self.doc.blocks[previous].len()),
                None => pos,
            }
        }
    }

    /// Left/Right: collapses a selection to its edge, or moves one step.
    pub fn move_horizontally(&mut self, forward: bool, extend: bool, by_word: bool) {
        if !extend && !self.is_collapsed() {
            let (start, end) = self.selection();
            self.set_cursor(if forward { end } else { start });
            return;
        }
        let pos = self.step(self.head, forward, by_word);
        self.move_head(pos, extend);
    }

    pub fn doc_start(&self) -> Pos {
        self.clamp(Pos::new(0, 0))
    }

    pub fn doc_end(&self) -> Pos {
        let last = self.doc.blocks.len() - 1;
        self.clamp(Pos::new(last, self.doc.blocks[last].len()))
    }

    /// The word around `pos` (or the run of spaces or punctuation there).
    pub fn word_at(&self, pos: Pos) -> (Pos, Pos) {
        let text = &self.doc.blocks[pos.block].text;
        let class_at = |offset: usize| text[offset..].chars().next().map(char_class);
        let class = class_at(pos.offset).or_else(|| text[..pos.offset].chars().next_back().map(char_class));
        let Some(class) = class else { return (pos, pos) };
        let mut start = pos.offset;
        while let Some(ch) = text[..start].chars().next_back() {
            if char_class(ch) != class {
                break;
            }
            start -= ch.len_utf8();
        }
        let mut end = pos.offset;
        while let Some(ch) = text[end..].chars().next() {
            if char_class(ch) != class {
                break;
            }
            end += ch.len_utf8();
        }
        (Pos::new(pos.block, start), Pos::new(pos.block, end))
    }

    pub fn selected_text(&self) -> String {
        let (start, end) = self.selection();
        text_between(&self.doc, start, end)
    }

    // Formatting state, for the toolbar

    /// The marks of the selection (all of it has them) or of the cursor.
    pub fn active_marks(&self) -> Marks {
        if self.is_collapsed() {
            return self.typing_marks();
        }
        let (start, end) = self.selection();
        [Marks::BOLD, Marks::ITALIC, Marks::STRIKE]
            .into_iter()
            .filter(|&mark| self.range_has_mark(start, end, mark))
            .fold(Marks::NONE, |marks, mark| marks.with(mark, true))
    }

    fn typing_marks(&self) -> Marks {
        self.stored_marks.unwrap_or_else(|| self.doc.blocks[self.head.block].marks_at(self.head.offset))
    }

    fn range_has_mark(&self, start: Pos, end: Pos, mark: Marks) -> bool {
        let mut any = false;
        for (index, block) in self.doc.blocks.iter().enumerate().take(end.block + 1).skip(start.block) {
            if !block.kind.is_text() {
                continue;
            }
            let from = if index == start.block { start.offset } else { 0 };
            let to = if index == end.block { end.offset } else { block.len() };
            if from < to {
                any = true;
                if !block.has_mark(from..to, mark) {
                    return false;
                }
            }
        }
        any
    }

    pub fn is_heading(&self, level: u8) -> bool {
        self.doc.blocks[self.head.block].kind == BlockKind::Heading(level)
    }

    /// Whether the cursor is inside a container of `kind` (at any depth, like Tiptap's `isActive`).
    pub fn is_inside(&self, kind: ContainerKind) -> bool {
        self.doc.blocks[self.head.block].path.iter().any(|c| c.kind == kind)
    }

    // Editing

    /// Runs an edit as one transaction: normalizes, records undo, and moves
    /// the highlights. `hint` is where the edit starts, as a linear offset.
    fn edit(&mut self, kind: EditKind, apply: impl FnOnce(&mut Self)) -> bool {
        if self.read_only {
            return false;
        }
        let before = Snapshot { doc: self.doc.clone(), anchor: self.anchor, head: self.head };
        let old_text = linear_text(&self.doc);
        let hint = to_linear(&self.doc, self.selection().0);
        let stored = self.stored_marks;
        apply(self);
        self.doc.normalize();
        let (anchor, head) = (self.clamp(self.anchor), self.clamp(self.head));
        (self.anchor, self.head) = (anchor, head);
        if self.doc.blocks == before.doc.blocks {
            return false;
        }
        if self.stored_marks == stored {
            self.stored_marks = None;
        }
        let now = Instant::now();
        let grouped = kind == EditKind::Typing
            && self.last_edit.is_some_and(|(at, last)| last == EditKind::Typing && now - at < GROUP_DELAY);
        if !grouped {
            self.undo.push(before);
            if self.undo.len() > HISTORY_DEPTH {
                self.undo.remove(0);
            }
        }
        self.redo.clear();
        self.last_edit = Some((now, kind));
        self.changed(&old_text, hint);
        true
    }

    /// After any document change: maps the highlights and drops stale ones.
    fn changed(&mut self, old_text: &str, hint: usize) {
        self.version += 1;
        let new_text = linear_text(&self.doc);
        if let Some(change) = Change::between(old_text, &new_text, hint) {
            for highlight in &mut self.highlights {
                highlight.start = change.map(highlight.start, 1);
                highlight.end = change.map(highlight.end, -1);
            }
        }
        let doc = &self.doc;
        self.highlights.retain(|h| {
            h.start < h.end && text_between(doc, from_linear(doc, h.start), from_linear(doc, h.end)) == h.quote
        });
        if self.active.as_ref().is_some_and(|id| !self.highlights.iter().any(|h| &h.id == id)) {
            self.active = None;
        }
    }

    pub fn can_undo(&self) -> bool {
        !self.undo.is_empty()
    }

    pub fn undo(&mut self) -> bool {
        self.restore(true)
    }

    pub fn redo(&mut self) -> bool {
        self.restore(false)
    }

    fn restore(&mut self, undo: bool) -> bool {
        if self.read_only {
            return false;
        }
        let (from, to) = if undo { (&mut self.undo, &mut self.redo) } else { (&mut self.redo, &mut self.undo) };
        let Some(snapshot) = from.pop() else { return false };
        to.push(Snapshot { doc: self.doc.clone(), anchor: self.anchor, head: self.head });
        let old_text = linear_text(&self.doc);
        self.doc = snapshot.doc;
        self.anchor = self.clamp(snapshot.anchor);
        self.head = self.clamp(snapshot.head);
        self.stored_marks = None;
        self.last_edit = None;
        self.changed(&old_text, usize::MAX);
        true
    }

    /// Typed text (a key, or text from the IME); runs the input rules after one character.
    pub fn type_text(&mut self, text: &str) -> bool {
        let single = text.chars().count() == 1 && text != "\n";
        let kind = if single { EditKind::Typing } else { EditKind::Other };
        self.edit(kind, |this| {
            this.delete_selection();
            this.insert(text);
            if single {
                this.input_rules();
            }
        })
    }

    /// Pasted plain text: each line becomes a paragraph.
    pub fn paste(&mut self, text: &str) -> bool {
        let text = text.replace("\r\n", "\n").replace('\r', "\n");
        self.edit(EditKind::Other, |this| {
            this.delete_selection();
            this.insert(&text);
        })
    }

    /// Replaces `from..to` with `text` without input rules (IME composition, applied suggestions).
    pub fn replace(&mut self, from: Pos, to: Pos, text: &str) -> bool {
        self.edit(EditKind::Other, |this| {
            this.set_selection(from, to);
            this.delete_selection();
            this.insert(text);
        })
    }

    /// Shift-Enter: a line break inside the paragraph.
    pub fn hard_break(&mut self) -> bool {
        self.edit(EditKind::Other, |this| {
            this.delete_selection();
            let marks = this.typing_marks();
            let Pos { block, offset } = this.head;
            if this.doc.blocks[block].kind.is_text() {
                this.doc.blocks[block].insert(offset, "\n", marks);
                this.set_cursor(Pos::new(block, offset + 1));
            }
        })
    }

    fn delete_selection(&mut self) {
        // With nothing selected, the marks chosen for typing must survive.
        if !self.is_collapsed() {
            let (from, to) = self.selection();
            self.delete_range(from, to);
        }
    }

    fn delete_range(&mut self, from: Pos, to: Pos) {
        if from >= to {
            return;
        }
        let blocks = &mut self.doc.blocks;
        if from.block == to.block {
            blocks[from.block].remove(from.offset..to.offset);
            self.set_cursor(from);
            return;
        }
        let (tail, spans) =
            if blocks[to.block].kind.is_text() { blocks[to.block].split_off(to.offset) } else { Default::default() };
        if blocks[from.block].kind.is_text() {
            blocks[from.block].split_off(from.offset);
            blocks[from.block].append(&tail, &spans);
            blocks.drain(from.block + 1..=to.block);
            self.set_cursor(from);
        } else {
            let last = &mut blocks[to.block];
            last.text.clear();
            last.spans.clear();
            last.append(&tail, &spans);
            blocks.drain(from.block..to.block);
            self.set_cursor(Pos::new(from.block, 0));
        }
    }

    /// Inserts text at the cursor with the current marks; newlines start new paragraphs.
    fn insert(&mut self, text: &str) {
        let marks = self.typing_marks();
        for (index, line) in text.split('\n').enumerate() {
            if index > 0 {
                self.split_plain();
            }
            let Pos { block, offset } = self.head;
            if !self.doc.blocks[block].kind.is_text() {
                continue;
            }
            self.doc.blocks[block].insert(offset, line, marks);
            self.set_cursor(Pos::new(block, offset + line.len()));
        }
    }

    /// Splits the cursor's block in two, the new one a paragraph in the same containers.
    fn split_plain(&mut self) {
        let Pos { block, offset } = self.head;
        let (text, spans) = self.doc.blocks[block].split_off(offset);
        let mut next = Block::paragraph(self.doc.blocks[block].path.clone());
        next.append(&text, &spans);
        self.doc.blocks.insert(block + 1, next);
        self.set_cursor(Pos::new(block + 1, 0));
    }

    /// Enter: splits the block (a list item into two items); an empty block in
    /// a list or quote leaves it instead (`splitListItem`, `liftEmptyBlock`).
    pub fn enter(&mut self) -> bool {
        self.edit(EditKind::Other, |this| {
            this.delete_selection();
            let Pos { block: index, offset } = this.head;
            let block = &this.doc.blocks[index];
            if !block.kind.is_text() {
                return;
            }
            if block.is_empty() && !block.path.is_empty() {
                this.lift(index);
                return;
            }
            let marks = this.typing_marks();
            let in_item = block.path.last().is_some_and(|c| c.kind == ContainerKind::Item);
            let (text, spans) = this.doc.blocks[index].split_off(offset);
            let kind = match this.doc.blocks[index].kind {
                BlockKind::Heading(_) if text.is_empty() => BlockKind::Paragraph,
                ref kind => kind.clone(),
            };
            let mut path = this.doc.blocks[index].path.clone();
            if in_item {
                let depth = path.len() - 1;
                let item = this.doc.container(ContainerKind::Item, None);
                let run = this.doc.run_of(index, depth);
                for block in &mut this.doc.blocks[index + 1..run.end] {
                    block.path[depth] = item.clone();
                }
                path[depth] = item;
            }
            let mut next = Block::new(kind, path);
            next.append(&text, &spans);
            this.doc.blocks.insert(index + 1, next);
            this.set_cursor(Pos::new(index + 1, 0));
            if marks != Marks::NONE {
                this.stored_marks = Some(marks);
            }
        })
    }

    pub fn backspace(&mut self, by_word: bool) -> bool {
        if !self.is_collapsed() {
            return self.edit(EditKind::Other, Self::delete_selection);
        }
        let Pos { block: index, offset } = self.head;
        if offset > 0 {
            let start = self.step(self.head, false, by_word);
            return self.edit(EditKind::Typing, |this| this.delete_range(start, Pos::new(index, offset)));
        }
        self.edit(EditKind::Other, |this| {
            let block = &this.doc.blocks[index];
            let first_in_container = block.path.last().is_some_and(|_| {
                let depth = block.path.len() - 1;
                this.doc.run_of(index, depth).start == index
            });
            if first_in_container {
                // The first paragraph of a list item or quote: leave it (`liftListItem`, `lift`).
                this.lift(index);
            } else if index == 0 {
                // At the very start a heading turns back into a paragraph (Tiptap's `clearNodes`).
                this.doc.blocks[0].kind = BlockKind::Paragraph;
            } else if !this.doc.blocks[index - 1].kind.is_text() {
                this.doc.blocks.remove(index - 1);
                this.set_cursor(Pos::new(index - 1, 0));
            } else {
                let previous = Pos::new(index - 1, this.doc.blocks[index - 1].len());
                this.delete_range(previous, Pos::new(index, 0));
            }
        })
    }

    pub fn delete(&mut self, by_word: bool) -> bool {
        if !self.is_collapsed() {
            return self.edit(EditKind::Other, Self::delete_selection);
        }
        let Pos { block: index, offset } = self.head;
        let length = self.doc.blocks[index].len();
        if offset < length {
            let end = self.step(self.head, true, by_word);
            return self.edit(EditKind::Typing, |this| this.delete_range(Pos::new(index, offset), end));
        }
        if index + 1 >= self.doc.blocks.len() {
            return false;
        }
        self.edit(EditKind::Other, |this| {
            if this.doc.blocks[index + 1].kind.is_text() {
                this.delete_range(Pos::new(index, offset), Pos::new(index + 1, 0));
            } else {
                this.doc.blocks.remove(index + 1);
            }
        })
    }

    /// Takes block `index` out of its innermost container. A list item goes
    /// whole: into the outer list when nested, out of the list otherwise.
    fn lift(&mut self, index: usize) {
        let path = self.doc.blocks[index].path.clone();
        let Some(depth) = path.len().checked_sub(1) else { return };
        match path[depth].kind {
            ContainerKind::Item => self.lift_item(index, depth),
            _ => {
                self.doc.blocks[index].path.remove(depth);
            }
        }
    }

    fn lift_item(&mut self, index: usize, depth: usize) {
        let run = self.doc.run_of(index, depth);
        let path = self.doc.blocks[index].path.clone();
        let outer_item = depth.checked_sub(2).filter(|&k| path[k].kind == ContainerKind::Item);
        let item = outer_item.map(|_| self.doc.container(ContainerKind::Item, None));
        for block in &mut self.doc.blocks[run] {
            let rest = block.path.split_off(depth + 1);
            match (outer_item, &item) {
                (Some(k), Some(item)) => {
                    block.path.truncate(k);
                    block.path.push(item.clone());
                }
                _ => block.path.truncate(depth - 1),
            }
            block.path.extend(rest);
        }
    }

    /// Tab in a list: the item moves into the previous item, as a nested list (`sinkListItem`).
    pub fn sink(&mut self) -> bool {
        let index = self.head.block;
        let path = self.doc.blocks[index].path.clone();
        let Some(depth) = path.iter().rposition(|c| c.kind == ContainerKind::Item) else { return false };
        let run = self.doc.run_of(index, depth);
        let Some(previous) = run.start.checked_sub(1).map(|i| &self.doc.blocks[i]) else { return false };
        if shared_depth(&previous.path, &path) != depth || previous.path.get(depth).is_none() {
            return false;
        }
        let previous_item = previous.path[depth].clone();
        let list = path[depth - 1].clone();
        let reuse = previous.path.get(depth + 1).filter(|c| c.kind == list.kind).cloned();
        self.edit(EditKind::Other, |this| {
            let nested = reuse.unwrap_or_else(|| this.doc.container(list.kind, new_list_attrs(list.kind, 1)));
            let item = this.doc.container(ContainerKind::Item, None);
            for block in &mut this.doc.blocks[run] {
                let rest = block.path.split_off(depth + 1);
                block.path.truncate(depth);
                block.path.extend([previous_item.clone(), nested.clone(), item.clone()]);
                block.path.extend(rest);
            }
        })
    }

    /// Shift-Tab in a list: the item moves out one level (`liftListItem`).
    pub fn lift_list_item(&mut self) -> bool {
        let index = self.head.block;
        let Some(depth) = self.doc.blocks[index].path.iter().rposition(|c| c.kind == ContainerKind::Item) else {
            return false;
        };
        self.edit(EditKind::Other, |this| this.lift_item(index, depth))
    }

    /// The blocks the selection touches.
    fn selected_blocks(&self) -> std::ops::RangeInclusive<usize> {
        let (start, end) = self.selection();
        start.block..=end.block
    }

    /// Bold, italic or strike: on the selection, or for the next typed text.
    pub fn toggle_mark(&mut self, mark: Marks) -> bool {
        if self.read_only {
            return false;
        }
        if self.is_collapsed() {
            let marks = self.typing_marks();
            self.stored_marks = Some(marks.with(mark, !marks.contains(mark)));
            return true;
        }
        let (start, end) = self.selection();
        let on = !self.range_has_mark(start, end, mark);
        self.edit(EditKind::Other, |this| {
            for (index, block) in this.doc.blocks.iter_mut().enumerate().take(end.block + 1).skip(start.block) {
                let from = if index == start.block { start.offset } else { 0 };
                let to = if index == end.block { end.offset } else { block.len() };
                block.set_mark(from..to, mark, on);
            }
        })
    }

    /// Whether block `index` opens a list item (and so must stay a paragraph).
    fn opens_item(&self, index: usize) -> bool {
        let block = &self.doc.blocks[index];
        block.path.last().is_some_and(|c| c.kind == ContainerKind::Item)
            && self.doc.run_of(index, block.path.len() - 1).start == index
    }

    /// Headings on or off for the selected blocks (`toggleHeading`).
    pub fn toggle_heading(&mut self, level: u8) -> bool {
        let range = self.selected_blocks();
        let all = range.clone().filter(|&i| self.doc.blocks[i].kind.is_text()).all(|i| self.is_heading_at(i, level));
        self.set_block_kind(if all { BlockKind::Paragraph } else { BlockKind::Heading(level) })
    }

    fn is_heading_at(&self, index: usize, level: u8) -> bool {
        self.doc.blocks[index].kind == BlockKind::Heading(level)
    }

    pub fn set_block_kind(&mut self, kind: BlockKind) -> bool {
        let range = self.selected_blocks();
        let skip: Vec<usize> = range.clone().filter(|&i| self.opens_item(i)).collect();
        self.edit(EditKind::Other, |this| {
            for index in range {
                if this.doc.blocks[index].kind.is_text() && (kind == BlockKind::Paragraph || !skip.contains(&index)) {
                    this.doc.blocks[index].kind = kind.clone();
                }
            }
        })
    }

    /// The bullet or numbered list button (`toggleBulletList`, `toggleOrderedList`).
    pub fn toggle_list(&mut self, kind: ContainerKind) -> bool {
        let range = self.selected_blocks();
        let first = *range.start();
        let path = self.doc.blocks[first].path.clone();
        if let Some(depth) = path.iter().rposition(|c| c.kind.is_list()) {
            let list = path[depth].clone();
            if list.kind == kind {
                // The same list: its selected items leave it.
                return self.edit(EditKind::Other, |this| {
                    let mut index = *range.end() + 1;
                    while index > first {
                        index -= 1;
                        let block = &this.doc.blocks[index];
                        if block.path.len() > depth + 1 && block.path[depth].same(&list) {
                            let start = this.doc.run_of(index, depth + 1).start;
                            this.lift_item(index, depth + 1);
                            index = start.max(first);
                        }
                    }
                });
            }
            // The other kind of list: change it.
            let run = self.doc.run_of(first, depth);
            return self.edit(EditKind::Other, |this| {
                let changed = Container { kind, id: list.id, attrs: new_list_attrs(kind, 1) };
                for block in &mut this.doc.blocks[run] {
                    block.path[depth] = changed.clone();
                }
            });
        }
        self.edit(EditKind::Other, |this| this.wrap_in_list(range, kind, 1))
    }

    /// Wraps blocks in a list, one item per block (or per container at the
    /// wrapping depth), joining a list of the same kind right before or after.
    fn wrap_in_list(&mut self, range: std::ops::RangeInclusive<usize>, kind: ContainerKind, start: u64) {
        let depth = common_depth(&self.doc.blocks[range.clone()]);
        let first = *range.start();
        let parent = self.doc.blocks[first].path[..depth].to_vec();
        let neighbour = |block: Option<&Block>| {
            block
                .filter(|b| shared_depth(&b.path, &parent) == depth)
                .and_then(|b| b.path.get(depth))
                .filter(|c| c.kind == kind)
                .cloned()
        };
        let before = neighbour(first.checked_sub(1).map(|i| &self.doc.blocks[i]));
        let after_index = *range.end() + 1;
        let after = neighbour(self.doc.blocks.get(after_index));
        let list = before.unwrap_or_else(|| self.doc.container(kind, new_list_attrs(kind, start)));
        let mut previous: Option<Container> = None;
        let mut item = None;
        for index in range {
            let grouping = self.doc.blocks[index].path.get(depth).cloned();
            let same_group = matches!((&grouping, &previous), (Some(a), Some(b)) if a.same(b));
            if !same_group || item.is_none() {
                item = Some(self.doc.container(ContainerKind::Item, None));
            }
            previous = grouping;
            let block = &mut self.doc.blocks[index];
            block.path.splice(depth..depth, [list.clone(), item.clone().expect("item")]);
        }
        if after.is_some() {
            let run = self.doc.run_of(after_index, depth);
            for block in &mut self.doc.blocks[run] {
                block.path[depth] = list.clone();
            }
        }
    }

    /// The quote button (`toggleBlockquote`).
    pub fn toggle_blockquote(&mut self) -> bool {
        let range = self.selected_blocks();
        let first = *range.start();
        let path = self.doc.blocks[first].path.clone();
        if let Some(depth) = path.iter().rposition(|c| c.kind == ContainerKind::Blockquote) {
            let quote = path[depth].clone();
            return self.edit(EditKind::Other, |this| {
                for index in range {
                    let block = &mut this.doc.blocks[index];
                    if block.path.get(depth).is_some_and(|c| c.same(&quote)) {
                        block.path.remove(depth);
                    }
                }
            });
        }
        if self.wraps_item_start(&range) {
            return false;
        }
        self.edit(EditKind::Other, |this| this.wrap_in_quote(range))
    }

    /// Whether wrapping these blocks would push a list item's leading paragraph down a level.
    fn wraps_item_start(&self, range: &std::ops::RangeInclusive<usize>) -> bool {
        let depth = common_depth(&self.doc.blocks[range.clone()]);
        depth > 0 && self.doc.blocks[*range.start()].path[depth - 1].kind == ContainerKind::Item && {
            let index = *range.start();
            self.doc.run_of(index, depth - 1).start == index
        }
    }

    fn wrap_in_quote(&mut self, range: std::ops::RangeInclusive<usize>) {
        let depth = common_depth(&self.doc.blocks[range.clone()]);
        let first = *range.start();
        let previous = first.checked_sub(1).map(|i| &self.doc.blocks[i]);
        let path = &self.doc.blocks[first].path;
        let joined = previous
            .filter(|p| shared_depth(&p.path, path) == depth)
            .and_then(|p| p.path.get(depth))
            .filter(|c| c.kind == ContainerKind::Blockquote)
            .cloned();
        let quote = joined.unwrap_or_else(|| self.doc.container(ContainerKind::Blockquote, None));
        for index in range {
            self.doc.blocks[index].path.insert(depth, quote.clone());
        }
    }

    // Input rules (Tiptap's StarterKit), checked after each typed character.

    fn input_rules(&mut self) {
        let Pos { block: index, offset } = self.head;
        let block = &self.doc.blocks[index];
        if !block.kind.is_text() {
            return;
        }
        let before = block.text[..offset].to_owned();
        let opens_item = self.opens_item(index);
        if !opens_item {
            if let Some(level) = heading_prefix(&before) {
                self.doc.blocks[index].remove(0..offset);
                self.doc.blocks[index].kind = BlockKind::Heading(level);
                self.set_cursor(Pos::new(index, 0));
                return;
            }
            let wrapping = if is_bullet_prefix(&before) {
                Some((ContainerKind::BulletList, 1))
            } else {
                ordered_prefix(&before).map(|start| (ContainerKind::OrderedList, start))
            };
            if let Some((kind, start)) = wrapping {
                self.doc.blocks[index].remove(0..offset);
                self.set_cursor(Pos::new(index, 0));
                self.wrap_rule(index, kind, start);
                return;
            }
            if is_quote_prefix(&before) {
                self.doc.blocks[index].remove(0..offset);
                self.set_cursor(Pos::new(index, 0));
                self.wrap_in_quote(index..=index);
                return;
            }
            if matches!(before.as_str(), "---" | "—-" | "___ " | "*** ") {
                self.doc.blocks[index].remove(0..offset);
                let path = self.doc.blocks[index].path.clone();
                self.doc.blocks.insert(index, Block::new(BlockKind::Rule, path));
                self.set_cursor(Pos::new(index + 1, 0));
                return;
            }
        }
        for (delimiter, mark) in [
            ("**", Marks::BOLD),
            ("__", Marks::BOLD),
            ("~~", Marks::STRIKE),
            ("*", Marks::ITALIC),
            ("_", Marks::ITALIC),
        ] {
            if let Some(inner) = mark_rule(&before, delimiter) {
                let close = offset - delimiter.len();
                let open = close - inner.len - delimiter.len();
                let block = &mut self.doc.blocks[index];
                block.remove(close..offset);
                block.remove(open..open + delimiter.len());
                block.set_mark(open..open + inner.len, mark, true);
                let cursor = open + inner.len;
                self.set_cursor(Pos::new(index, cursor));
                self.stored_marks = Some(self.doc.blocks[index].marks_at(cursor).with(mark, false));
                return;
            }
        }
    }

    /// `- ` or `1. ` at the start of a paragraph: a list, joining one right before it
    /// (a numbered one only when it continues the count).
    fn wrap_rule(&mut self, index: usize, kind: ContainerKind, start: u64) {
        let depth = self.doc.blocks[index].path.len();
        let previous = index.checked_sub(1).map(|i| &self.doc.blocks[i]);
        let path = &self.doc.blocks[index].path;
        let joinable = previous
            .filter(|p| shared_depth(&p.path, path) == depth)
            .and_then(|p| p.path.get(depth))
            .filter(|c| c.kind == kind)
            .cloned();
        let joins = joinable.as_ref().is_some_and(|list| {
            kind == ContainerKind::BulletList || self.item_count(index - 1, depth) as u64 + list.start() == start
        });
        if joins {
            self.wrap_in_list(index..=index, kind, start);
        } else {
            // Not joining: a list of its own even when one of the same kind is right before.
            let list = self.doc.container(kind, new_list_attrs(kind, start));
            let item = self.doc.container(ContainerKind::Item, None);
            self.doc.blocks[index].path.splice(depth..depth, [list, item]);
        }
    }

    /// Items in the list at `depth` that block `index` is in.
    pub fn item_count(&self, index: usize, depth: usize) -> usize {
        let run = self.doc.run_of(index, depth);
        let mut count = 0;
        let mut previous: Option<&Container> = None;
        for block in &self.doc.blocks[run] {
            let item = &block.path[depth + 1];
            if previous.is_none_or(|p| !p.same(item)) {
                count += 1;
            }
            previous = Some(item);
        }
        count
    }

    // Review highlights

    /// Shows a review's issues; `ranges` come from `DraftText::range`.
    pub fn set_highlights(&mut self, issues: Vec<(String, IssueType, Pos, Pos)>) {
        let doc = &self.doc;
        self.highlights = issues
            .into_iter()
            .map(|(id, kind, from, to)| Highlight {
                id,
                kind,
                start: to_linear(doc, from),
                end: to_linear(doc, to),
                quote: text_between(doc, from, to),
            })
            .collect();
        self.active = None;
    }

    pub fn draft_text(&self) -> DraftText {
        DraftText::new(&self.doc)
    }

    pub fn remove_highlight(&mut self, id: &str) {
        self.highlights.retain(|h| h.id != id);
        if self.active.as_deref() == Some(id) {
            self.active = None;
        }
    }

    pub fn highlight_range(&self, id: &str) -> Option<(Pos, Pos)> {
        let h = self.highlights.iter().find(|h| h.id == id)?;
        Some((from_linear(&self.doc, h.start), from_linear(&self.doc, h.end)))
    }

    /// The issue under a click (ProseMirror finds decorations touching the position).
    pub fn highlight_at(&self, pos: Pos) -> Option<&Highlight> {
        let offset = to_linear(&self.doc, pos);
        self.highlights.iter().find(|h| h.start <= offset && offset <= h.end)
    }

    /// Replaces an issue's text with its suggestion (an empty one removes it).
    pub fn apply_suggestion(&mut self, id: &str, suggestion: &str) -> bool {
        let Some((from, to)) = self.highlight_range(id) else { return false };
        self.edit(EditKind::Other, |this| {
            let marks = this.doc.blocks[from.block].marks_at(from.offset);
            this.delete_range(from, to);
            this.stored_marks = Some(marks);
            this.insert(suggestion);
        })
    }

    /// Inserts `text` in plain style `back` bytes before the end of an
    /// issue's text, leaving that text and its formatting as they are (a
    /// citation after a claim), and clears the issue.
    pub fn insert_after_highlight(&mut self, id: &str, back: usize, text: &str) -> bool {
        let Some((_, to)) = self.highlight_range(id) else { return false };
        let offset = to.offset.saturating_sub(back);
        let block = &self.doc.blocks[to.block];
        if !block.kind.is_text() || !block.text.is_char_boundary(offset) {
            return false;
        }
        let id = id.to_owned();
        self.edit(EditKind::Other, |this| {
            this.remove_highlight(&id);
            this.set_cursor(Pos { block: to.block, offset });
            this.stored_marks = Some(Marks::NONE);
            this.insert(text);
        })
    }

    pub fn insert_citation_for_highlight(&mut self, id: &str, number: i64) -> bool {
        let Some((from, to)) = self.highlight_range(id) else { return false };
        let block = &self.doc.blocks[to.block];
        if !block.kind.is_text() {
            return false;
        }
        let start = if from.block == to.block { from.offset } else { 0 };
        let offset = crate::citations::sentence_citation_offset(&block.text, start, to.offset, false);
        let mark = crate::citations::draft_citation_mark(&block.text[..offset], number);
        let id = id.to_owned();
        self.edit(EditKind::Other, |this| {
            this.remove_highlight(&id);
            this.set_cursor(Pos { block: to.block, offset });
            this.stored_marks = Some(Marks::NONE);
            this.insert(&mark);
        })
    }

    /// Replaces the highlights `replace` picks with `issues`, keeping the rest:
    /// a source check and a review each update only their own findings.
    pub fn merge_highlights(
        &mut self,
        replace: impl Fn(&Highlight) -> bool,
        issues: Vec<(String, IssueType, Pos, Pos)>,
    ) {
        let mut kept: Vec<Highlight> = self.highlights.drain(..).filter(|h| !replace(h)).collect();
        self.set_highlights(issues);
        kept.append(&mut self.highlights);
        kept.sort_by_key(|h| (h.start, h.end));
        self.highlights = kept;
    }

    // The IME sees the draft as linear text in UTF-16 units.

    pub fn utf16_len(&self) -> usize {
        self.doc.blocks.iter().map(|b| b.text.encode_utf16().count() + 1).sum::<usize>() - 1
    }

    pub fn pos_to_utf16(&self, pos: Pos) -> usize {
        let before: usize = self.doc.blocks[..pos.block].iter().map(|b| b.text.encode_utf16().count() + 1).sum();
        before + self.doc.blocks[pos.block].text[..pos.offset].encode_utf16().count()
    }

    pub fn utf16_to_pos(&self, mut units: usize) -> Pos {
        for (index, block) in self.doc.blocks.iter().enumerate() {
            let length = block.text.encode_utf16().count();
            if units <= length {
                let mut offset = 0;
                for ch in block.text.chars() {
                    if units < ch.len_utf16() {
                        break;
                    }
                    units -= ch.len_utf16();
                    offset += ch.len_utf8();
                }
                return Pos::new(index, offset);
            }
            units -= length + 1;
        }
        self.doc_end()
    }

    pub fn utf16_text(&self, range: std::ops::Range<usize>) -> String {
        let text: Vec<u16> = linear_text(&self.doc).encode_utf16().collect();
        let range = range.start.min(text.len())..range.end.min(text.len());
        String::from_utf16_lossy(&text[range])
    }
}

/// An ordered list's attributes as Tiptap writes them; bullet lists have none.
fn new_list_attrs(kind: ContainerKind, start: u64) -> Option<serde_json::Value> {
    (kind == ContainerKind::OrderedList).then(|| json!({ "start": start, "type": null }))
}

/// How many leading containers all the blocks share.
fn common_depth(blocks: &[Block]) -> usize {
    let first = &blocks[0].path;
    blocks.iter().map(|b| shared_depth(&b.path, first)).min().unwrap_or(0)
}

fn heading_prefix(before: &str) -> Option<u8> {
    let hashes = before.strip_suffix(' ')?;
    (!hashes.is_empty() && hashes.len() <= 3 && hashes.chars().all(|c| c == '#')).then_some(hashes.len() as u8)
}

fn is_bullet_prefix(before: &str) -> bool {
    matches!(before.trim_start().strip_suffix(' '), Some("-" | "+" | "*"))
}

fn ordered_prefix(before: &str) -> Option<u64> {
    let digits = before.strip_suffix(". ")?;
    (!digits.is_empty() && digits.chars().all(|c| c.is_ascii_digit())).then(|| digits.parse().ok()).flatten()
}

fn is_quote_prefix(before: &str) -> bool {
    before.trim_start().strip_suffix(' ') == Some(">")
}

struct Inner {
    len: usize,
}

/// `**bold**`, `*italic*`, `~~strike~~` and the underscore forms, as Tiptap's
/// `markInputRule` regexes match them: the opening delimiter starts the block
/// or follows whitespace, and the text between holds no delimiter character
/// and isn't only whitespace.
fn mark_rule(before: &str, delimiter: &str) -> Option<Inner> {
    let excluded = delimiter.chars().next()?;
    let rest = before.strip_suffix(delimiter)?;
    let inner_start = rest.rfind(excluded).map_or(0, |i| i + excluded.len_utf8());
    let inner = &rest[inner_start..];
    if inner.is_empty() || inner.chars().all(|c| c.is_whitespace() && c != '\n') {
        return None;
    }
    let opening = rest[..inner_start].strip_suffix(delimiter)?;
    let boundary = opening.chars().next_back().is_none_or(|c| c.is_whitespace() && c != '\n');
    boundary.then_some(Inner { len: inner.len() })
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum CharClass {
    Space,
    Word,
    Other,
}

fn char_class(ch: char) -> CharClass {
    if ch.is_whitespace() {
        CharClass::Space
    } else if ch.is_alphanumeric() || ch == '_' || ch == '\'' || ch == '’' {
        CharClass::Word
    } else {
        CharClass::Other
    }
}

pub fn previous_boundary(text: &str, offset: usize) -> usize {
    text[..offset].chars().next_back().map_or(0, |ch| offset - ch.len_utf8())
}

pub fn next_boundary(text: &str, offset: usize) -> usize {
    text[offset..].chars().next().map_or(text.len(), |ch| offset + ch.len_utf8())
}

/// Ctrl-Left: back over spaces, then over one run of the same kind.
fn word_start(text: &str, offset: usize) -> usize {
    let mut chars = text[..offset].char_indices().rev().peekable();
    while chars.peek().is_some_and(|(_, ch)| char_class(*ch) == CharClass::Space) {
        chars.next();
    }
    let Some(&(_, ch)) = chars.peek() else { return 0 };
    let class = char_class(ch);
    let mut start = offset;
    for (index, ch) in chars {
        if char_class(ch) != class {
            break;
        }
        start = index;
    }
    start.min(offset)
}

/// Ctrl-Right: over spaces, then to the end of the run after them.
fn word_end(text: &str, offset: usize) -> usize {
    let mut chars = text[offset..].char_indices().peekable();
    while chars.peek().is_some_and(|(_, ch)| char_class(*ch) == CharClass::Space) {
        chars.next();
    }
    let Some(&(_, ch)) = chars.peek() else { return text.len() };
    let class = char_class(ch);
    let mut end = text.len();
    for (index, ch) in chars {
        if char_class(ch) != class {
            end = offset + index;
            break;
        }
    }
    end
}
