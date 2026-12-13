//! Loads and saves the draft as the ProseMirror JSON the web app stores
//! (`PUT /api/projects/:id/draft`), so both apps can open the same draft.

use serde_json::{Map, Value, json};

use super::model::{Block, BlockKind, Container, ContainerKind, Doc, Marks, Span};

/// The draft stored on the project, or an empty one.
pub fn load(value: Option<&Value>) -> Doc {
    let mut loader = Loader { blocks: Vec::new(), next_id: 1, path: Vec::new() };
    if let Some(content) = value.and_then(|v| v.get("content")).and_then(Value::as_array) {
        loader.nodes(content);
    }
    if loader.blocks.is_empty() {
        return Doc::default();
    }
    Doc::from_blocks(loader.blocks)
}

struct Loader {
    blocks: Vec<Block>,
    next_id: u32,
    path: Vec<Container>,
}

impl Loader {
    fn container(&mut self, kind: ContainerKind, attrs: Option<&Value>) -> Container {
        self.next_id += 1;
        Container { kind, id: self.next_id, attrs: attrs.cloned() }
    }

    fn nodes(&mut self, nodes: &[Value]) {
        for node in nodes {
            self.node(node);
        }
    }

    fn node(&mut self, node: &Value) {
        let content = node.get("content").and_then(Value::as_array).map(Vec::as_slice).unwrap_or_default();
        match node.get("type").and_then(Value::as_str) {
            Some("paragraph") => self.textblock(BlockKind::Paragraph, content),
            Some("heading") => {
                let level = node.pointer("/attrs/level").and_then(Value::as_u64).unwrap_or(1).clamp(1, 3);
                self.textblock(BlockKind::Heading(level as u8), content);
            }
            Some("horizontalRule") => self.blocks.push(Block::new(BlockKind::Rule, self.path.clone())),
            Some("blockquote") => {
                let quote = self.container(ContainerKind::Blockquote, None);
                self.inside(quote, |this| this.nodes(content));
            }
            Some(kind @ ("bulletList" | "orderedList")) => {
                let kind = if kind == "bulletList" { ContainerKind::BulletList } else { ContainerKind::OrderedList };
                let list = self.container(kind, node.get("attrs"));
                self.inside(list, |this| {
                    for item in content {
                        let container = this.container(ContainerKind::Item, None);
                        let children = item.get("content").and_then(Value::as_array).map(Vec::as_slice);
                        this.inside(container, |this| this.nodes(children.unwrap_or_default()));
                    }
                });
            }
            _ => self.blocks.push(Block::new(BlockKind::Opaque(node.clone()), self.path.clone())),
        }
    }

    fn inside(&mut self, container: Container, load: impl FnOnce(&mut Self)) {
        self.path.push(container);
        load(self);
        self.path.pop();
    }

    fn textblock(&mut self, kind: BlockKind, content: &[Value]) {
        let mut block = Block::new(kind, self.path.clone());
        for inline in content {
            let marks = marks_of(inline);
            match inline.get("type").and_then(Value::as_str) {
                Some("text") => {
                    // ProseMirror text never holds newlines; one here is kept as a hard break.
                    let text = inline.get("text").and_then(Value::as_str).unwrap_or_default();
                    block.insert(block.len(), text, marks);
                }
                Some("hardBreak") => block.insert(block.len(), "\n", marks),
                _ => {}
            }
        }
        self.blocks.push(block);
    }
}

fn marks_of(inline: &Value) -> Marks {
    let mut marks = Marks::NONE;
    for mark in inline.get("marks").and_then(Value::as_array).into_iter().flatten() {
        marks = match mark.get("type").and_then(Value::as_str) {
            Some("bold") => marks.with(Marks::BOLD, true),
            Some("italic") => marks.with(Marks::ITALIC, true),
            Some("strike") => marks.with(Marks::STRIKE, true),
            _ => marks,
        };
    }
    marks
}

/// The draft as ProseMirror JSON.
pub fn save(doc: &Doc) -> Value {
    json!({ "type": "doc", "content": build(&doc.blocks, 0) })
}

fn build(blocks: &[Block], depth: usize) -> Vec<Value> {
    let mut nodes = Vec::new();
    let mut index = 0;
    while index < blocks.len() {
        let block = &blocks[index];
        let Some(container) = block.path.get(depth) else {
            nodes.push(block_json(block));
            index += 1;
            continue;
        };
        let mut end = index + 1;
        while end < blocks.len() && blocks[end].path.get(depth).is_some_and(|c| c.same(container)) {
            end += 1;
        }
        let content = build(&blocks[index..end], depth + 1);
        nodes.push(container_json(container, content));
        index = end;
    }
    nodes
}

fn container_json(container: &Container, content: Vec<Value>) -> Value {
    let kind = match container.kind {
        ContainerKind::Blockquote => "blockquote",
        ContainerKind::BulletList => "bulletList",
        ContainerKind::OrderedList => "orderedList",
        ContainerKind::Item => "listItem",
    };
    let mut node = Map::new();
    node.insert("type".into(), kind.into());
    if let Some(attrs) = &container.attrs {
        node.insert("attrs".into(), attrs.clone());
    }
    node.insert("content".into(), content.into());
    node.into()
}

fn block_json(block: &Block) -> Value {
    let kind = match &block.kind {
        BlockKind::Opaque(value) => return value.clone(),
        BlockKind::Rule => return json!({ "type": "horizontalRule" }),
        BlockKind::Paragraph => json!({ "type": "paragraph" }),
        BlockKind::Heading(level) => json!({ "type": "heading", "attrs": { "level": level } }),
    };
    let mut node = kind;
    let content = inline_json(&block.text, &block.spans);
    if !content.is_empty() {
        node["content"] = content.into();
    }
    node
}

fn inline_json(text: &str, spans: &[Span]) -> Vec<Value> {
    let mut nodes = Vec::new();
    let mut start = 0;
    for span in spans {
        let marks = marks_json(span.marks);
        for (index, piece) in text[start..start + span.len].split('\n').enumerate() {
            if index > 0 {
                nodes.push(with_marks(json!({ "type": "hardBreak" }), &marks));
            }
            if !piece.is_empty() {
                nodes.push(with_marks(json!({ "type": "text", "text": piece }), &marks));
            }
        }
        start += span.len;
    }
    nodes
}

fn marks_json(marks: Marks) -> Vec<Value> {
    [(Marks::BOLD, "bold"), (Marks::ITALIC, "italic"), (Marks::STRIKE, "strike")]
        .into_iter()
        .filter(|(mark, _)| marks.contains(*mark))
        .map(|(_, name)| json!({ "type": name }))
        .collect()
}

fn with_marks(mut node: Value, marks: &[Value]) -> Value {
    if !marks.is_empty() {
        node["marks"] = marks.to_vec().into();
    }
    node
}
