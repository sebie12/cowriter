//! The draft as a flat list of blocks. A block is a paragraph, a heading, a
//! horizontal rule or a node this editor doesn't know (kept as JSON). Its
//! `path` names the containers it sits in, outermost first: blockquotes,
//! lists and list items. Consecutive blocks with the same container (same
//! kind and id at the same depth) share it, so the ProseMirror tree is
//! rebuilt from runs (see `json.rs`). Ids only need to tell neighbours apart.
//!
//! Text offsets are UTF-8 byte offsets into a block's `text`; a hard break is
//! a `'\n'` in the text.

use serde_json::Value;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub struct Marks(u8);

impl Marks {
    pub const NONE: Marks = Marks(0);
    pub const BOLD: Marks = Marks(1);
    pub const ITALIC: Marks = Marks(2);
    pub const STRIKE: Marks = Marks(4);

    pub fn contains(self, other: Marks) -> bool {
        self.0 & other.0 == other.0
    }

    pub fn with(self, other: Marks, on: bool) -> Marks {
        if on { Marks(self.0 | other.0) } else { Marks(self.0 & !other.0) }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Span {
    pub len: usize,
    pub marks: Marks,
}

#[derive(Clone, Debug, PartialEq)]
pub enum BlockKind {
    Paragraph,
    Heading(u8),
    Rule,
    /// A node this editor doesn't edit, kept as it was loaded.
    Opaque(Value),
}

impl BlockKind {
    pub fn is_text(&self) -> bool {
        matches!(self, Self::Paragraph | Self::Heading(_))
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ContainerKind {
    Blockquote,
    BulletList,
    OrderedList,
    Item,
}

impl ContainerKind {
    pub fn is_list(self) -> bool {
        matches!(self, Self::BulletList | Self::OrderedList)
    }
}

#[derive(Clone, Debug, PartialEq)]
pub struct Container {
    pub kind: ContainerKind,
    pub id: u32,
    /// The node's attributes (an ordered list's `start`), as loaded or set.
    pub attrs: Option<Value>,
}

impl Container {
    pub fn same(&self, other: &Container) -> bool {
        self.kind == other.kind && self.id == other.id
    }

    /// Where an ordered list starts counting.
    pub fn start(&self) -> u64 {
        self.attrs.as_ref().and_then(|attrs| attrs.get("start")).and_then(Value::as_u64).unwrap_or(1)
    }
}

/// How many leading containers two paths share.
pub fn shared_depth(a: &[Container], b: &[Container]) -> usize {
    a.iter().zip(b).take_while(|(a, b)| a.same(b)).count()
}

#[derive(Clone, Debug, PartialEq)]
pub struct Block {
    pub kind: BlockKind,
    pub path: Vec<Container>,
    pub text: String,
    /// Formatting runs covering `text` exactly; none are empty and neighbours differ.
    pub spans: Vec<Span>,
}

impl Block {
    pub fn new(kind: BlockKind, path: Vec<Container>) -> Self {
        Self { kind, path, text: String::new(), spans: Vec::new() }
    }

    pub fn paragraph(path: Vec<Container>) -> Self {
        Self::new(BlockKind::Paragraph, path)
    }

    pub fn with_text(mut self, text: &str, marks: Marks) -> Self {
        self.insert(self.text.len(), text, marks);
        self
    }

    pub fn len(&self) -> usize {
        self.text.len()
    }

    pub fn is_empty(&self) -> bool {
        self.text.is_empty()
    }

    /// The marks text typed at `offset` takes: those of the character before
    /// it, or at the start of the block, of the one after.
    pub fn marks_at(&self, offset: usize) -> Marks {
        let mut start = 0;
        let mut found = None;
        for span in &self.spans {
            let end = start + span.len;
            if offset > start && offset <= end {
                return span.marks;
            }
            if offset == 0 && found.is_none() {
                found = Some(span.marks);
            }
            start = end;
        }
        found.unwrap_or_default()
    }

    /// The formatting runs as `(byte range, marks)`.
    pub fn runs(&self) -> impl Iterator<Item = (std::ops::Range<usize>, Marks)> + '_ {
        let mut start = 0;
        self.spans.iter().map(move |span| {
            let range = start..start + span.len;
            start = range.end;
            (range, span.marks)
        })
    }

    /// Makes a span boundary at `offset`, returning the index of the span that starts there.
    fn split_span_at(&mut self, offset: usize) -> usize {
        let mut start = 0;
        for index in 0..self.spans.len() {
            let span = self.spans[index];
            if offset == start {
                return index;
            }
            if offset < start + span.len {
                let head = offset - start;
                self.spans[index].len = head;
                self.spans.insert(index + 1, Span { len: span.len - head, marks: span.marks });
                return index + 1;
            }
            start += span.len;
        }
        self.spans.len()
    }

    fn normalize(&mut self) {
        let mut spans: Vec<Span> = Vec::with_capacity(self.spans.len());
        for span in self.spans.drain(..) {
            if span.len == 0 {
                continue;
            }
            match spans.last_mut() {
                Some(last) if last.marks == span.marks => last.len += span.len,
                _ => spans.push(span),
            }
        }
        self.spans = spans;
    }

    pub fn insert(&mut self, offset: usize, text: &str, marks: Marks) {
        if text.is_empty() {
            return;
        }
        let index = self.split_span_at(offset);
        self.spans.insert(index, Span { len: text.len(), marks });
        self.text.insert_str(offset, text);
        self.normalize();
    }

    pub fn remove(&mut self, range: std::ops::Range<usize>) {
        if range.is_empty() {
            return;
        }
        let first = self.split_span_at(range.start);
        let last = self.split_span_at(range.end);
        self.spans.drain(first..last);
        self.text.replace_range(range, "");
        self.normalize();
    }

    /// Whether every character in `range` has `mark` (an empty range: whether typing there would).
    pub fn has_mark(&self, range: std::ops::Range<usize>, mark: Marks) -> bool {
        if range.is_empty() {
            return self.marks_at(range.start).contains(mark);
        }
        self.runs()
            .filter(|(run, _)| run.start < range.end && run.end > range.start)
            .all(|(_, marks)| marks.contains(mark))
    }

    pub fn set_mark(&mut self, range: std::ops::Range<usize>, mark: Marks, on: bool) {
        if range.is_empty() {
            return;
        }
        let first = self.split_span_at(range.start);
        let last = self.split_span_at(range.end);
        for span in &mut self.spans[first..last] {
            span.marks = span.marks.with(mark, on);
        }
        self.normalize();
    }

    /// Cuts the block at `offset`, returning the text and runs after it.
    pub fn split_off(&mut self, offset: usize) -> (String, Vec<Span>) {
        let index = self.split_span_at(offset);
        let spans = self.spans.split_off(index);
        let text = self.text.split_off(offset);
        (text, spans)
    }

    pub fn append(&mut self, text: &str, spans: &[Span]) {
        self.text.push_str(text);
        self.spans.extend_from_slice(spans);
        self.normalize();
    }

    /// The marked runs from `range`, for copying formatting along with text.
    pub fn slice(&self, range: std::ops::Range<usize>) -> (String, Vec<Span>) {
        let spans = self
            .runs()
            .filter_map(|(run, marks)| {
                let start = run.start.max(range.start);
                let end = run.end.min(range.end);
                (start < end).then_some(Span { len: end - start, marks })
            })
            .collect();
        (self.text[range].to_owned(), spans)
    }
}

#[derive(Clone, Debug, PartialEq)]
pub struct Doc {
    pub blocks: Vec<Block>,
    next_id: u32,
}

impl Default for Doc {
    fn default() -> Self {
        Self { blocks: vec![Block::paragraph(Vec::new())], next_id: 1 }
    }
}

impl Doc {
    pub fn from_blocks(blocks: Vec<Block>) -> Self {
        let next_id = blocks.iter().flat_map(|block| &block.path).map(|c| c.id + 1).max().unwrap_or(1);
        let mut doc = Self { blocks, next_id };
        doc.normalize();
        doc
    }

    pub fn container(&mut self, kind: ContainerKind, attrs: Option<Value>) -> Container {
        let id = self.next_id;
        self.next_id += 1;
        Container { kind, id, attrs }
    }

    /// Whether the draft holds no text at all (only empty paragraphs and nothing else).
    pub fn is_blank(&self) -> bool {
        self.blocks.len() == 1 && self.blocks[0].kind == BlockKind::Paragraph && self.blocks[0].is_empty()
    }

    /// Indexes of the blocks in the run of the container at `depth` of block `index`.
    pub fn run_of(&self, index: usize, depth: usize) -> std::ops::Range<usize> {
        let container = &self.blocks[index].path[..=depth];
        let inside = |block: &Block| shared_depth(&block.path, container) == depth + 1;
        let mut start = index;
        while start > 0 && inside(&self.blocks[start - 1]) {
            start -= 1;
        }
        let mut end = index + 1;
        while end < self.blocks.len() && inside(&self.blocks[end]) {
            end += 1;
        }
        start..end
    }

    /// Restores the rules ProseMirror's schema and Tiptap enforce: every list
    /// item starts with a paragraph, and the draft ends with a top-level
    /// paragraph (Tiptap's trailing node).
    pub fn normalize(&mut self) {
        for block in &mut self.blocks {
            block.normalize();
            if !block.kind.is_text() {
                block.text.clear();
                block.spans.clear();
            }
        }
        let mut index = 0;
        while index < self.blocks.len() {
            let Some(depth) = self.first_bad_item(index) else {
                index += 1;
                continue;
            };
            let path = self.blocks[index].path.clone();
            let previous = index.checked_sub(1).map(|i| &self.blocks[i]);
            let previous_item = previous.filter(|p| shared_depth(&p.path, &path) == depth && p.path.len() > depth);
            match previous_item.map(|p| p.path[depth].clone()) {
                // The list's previous item takes these blocks in (as Tiptap does when items join).
                Some(item) if item.kind == ContainerKind::Item => {
                    let run = self.run_of(index, depth);
                    for block in &mut self.blocks[run] {
                        block.path[depth] = item.clone();
                    }
                }
                _ => {
                    let item = &path[..=depth];
                    if path.len() == depth + 1 && matches!(self.blocks[index].kind, BlockKind::Heading(_)) {
                        self.blocks[index].kind = BlockKind::Paragraph;
                    } else {
                        self.blocks.insert(index, Block::paragraph(item.to_vec()));
                    }
                }
            }
        }
        let ends_well = self.blocks.last().is_some_and(|b| b.path.is_empty() && b.kind == BlockKind::Paragraph);
        if !ends_well {
            self.blocks.push(Block::paragraph(Vec::new()));
        }
    }

    /// The depth of a list item that block `index` starts without being its leading paragraph.
    fn first_bad_item(&self, index: usize) -> Option<usize> {
        let block = &self.blocks[index];
        let shared = index.checked_sub(1).map_or(0, |i| shared_depth(&self.blocks[i].path, &block.path));
        (shared..block.path.len()).find(|&depth| {
            block.path[depth].kind == ContainerKind::Item
                && !(block.path.len() == depth + 1 && block.kind == BlockKind::Paragraph)
        })
    }
}
