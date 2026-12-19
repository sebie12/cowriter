use serde_json::{Value, json};

use super::editor::EditorState;
use super::json::{load, save};
use super::model::{BlockKind, ContainerKind, Marks};
use super::text::{DraftText, Pos, word_count};
use crate::api::IssueType;

fn p(text: &str) -> Value {
    json!({ "type": "paragraph", "content": [{ "type": "text", "text": text }] })
}

fn doc(content: Vec<Value>) -> Value {
    json!({ "type": "doc", "content": content })
}

fn editor(content: Vec<Value>) -> EditorState {
    EditorState::new(load(Some(&doc(content))))
}

fn texts(state: &EditorState) -> Vec<String> {
    state.doc.blocks.iter().map(|b| b.text.clone()).collect()
}

/// The containers of each block, as kinds.
fn shapes(state: &EditorState) -> Vec<Vec<ContainerKind>> {
    state.doc.blocks.iter().map(|b| b.path.iter().map(|c| c.kind).collect()).collect()
}

fn type_str(state: &mut EditorState, text: &str) {
    for ch in text.chars() {
        state.type_text(&ch.to_string());
    }
}

/// A draft as Tiptap saves it, with every node and mark the web app uses.
fn web_draft() -> Value {
    doc(vec![
        json!({ "type": "heading", "attrs": { "level": 2 }, "content": [{ "type": "text", "text": "Título" }] }),
        json!({ "type": "paragraph", "content": [
            { "type": "text", "text": "Plain " },
            { "type": "text", "marks": [{ "type": "bold" }], "text": "bold" },
            { "type": "text", "marks": [{ "type": "bold" }, { "type": "italic" }], "text": " both" },
            { "type": "hardBreak" },
            { "type": "text", "marks": [{ "type": "strike" }], "text": "gone" }
        ] }),
        json!({ "type": "bulletList", "content": [
            { "type": "listItem", "content": [p("one"), { "type": "orderedList", "attrs": { "start": 3, "type": null }, "content": [
                { "type": "listItem", "content": [p("nested")] }
            ] }] },
            { "type": "listItem", "content": [p("two")] }
        ] }),
        json!({ "type": "blockquote", "content": [p("quoted"), p("again")] }),
        json!({ "type": "horizontalRule" }),
        json!({ "type": "paragraph" }),
    ])
}

#[test]
fn web_drafts_round_trip() {
    let value = web_draft();
    let loaded = load(Some(&value));
    assert_eq!(save(&loaded), value);
    assert_eq!(loaded.blocks[1].text, "Plain bold both\ngone");
    assert_eq!(loaded.blocks[1].marks_at(8), Marks::BOLD);
}

#[test]
fn unknown_nodes_are_kept_and_a_paragraph_ends_the_draft() {
    let table = json!({ "type": "table", "content": [] });
    let loaded = load(Some(&doc(vec![table.clone()])));
    assert_eq!(loaded.blocks[0].kind, BlockKind::Opaque(table.clone()));
    assert_eq!(save(&loaded), doc(vec![table, json!({ "type": "paragraph" })]));
    assert!(load(None).is_blank());
}

#[test]
fn review_text_matches_the_web_app_and_maps_utf16_offsets() {
    let loaded = load(Some(&web_draft()));
    let draft = DraftText::new(&loaded);
    assert_eq!(draft.text, "Título\n\nPlain bold both\ngone\n\none\n\nnested\n\ntwo\n\nquoted\n\nagain\n\n");
    // "gone" starts after "Título\n\n" (8 units) and "Plain bold both\n" (16).
    assert_eq!(draft.range(24, 28), Some((Pos::new(1, 16), Pos::new(1, 20))));
    // An emoji is two UTF-16 units but one place in the draft.
    let emoji = load(Some(&doc(vec![p("a😀b")])));
    let draft = DraftText::new(&emoji);
    assert_eq!(draft.range(1, 3), Some((Pos::new(0, 1), Pos::new(0, 5))));
    assert_eq!(draft.range(3, 4), Some((Pos::new(0, 5), Pos::new(0, 6))));
    assert_eq!(draft.range(3, 99), None);
    assert_eq!(word_count(&loaded), 10);
}

#[test]
fn typing_uses_marks_and_undo_groups_it() {
    let mut state = editor(vec![p("ab")]);
    state.set_cursor(Pos::new(0, 1));
    state.toggle_mark(Marks::BOLD);
    type_str(&mut state, "XY");
    assert_eq!(texts(&state)[0], "aXYb");
    assert_eq!(state.doc.blocks[0].marks_at(3), Marks::BOLD);
    assert_eq!(state.doc.blocks[0].marks_at(1), Marks::NONE);
    assert!(state.undo());
    assert_eq!(texts(&state)[0], "ab");
    assert!(state.redo());
    assert_eq!(texts(&state)[0], "aXYb");
}

#[test]
fn enter_splits_list_items_and_leaves_the_list_when_empty() {
    let mut state = editor(vec![json!({ "type": "bulletList", "content": [
        { "type": "listItem", "content": [p("onetwo")] }
    ] })]);
    state.set_cursor(Pos::new(0, 3));
    state.enter();
    assert_eq!(texts(&state)[..2], ["one", "two"]);
    let items: Vec<_> = state.doc.blocks[..2].iter().map(|b| b.path[1].id).collect();
    assert_ne!(items[0], items[1], "two items");
    assert_eq!(state.doc.blocks[0].path[0].id, state.doc.blocks[1].path[0].id, "one list");
    state.set_cursor(Pos::new(1, 3));
    state.enter();
    state.enter();
    assert_eq!(texts(&state)[..3], ["one", "two", ""]);
    assert!(state.doc.blocks[2].path.is_empty(), "the empty item left the list");
    assert_eq!(state.head, Pos::new(2, 0));
}

#[test]
fn backspace_lifts_items_and_quotes_then_joins() {
    let mut state = editor(vec![
        p("before"),
        json!({ "type": "bulletList", "content": [{ "type": "listItem", "content": [p("item")] }] }),
    ]);
    state.set_cursor(Pos::new(1, 0));
    state.backspace(false);
    assert!(state.doc.blocks[1].path.is_empty());
    state.backspace(false);
    assert_eq!(texts(&state)[0], "beforeitem");
    assert_eq!(state.head, Pos::new(0, 6));

    let mut state = editor(vec![json!({ "type": "heading", "attrs": { "level": 1 }, "content": [] })]);
    state.backspace(false);
    assert_eq!(state.doc.blocks[0].kind, BlockKind::Paragraph);
}

#[test]
fn tab_nests_an_item_and_shift_tab_brings_it_back() {
    let mut state = editor(vec![json!({ "type": "orderedList", "attrs": { "start": 1, "type": null }, "content": [
        { "type": "listItem", "content": [p("one")] },
        { "type": "listItem", "content": [p("two")] },
        { "type": "listItem", "content": [p("three")] }
    ] })]);
    state.set_cursor(Pos::new(0, 0));
    assert!(!state.sink(), "the first item has nothing to nest under");
    state.set_cursor(Pos::new(1, 0));
    assert!(state.sink());
    use ContainerKind::{Item, OrderedList as Ol};
    assert_eq!(shapes(&state)[..3], [vec![Ol, Item], vec![Ol, Item, Ol, Item], vec![Ol, Item]]);
    assert_eq!(state.doc.blocks[0].path[1].id, state.doc.blocks[1].path[1].id, "inside the first item");
    state.set_cursor(Pos::new(2, 0));
    assert!(state.sink(), "joins the nested list");
    assert_eq!(state.doc.blocks[1].path[2].id, state.doc.blocks[2].path[2].id);
    state.set_cursor(Pos::new(1, 0));
    assert!(state.lift_list_item());
    // "two" is back in the outer list and "three" now nests under it.
    assert_eq!(shapes(&state)[1], vec![Ol, Item]);
    assert_eq!(shapes(&state)[2], vec![Ol, Item, Ol, Item]);
    assert_eq!(state.doc.blocks[1].path[1].id, state.doc.blocks[2].path[1].id);
}

#[test]
fn input_rules_make_headings_lists_quotes_rules_and_marks() {
    let mut state = editor(vec![]);
    type_str(&mut state, "## Title");
    assert_eq!((state.doc.blocks[0].kind.clone(), texts(&state)[0].as_str()), (BlockKind::Heading(2), "Title"));

    let mut state = editor(vec![]);
    type_str(&mut state, "- a");
    state.enter();
    type_str(&mut state, "b");
    let list = vec![ContainerKind::BulletList, ContainerKind::Item];
    assert_eq!(shapes(&state)[..2], [list.clone(), list]);

    let mut state = editor(vec![]);
    type_str(&mut state, "3. c");
    assert_eq!(state.doc.blocks[0].path[0].start(), 3);

    let mut state = editor(vec![]);
    type_str(&mut state, "> q");
    assert_eq!(shapes(&state)[0], vec![ContainerKind::Blockquote]);

    let mut state = editor(vec![]);
    type_str(&mut state, "---");
    assert_eq!(state.doc.blocks[0].kind, BlockKind::Rule);
    assert_eq!(state.head, Pos::new(1, 0));

    let mut state = editor(vec![]);
    type_str(&mut state, "a **bold** and *it* x");
    let block = &state.doc.blocks[0];
    assert_eq!(block.text, "a bold and it x");
    assert_eq!(block.marks_at(3), Marks::BOLD);
    assert_eq!(block.marks_at(12), Marks::ITALIC);
    assert_eq!(block.marks_at(15), Marks::NONE, "typing after a rule is plain");
    type_str(&mut state, " snake_case_");
    assert_eq!(state.doc.blocks[0].marks_at(25), Marks::NONE, "no italics inside a word");
}

#[test]
fn toolbar_commands_toggle() {
    let mut state = editor(vec![p("one"), p("two")]);
    state.set_selection(Pos::new(0, 1), Pos::new(1, 2));
    state.toggle_list(ContainerKind::BulletList);
    assert_eq!(state.doc.blocks[0].path[0].id, state.doc.blocks[1].path[0].id, "one list, two items");
    assert!(state.is_inside(ContainerKind::BulletList));
    state.toggle_list(ContainerKind::OrderedList);
    assert!(state.is_inside(ContainerKind::OrderedList));
    state.toggle_list(ContainerKind::OrderedList);
    assert!(shapes(&state)[..2].iter().all(Vec::is_empty));
    state.toggle_blockquote();
    assert!(state.is_inside(ContainerKind::Blockquote));
    state.toggle_blockquote();
    assert!(!state.is_inside(ContainerKind::Blockquote));
    state.toggle_heading(2);
    assert!(state.is_heading(2));
    state.toggle_mark(Marks::ITALIC);
    assert_eq!(state.active_marks(), Marks::ITALIC);
    state.toggle_mark(Marks::ITALIC);
    assert_eq!(state.active_marks(), Marks::NONE);
}

#[test]
fn deleting_across_blocks_joins_them() {
    let mut state = editor(vec![p("alpha"), json!({ "type": "horizontalRule" }), p("omega")]);
    state.set_selection(Pos::new(0, 2), Pos::new(2, 3));
    state.backspace(false);
    assert_eq!(texts(&state), ["alga"]);
    let mut state = editor(vec![p("alpha"), json!({ "type": "horizontalRule" }), p("omega")]);
    state.set_cursor(Pos::new(2, 0));
    state.backspace(false);
    assert_eq!(texts(&state), ["alpha", "omega"], "backspace after a rule removes it");
}

#[test]
fn highlights_follow_edits_and_go_stale() {
    let mut state = editor(vec![p("The cat sat"), p("on teh mat")]);
    let draft = state.draft_text();
    let cat = draft.range(4, 7).unwrap();
    let teh = draft.range(16, 19).unwrap();
    state.set_highlights(vec![
        ("cat".into(), IssueType::Claim, cat.0, cat.1),
        ("teh".into(), IssueType::Spelling, teh.0, teh.1),
    ]);
    assert_eq!(state.highlights[1].quote, "teh");
    state.set_cursor(Pos::new(0, 0));
    type_str(&mut state, "So ");
    assert_eq!(state.highlight_range("cat"), Some((Pos::new(0, 7), Pos::new(0, 10))));
    assert_eq!(state.highlight_at(Pos::new(1, 4)).map(|h| h.id.as_str()), Some("teh"));
    // Typing inside the word changes its text: the issue is gone.
    state.set_cursor(Pos::new(0, 8));
    type_str(&mut state, "a");
    assert!(state.highlight_range("cat").is_none());
    assert!(state.apply_suggestion("teh", "the"));
    assert_eq!(texts(&state)[1], "on the mat");
    assert!(state.highlights.is_empty());
}

#[test]
fn reading_only_blocks_edits() {
    let mut state = editor(vec![p("fixed")]);
    state.read_only = true;
    assert!(!state.type_text("x"));
    assert!(!state.enter());
    assert_eq!(texts(&state)[0], "fixed");
}

#[test]
fn utf16_positions_for_the_ime() {
    let state = editor(vec![p("é😀"), p("b")]);
    assert_eq!(state.utf16_len(), 5);
    assert_eq!(state.pos_to_utf16(Pos::new(1, 0)), 4);
    assert_eq!(state.utf16_to_pos(3), Pos::new(0, 6));
    assert_eq!(state.utf16_to_pos(4), Pos::new(1, 0));
    assert_eq!(state.utf16_text(1..4), "😀\n");
}

#[test]
fn citation_goes_after_a_claim_keeping_its_formatting() {
    let mut state = editor(vec![json!({"type": "paragraph", "content": [
        {"type": "text", "text": "Rivers "},
        {"type": "text", "text": "carry", "marks": [{"type": "bold"}]},
        {"type": "text", "text": " silt. Next."},
    ]})]);
    let draft = state.draft_text();
    let claim = draft.range(0, 18).unwrap();
    state.set_highlights(vec![("claim".into(), IssueType::Source, claim.0, claim.1)]);
    // The claim's text is "Rivers carry silt." here: the mark goes before the period.
    assert!(state.insert_after_highlight("claim", 1, " [1]"));
    assert_eq!(texts(&state)[0], "Rivers carry silt [1]. Next.");
    assert!(state.highlights.is_empty());
    let saved = save(&state.doc);
    let runs = &saved["content"][0]["content"];
    assert_eq!(runs[1]["text"], "carry");
    assert!(runs[2].get("marks").is_none());
    assert!(!state.insert_after_highlight("claim", 0, " [2]"));
}

#[test]
fn citation_for_highlight_appends_at_sentence_end() {
    let mut state = editor(vec![p("Rivers carry silt during floods. Next.")]);
    let draft = state.draft_text();
    let claim = draft.range(0, 17).unwrap();
    state.set_highlights(vec![("claim".into(), IssueType::Source, claim.0, claim.1)]);
    assert!(state.insert_citation_for_highlight("claim", 1));
    assert_eq!(texts(&state)[0], "Rivers carry silt during floods [1]. Next.");
    assert!(state.highlights.is_empty());
}

#[test]
fn merging_highlights_keeps_the_other_kind() {
    let mut state = editor(vec![p("The cat sat on teh mat")]);
    let draft = state.draft_text();
    let cat = draft.range(4, 7).unwrap();
    let teh = draft.range(15, 18).unwrap();
    let mat = draft.range(19, 22).unwrap();
    state.set_highlights(vec![("teh".into(), IssueType::Spelling, teh.0, teh.1)]);
    state.merge_highlights(|h| h.kind == IssueType::Source, vec![("mat".into(), IssueType::Source, mat.0, mat.1)]);
    state.merge_highlights(|h| h.kind == IssueType::Source, vec![("cat".into(), IssueType::Source, cat.0, cat.1)]);
    assert_eq!(state.highlights.iter().map(|h| h.id.as_str()).collect::<Vec<_>>(), vec!["cat", "teh"]);
}
