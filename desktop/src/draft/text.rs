//! Positions in the draft and the plain text made from it.
//!
//! A `Pos` is a block index and a byte offset into that block's text. The
//! linear offset numbers the same places across the whole draft, counting
//! one between blocks, so an edit is a single replaced range of it.
//! Highlights are kept in linear offsets and moved through each edit like
//! ProseMirror maps decorations (`Change::map`).

use super::model::Doc;

/// Separator placed between text blocks in the plain text sent for review (`BLOCK_SEPARATOR`).
pub const BLOCK_SEPARATOR: &str = "\n\n";

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub struct Pos {
    pub block: usize,
    pub offset: usize,
}

impl Pos {
    pub fn new(block: usize, offset: usize) -> Self {
        Self { block, offset }
    }
}

pub fn to_linear(doc: &Doc, pos: Pos) -> usize {
    doc.blocks[..pos.block].iter().map(|block| block.len() + 1).sum::<usize>() + pos.offset
}

pub fn from_linear(doc: &Doc, mut offset: usize) -> Pos {
    for (index, block) in doc.blocks.iter().enumerate() {
        if offset <= block.len() {
            return Pos::new(index, offset);
        }
        offset -= block.len() + 1;
    }
    let last = doc.blocks.len() - 1;
    Pos::new(last, doc.blocks[last].len())
}

/// The draft's blocks joined by `'\n'`: what linear offsets count.
pub fn linear_text(doc: &Doc) -> String {
    let mut text = String::new();
    for (index, block) in doc.blocks.iter().enumerate() {
        if index > 0 {
            text.push('\n');
        }
        text.push_str(&block.text);
    }
    text
}

/// The text between two positions as ProseMirror's `textBetween` gives it:
/// text blocks joined by `BLOCK_SEPARATOR`, hard breaks as `'\n'`.
pub fn text_between(doc: &Doc, from: Pos, to: Pos) -> String {
    let mut text = String::new();
    let mut first = true;
    for (index, block) in doc.blocks.iter().enumerate().take(to.block + 1).skip(from.block) {
        if !block.kind.is_text() {
            continue;
        }
        if !first {
            text.push_str(BLOCK_SEPARATOR);
        }
        first = false;
        let start = if index == from.block { from.offset.min(block.len()) } else { 0 };
        let end = if index == to.block { to.offset.min(block.len()) } else { block.len() };
        text.push_str(&block.text[start..end.max(start)]);
    }
    text
}

/// What a review is asked about: the draft as plain text, and for every
/// UTF-16 unit of it (the offsets the backend answers in), where it is.
#[derive(Clone, Debug, Default)]
pub struct DraftText {
    pub text: String,
    starts: Vec<Pos>,
    ends: Vec<Pos>,
}

impl DraftText {
    pub fn new(doc: &Doc) -> Self {
        let mut draft = Self::default();
        let mut first = true;
        for (index, block) in doc.blocks.iter().enumerate() {
            if !block.kind.is_text() {
                continue;
            }
            if !first {
                // Separator characters sit at the start of the following block.
                draft.text.push_str(BLOCK_SEPARATOR);
                for _ in 0..BLOCK_SEPARATOR.len() {
                    draft.starts.push(Pos::new(index, 0));
                    draft.ends.push(Pos::new(index, 0));
                }
            }
            first = false;
            for (offset, ch) in block.text.char_indices() {
                for _ in 0..ch.len_utf16() {
                    draft.starts.push(Pos::new(index, offset));
                    draft.ends.push(Pos::new(index, offset + ch.len_utf8()));
                }
            }
            draft.text.push_str(&block.text);
        }
        draft
    }

    /// The draft range of the review's UTF-16 offsets `start..end` (`rangeForOffsets`).
    pub fn range(&self, start: usize, end: usize) -> Option<(Pos, Pos)> {
        if end > self.starts.len() || end <= start {
            return None;
        }
        let (from, to) = (self.starts[start], self.ends[end - 1]);
        (from < to).then_some((from, to))
    }

    pub fn from_range(doc: &Doc, from: Pos, to: Pos) -> Self {
        let (start, end) = if from <= to { (from, to) } else { (to, from) };
        let mut draft = Self::default();
        let mut first = true;
        for (index, block) in doc.blocks.iter().enumerate().take(end.block + 1).skip(start.block) {
            if !block.kind.is_text() {
                continue;
            }
            let b_start = if index == start.block { start.offset.min(block.len()) } else { 0 };
            let b_end = if index == end.block { end.offset.min(block.len()) } else { block.len() };
            if b_start >= b_end {
                continue;
            }
            if !first {
                draft.text.push_str(BLOCK_SEPARATOR);
                for _ in 0..BLOCK_SEPARATOR.len() {
                    draft.starts.push(Pos::new(index, b_start));
                    draft.ends.push(Pos::new(index, b_start));
                }
            }
            first = false;
            for (rel, ch) in block.text[b_start..b_end].char_indices() {
                let abs = b_start + rel;
                for _ in 0..ch.len_utf16() {
                    draft.starts.push(Pos::new(index, abs));
                    draft.ends.push(Pos::new(index, abs + ch.len_utf8()));
                }
            }
            draft.text.push_str(&block.text[b_start..b_end]);
        }
        draft
    }
}

/// Words in the draft, counted like the web app (whitespace-separated runs).
pub fn word_count(doc: &Doc) -> usize {
    doc.blocks.iter().filter(|b| b.kind.is_text()).map(|b| b.text.split_whitespace().count()).sum()
}

/// One edit as a replaced range of linear offsets: `start..old_end` became `start..new_end`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Change {
    pub start: usize,
    pub old_end: usize,
    pub new_end: usize,
}

impl Change {
    /// The change between two linear texts, assuming it starts no later than
    /// `hint` (where the edit happened), so repeated letters land on the right side.
    pub fn between(old: &str, new: &str, hint: usize) -> Option<Change> {
        if old == new {
            return None;
        }
        let (old_b, new_b) = (old.as_bytes(), new.as_bytes());
        let mut prefix = old_b.iter().zip(new_b).take_while(|(a, b)| a == b).count().min(hint);
        while !old.is_char_boundary(prefix) || !new.is_char_boundary(prefix) {
            prefix -= 1;
        }
        let limit = old_b.len().min(new_b.len()) - prefix;
        let mut suffix = old_b.iter().rev().zip(new_b.iter().rev()).take_while(|(a, b)| a == b).count().min(limit);
        while !old.is_char_boundary(old_b.len() - suffix) || !new.is_char_boundary(new_b.len() - suffix) {
            suffix -= 1;
        }
        Some(Change { start: prefix, old_end: old_b.len() - suffix, new_end: new_b.len() - suffix })
    }

    /// Where `offset` ends up. `assoc` says which side an insertion at `offset`
    /// leaves it on (ProseMirror's `StepMap.map`).
    pub fn map(&self, offset: usize, assoc: i8) -> usize {
        if offset < self.start {
            offset
        } else if offset > self.old_end {
            offset - self.old_end + self.new_end
        } else {
            let side = if self.old_end == self.start {
                assoc
            } else if offset == self.start {
                -1
            } else if offset == self.old_end {
                1
            } else {
                assoc
            };
            if side < 0 { self.start } else { self.new_end }
        }
    }
}
