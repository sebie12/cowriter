//! The Instructions and Memories tabs' rules without UI: the writing settings'
//! choices, field limits, what each chat prompt section does by default, which
//! tools an edited section stops mentioning, and the unsaved edits of each
//! project (`components/instructions/*`, `projects/ProjectContextFields.tsx`,
//! `projects/projectLimits.ts`, `ui/CharacterCount.tsx`).

use std::collections::BTreeMap;

use crate::api::{Memory, Project, ProjectSettings, ProjectUpdate, PromptSection};

// Mirror MAX_TITLE_LENGTH, MAX_ADDITIONAL_INSTRUCTIONS_LENGTH and MAX_PROMPT_SECTION_LENGTH
// in backend/services/project_settings.py.
pub const MAX_TITLE_LENGTH: usize = 200;
pub const MAX_ADDITIONAL_INSTRUCTIONS_LENGTH: usize = 1000;
pub const MAX_SECTION_LENGTH: usize = 8000;
// Mirror MAX_TOPIC_LENGTH / MAX_CONTENT_LENGTH in backend/services/memory_service.py.
pub const MAX_TOPIC_LENGTH: usize = 100;
pub const MAX_MEMORY_LENGTH: usize = 1000;

/// How close to the limit text must be before the count shows.
const SHOW_COUNT_FROM: f64 = 0.8;

/// Length as the backend counts it (Python's `len`: code points).
pub fn text_length(text: &str) -> usize {
    text.chars().count()
}

pub fn is_over_limit(text: &str, max: usize) -> bool {
    text_length(text) > max
}

/// The count shown near a field's limit, and whether it is over. Fields don't
/// cut text off: going over is shown here and blocks saving instead.
pub fn character_count(length: usize, max: usize) -> Option<(String, bool)> {
    if (length as f64) < max as f64 * SHOW_COUNT_FROM {
        return None;
    }
    if length > max {
        let over = length - max;
        let unit = if over == 1 { "character" } else { "characters" };
        return Some((format!("{} {unit} over the {} limit", group(over), group(max)), true));
    }
    Some((format!("{} / {}", group(length), group(max)), false))
}

fn group(n: usize) -> String {
    crate::conversation::group_digits(n as u64)
}

pub fn default_settings() -> ProjectSettings {
    ProjectSettings {
        tone: "Academic".into(),
        writing_style: "Formal".into(),
        academic_level: "Masters".into(),
        language: "English".into(),
        essay_type: "Argumentative".into(),
        additional_instructions: String::new(),
    }
}

/// One choice of a writing setting; `hint` says what picking it changes.
pub struct Choice {
    pub value: &'static str,
    pub label: &'static str,
    pub hint: &'static str,
}

const fn choice(value: &'static str, label: &'static str, hint: &'static str) -> Choice {
    Choice { value, label, hint }
}

// Tone is how the writing sounds, style is how its sentences are built, and essay type is
// what the essay sets out to do; the hints keep the overlapping words apart.
const TONES: &[Choice] = &[
    choice("Academic", "Academic", "Sounds scholarly: careful claims, hedged where the evidence is."),
    choice("Neutral", "Neutral", "Sounds impartial: no opinion, no emphasis."),
    choice("Persuasive", "Persuasive", "Sounds convinced: argues for a position and wants the reader to agree."),
    choice("Analytical", "Analytical", "Sounds probing: weighs causes, evidence and implications."),
    choice("Conversational", "Conversational", "Sounds relaxed and direct, as if talking to the reader."),
];
const WRITING_STYLES: &[Choice] = &[
    choice("Formal", "Formal", "Full sentences, no contractions or slang, precise terms."),
    choice("Clear", "Clear", "Plain words and simple sentences, easy for anyone to follow."),
    choice("Concise", "Concise", "As short as possible: every sentence earns its place."),
    choice("Descriptive", "Descriptive", "Rich detail and examples that help the reader picture things."),
    choice("Creative", "Creative", "Freer sentences, imagery and varied rhythm."),
];
const ACADEMIC_LEVELS: &[Choice] = &[
    choice("Undergraduate", "Undergraduate", "Bachelor's coursework and final projects."),
    choice("Masters", "Master's", "Master's coursework and dissertations."),
    choice("Doctoral", "Doctoral", "PhD theses, papers and research proposals."),
    choice("Other", "Other", "School, professional or personal writing: no level is set."),
];
const LANGUAGES: &[Choice] = &[
    choice("English", "English", "The chat and the proofreader write in English."),
    choice("Portuguese", "Portuguese", "The chat and the proofreader write in Portuguese."),
    choice("Spanish", "Spanish", "The chat and the proofreader write in Spanish."),
];
const ESSAY_TYPES: &[Choice] = &[
    choice("Argumentative", "Argumentative", "Takes a position and defends it with evidence."),
    choice("Expository", "Expository", "Explains a topic as it is, without taking sides."),
    choice("Descriptive", "Descriptive", "Portrays a subject, place or process in detail."),
    choice("Narrative", "Narrative", "Tells a story or an experience in order."),
    choice("Analytical", "Analytical", "Breaks a text, idea or result into parts and examines them."),
];

/// A writing setting chosen from a list.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum SettingField {
    Tone,
    WritingStyle,
    EssayType,
    AcademicLevel,
    Language,
}

impl SettingField {
    /// "Voice": how it sounds.
    pub const VOICE: [SettingField; 2] = [Self::Tone, Self::WritingStyle];
    /// "The essay": what is written, and in which language.
    pub const ESSAY: [SettingField; 3] = [Self::EssayType, Self::AcademicLevel, Self::Language];

    pub fn label(self) -> &'static str {
        match self {
            Self::Tone => "Tone",
            Self::WritingStyle => "Writing style",
            Self::EssayType => "Essay type",
            Self::AcademicLevel => "Academic level",
            Self::Language => "Language",
        }
    }

    pub fn choices(self) -> &'static [Choice] {
        match self {
            Self::Tone => TONES,
            Self::WritingStyle => WRITING_STYLES,
            Self::EssayType => ESSAY_TYPES,
            Self::AcademicLevel => ACADEMIC_LEVELS,
            Self::Language => LANGUAGES,
        }
    }

    pub fn get(self, settings: &ProjectSettings) -> &str {
        match self {
            Self::Tone => &settings.tone,
            Self::WritingStyle => &settings.writing_style,
            Self::EssayType => &settings.essay_type,
            Self::AcademicLevel => &settings.academic_level,
            Self::Language => &settings.language,
        }
    }

    pub fn set(self, settings: &mut ProjectSettings, value: &str) {
        let slot = match self {
            Self::Tone => &mut settings.tone,
            Self::WritingStyle => &mut settings.writing_style,
            Self::EssayType => &mut settings.essay_type,
            Self::AcademicLevel => &mut settings.academic_level,
            Self::Language => &mut settings.language,
        };
        *slot = value.to_owned();
    }

    /// The chosen value's choice, if it is one of the list.
    pub fn selected(self, settings: &ProjectSettings) -> Option<&'static Choice> {
        let value = self.get(settings);
        self.choices().iter().find(|choice| choice.value == value)
    }
}

pub fn same_settings(first: &ProjectSettings, second: &ProjectSettings) -> bool {
    first.tone == second.tone
        && first.writing_style == second.writing_style
        && first.academic_level == second.academic_level
        && first.language == second.language
        && first.essay_type == second.essay_type
        && first.additional_instructions.trim() == second.additional_instructions.trim()
}

/// What each chat prompt section's default text makes the chat do, in the
/// student's words. Keep in step with CHAT_PROMPT_SECTIONS in
/// backend/prompts/System.py: a summary describes the default only.
pub fn section_summary(key: &str) -> Option<&'static [&'static str]> {
    Some(match key {
        "assistant" => {
            &["Is helpful and curious, and answers concisely.", "Writes plain text rather than Markdown formatting."]
        }
        "project" => &[
            "Answers from what it remembers about the project first.",
            "Otherwise finds and reads your essay in the project folder.",
            "Saves lasting facts, like which file is your essay, as memories.",
        ],
        "sources" => &[
            "Searches your sources before answering questions about them, or claims that need evidence.",
            "Cites each source as (file name, p. N).",
            "Says so when your sources don't answer the question, instead of guessing.",
        ],
        "semantic_search" => &[
            "Searches by meaning for ideas, arguments, definitions and methods, even across languages.",
            "Searches for the exact words when it needs numbers, names, terms or quotes.",
        ],
        "settings" => &[
            "Changes the title and writing settings when you ask it to.",
            "Suggests a fix when a setting looks wrong, and asks before changing it.",
            "Only says a setting changed once it really has.",
        ],
        "rules" => &[
            "Checks its memories, the project files and the conversation before saying it doesn't know.",
            "Doesn't make up answers.",
            "Stays kind and respectful.",
        ],
        _ => return None,
    })
}

/// What a chat tool lets the model do, in the student's words.
pub fn tool_phrase(tool: &str) -> &str {
    match tool {
        "find_in_documents" => "search your sources for exact words",
        "search_documents" => "search your sources by meaning",
        "read_document" => "read a source",
        "list_documents" => "list your sources",
        "read_file" => "read the files in the project folder",
        "list_files" => "list the files in the project folder",
        "save_memory" => "save memories",
        "update_project_settings" => "change the title and writing settings",
        other => other,
    }
}

fn is_word_byte(byte: u8) -> bool {
    byte.is_ascii_alphanumeric() || byte == b'_'
}

/// Whether `text` names `word` as a whole word (a regex `\bword\b`).
fn mentions(text: &str, word: &str) -> bool {
    let bytes = text.as_bytes();
    text.match_indices(word).any(|(start, _)| {
        let end = start + word.len();
        (start == 0 || !is_word_byte(bytes[start - 1])) && (end == bytes.len() || !is_word_byte(bytes[end]))
    })
}

/// The section's tools that `text` no longer names, so the model may stop using them.
pub fn dropped_tools(tools: &[String], text: &str) -> Vec<String> {
    tools.iter().filter(|tool| !mentions(text, tool)).cloned().collect()
}

/// Whether a section that only applies sometimes is in this project's prompt.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct SectionUse {
    pub active: bool,
    pub label: &'static str,
}

pub fn section_use(key: &str, has_documents: bool, has_semantic_search: bool) -> Option<SectionUse> {
    let no_documents = SectionUse { active: false, label: "Not in use: no documents yet" };
    let in_use = SectionUse { active: true, label: "In use" };
    match key {
        "sources" => Some(if has_documents { in_use } else { no_documents }),
        "semantic_search" if !has_documents => Some(no_documents),
        "semantic_search" if has_semantic_search => Some(in_use),
        "semantic_search" => Some(SectionUse { active: false, label: "Not in use: no search-by-meaning model set" }),
        _ => None,
    }
}

/// A project title short enough for a status line.
pub fn short_title(title: &str) -> String {
    if text_length(title) > 48 {
        let cut: String = title.chars().take(46).collect();
        format!("{}…", cut.trim_end())
    } else {
        title.to_owned()
    }
}

/// A project's unsaved Instructions edits; fields left out are unchanged.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct Draft {
    pub title: Option<String>,
    pub settings: Option<ProjectSettings>,
    pub sections: BTreeMap<String, String>,
}

impl Draft {
    pub fn is_empty(&self) -> bool {
        self.title.is_none() && self.settings.is_none() && self.sections.is_empty()
    }
}

/// The saved text of a section: the project's own, or the default.
pub fn saved_section_text<'a>(project: &'a Project, section: &'a PromptSection) -> &'a str {
    project.prompt_overrides.get(&section.key).unwrap_or(&section.default_text)
}

/// The text a section shows: the unsaved edit, or what is saved.
pub fn section_text<'a>(draft: &'a Draft, project: &'a Project, section: &'a PromptSection) -> &'a str {
    draft.sections.get(&section.key).map(String::as_str).unwrap_or_else(|| saved_section_text(project, section))
}

/// Whether a section's text differs from Cowriter's default.
pub fn is_custom(draft: &Draft, project: &Project, section: &PromptSection) -> bool {
    section_text(draft, project, section).trim() != section.default_text.trim()
}

/// The settings the form shows.
pub fn shown_settings(draft: &Draft, project: &Project) -> ProjectSettings {
    draft.settings.clone().or_else(|| project.settings.clone()).unwrap_or_else(default_settings)
}

/// What the unsaved edits change, compared with what is saved.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Changes {
    pub title: bool,
    pub settings: bool,
    /// Keys of the sections whose text changed.
    pub sections: Vec<String>,
}

impl Changes {
    pub fn any(&self) -> bool {
        self.title || self.settings || !self.sections.is_empty()
    }
}

/// `sections` is `None` until the prompt sections are loaded; any section edit
/// then counts as a change, since it can't be compared yet.
pub fn changes(draft: &Draft, project: &Project, sections: Option<&[PromptSection]>) -> Changes {
    let title = draft.title.as_ref().is_some_and(|title| title.trim() != project.title);
    let settings = draft
        .settings
        .as_ref()
        .is_some_and(|settings| project.settings.as_ref().is_none_or(|saved| !same_settings(settings, saved)));
    let sections = match sections {
        Some(sections) => sections
            .iter()
            .filter(|section| {
                draft
                    .sections
                    .get(&section.key)
                    .is_some_and(|text| text.trim() != saved_section_text(project, section).trim())
            })
            .map(|section| section.key.clone())
            .collect(),
        None => draft.sections.keys().cloned().collect(),
    };
    Changes { title, settings, sections }
}

/// The fields too long to save, named for "Shorten … to save."
pub fn too_long(draft: &Draft, project: &Project, sections: Option<&[PromptSection]>) -> Vec<String> {
    let mut names = Vec::new();
    if is_over_limit(draft.title.as_deref().unwrap_or(&project.title), MAX_TITLE_LENGTH) {
        names.push("the title".to_owned());
    }
    if is_over_limit(&shown_settings(draft, project).additional_instructions, MAX_ADDITIONAL_INSTRUCTIONS_LENGTH) {
        names.push("the additional instructions".to_owned());
    }
    for section in sections.unwrap_or_default() {
        if is_over_limit(section_text(draft, project, section), MAX_SECTION_LENGTH) {
            names.push(format!("“{}”", section.label));
        }
    }
    names
}

/// The edited sections that stop naming some of their tools, as (label, tools).
/// Blank text means "use the default", which keeps every tool.
pub fn dropped_by_edits(
    draft: &Draft,
    project: &Project,
    sections: &[PromptSection],
    changed: &[String],
) -> Vec<(String, Vec<String>)> {
    sections
        .iter()
        .filter(|section| changed.contains(&section.key))
        .filter_map(|section| {
            let text = section_text(draft, project, section);
            if text.trim().is_empty() {
                return None;
            }
            let dropped = dropped_tools(&section.tools, text);
            (!dropped.is_empty()).then(|| (section.label.clone(), dropped))
        })
        .collect()
}

/// The request that saves the changed fields. Blank or default section text
/// clears the section on the backend.
pub fn update_for(draft: &Draft, project: &Project, changes: &Changes) -> ProjectUpdate {
    ProjectUpdate {
        title: changes.title.then(|| draft.title.clone().unwrap_or_default().trim().to_owned()),
        settings: changes.settings.then(|| shown_settings(draft, project)),
        prompt_overrides: (!changes.sections.is_empty()).then(|| {
            let mut overrides = project.prompt_overrides.clone();
            overrides.extend(draft.sections.iter().map(|(key, text)| (key.clone(), text.clone())));
            overrides
        }),
        path: None,
    }
}

/// Another project's writing settings and every section's text, as edits.
pub fn copy_from(source: &Project, sections: &[PromptSection]) -> (ProjectSettings, BTreeMap<String, String>) {
    let texts = sections.iter().map(|section| (section.key.clone(), saved_section_text(source, section).to_owned()));
    (source.settings.clone().unwrap_or_else(default_settings), texts.collect())
}

/// The memories matching the filter, most recently changed first.
pub fn visible_memories<'a>(memories: &'a [Memory], query: &str) -> Vec<&'a Memory> {
    let needle = query.trim().to_lowercase();
    let mut rows: Vec<&Memory> = memories
        .iter()
        .filter(|memory| {
            needle.is_empty()
                || memory.topic.to_lowercase().contains(&needle)
                || memory.content.to_lowercase().contains(&needle)
        })
        .collect();
    rows.sort_by(|a, b| b.updated_at.cmp(&a.updated_at));
    rows
}

/// "3 memories · 2 visible to the model".
pub fn memories_summary(memories: &[Memory]) -> String {
    let total = memories.len();
    let visible = memories.iter().filter(|memory| !memory.hidden).count();
    let noun = if total == 1 { "memory" } else { "memories" };
    if visible < total {
        format!("{total} {noun} · {visible} visible to the model")
    } else {
        format!("{total} {noun}")
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn project() -> Project {
        Project {
            id: "1".into(),
            title: "Essay".into(),
            path: None,
            path_missing: false,
            writing_context: None,
            settings: Some(default_settings()),
            prompt_overrides: BTreeMap::new(),
            draft: None,
            created_at: String::new(),
            updated_at: String::new(),
            conversation_items: Vec::new(),
        }
    }

    fn section(key: &str, text: &str, tools: &[&str]) -> PromptSection {
        PromptSection {
            key: key.into(),
            label: key.to_uppercase(),
            description: String::new(),
            default_text: text.into(),
            tools: tools.iter().map(|t| (*t).to_owned()).collect(),
        }
    }

    #[test]
    fn counts_show_near_and_over_the_limit() {
        assert_eq!(character_count(10, 200), None);
        assert_eq!(character_count(160, 200), Some(("160 / 200".into(), false)));
        assert_eq!(character_count(201, 200), Some(("1 character over the 200 limit".into(), true)));
        assert_eq!(character_count(8002, 8000), Some(("2 characters over the 8,000 limit".into(), true)));
        assert!(!is_over_limit(&"é".repeat(200), MAX_TITLE_LENGTH));
    }

    #[test]
    fn dropped_tools_match_whole_words() {
        let tools = vec!["read_file".to_owned(), "list_files".to_owned()];
        assert_eq!(dropped_tools(&tools, "Use read_file, then list_files."), Vec::<String>::new());
        assert_eq!(dropped_tools(&tools, "Use read_files and xlist_files"), tools);
        assert_eq!(dropped_tools(&tools, "read_file"), vec!["list_files".to_owned()]);
    }

    #[test]
    fn section_use_follows_documents_and_search() {
        assert_eq!(section_use("assistant", false, false), None);
        assert!(section_use("sources", true, false).unwrap().active);
        assert_eq!(
            section_use("semantic_search", true, false).unwrap().label,
            "Not in use: no search-by-meaning model set"
        );
        assert_eq!(section_use("semantic_search", false, true).unwrap().label, "Not in use: no documents yet");
    }

    #[test]
    fn changes_compare_trimmed_text_with_what_is_saved() {
        let project = project();
        let sections = vec![section("rules", "Be kind.", &[])];
        let mut draft = Draft { title: Some(" Essay ".into()), ..Default::default() };
        assert!(!changes(&draft, &project, Some(&sections)).any());
        draft.sections.insert("rules".into(), "Be kind.\n".into());
        assert!(!changes(&draft, &project, Some(&sections)).any());
        // Unknown sections can't be compared yet.
        assert_eq!(changes(&draft, &project, None).sections, vec!["rules".to_owned()]);
        draft.sections.insert("rules".into(), "Be brief.".into());
        assert_eq!(changes(&draft, &project, Some(&sections)).sections, vec!["rules".to_owned()]);
        let mut settings = default_settings();
        settings.additional_instructions = "  ".into();
        draft.settings = Some(settings);
        assert!(!changes(&draft, &project, Some(&sections)).settings);
    }

    #[test]
    fn save_request_merges_sections_and_trims_the_title() {
        let mut project = project();
        project.prompt_overrides.insert("assistant".into(), "Mine".into());
        let draft = Draft {
            title: Some(" New ".into()),
            sections: BTreeMap::from([("rules".into(), "Be brief.".into())]),
            ..Default::default()
        };
        let sections = vec![section("rules", "Be kind.", &[]), section("assistant", "Default", &[])];
        let changed = changes(&draft, &project, Some(&sections));
        let update = update_for(&draft, &project, &changed);
        assert_eq!(update.title.as_deref(), Some("New"));
        assert!(update.settings.is_none());
        let overrides = update.prompt_overrides.unwrap();
        assert_eq!(overrides["assistant"], "Mine");
        assert_eq!(overrides["rules"], "Be brief.");
    }

    #[test]
    fn edits_that_drop_tools_are_found_but_blank_text_is_the_default() {
        let project = project();
        let sections = vec![section("project", "Use read_file and save_memory.", &["read_file", "save_memory"])];
        let mut draft = Draft::default();
        draft.sections.insert("project".into(), "Use read_file.".into());
        let changed = changes(&draft, &project, Some(&sections)).sections;
        assert_eq!(
            dropped_by_edits(&draft, &project, &sections, &changed),
            vec![("PROJECT".to_owned(), vec!["save_memory".to_owned()])]
        );
        draft.sections.insert("project".into(), "  ".into());
        let changed = changes(&draft, &project, Some(&sections)).sections;
        assert!(dropped_by_edits(&draft, &project, &sections, &changed).is_empty());
    }

    #[test]
    fn too_long_names_each_field() {
        let project = project();
        let sections = vec![section("rules", "x", &[])];
        let mut draft = Draft { title: Some("t".repeat(201)), ..Default::default() };
        draft.sections.insert("rules".into(), "y".repeat(8001));
        assert_eq!(too_long(&draft, &project, Some(&sections)), vec!["the title".to_owned(), "“RULES”".to_owned()]);
    }

    #[test]
    fn titles_are_shortened_for_status_lines() {
        assert_eq!(short_title("Short"), "Short");
        let long = format!("{} tail", "a".repeat(45));
        // The cut lands after the space, which is trimmed.
        assert_eq!(short_title(&long), format!("{}…", "a".repeat(45)));
    }

    #[test]
    fn memories_filter_and_sort_newest_first() {
        let memory = |id, topic: &str, updated: &str, hidden| Memory {
            id,
            topic: topic.into(),
            content: "text".into(),
            hidden,
            created_at: String::new(),
            updated_at: updated.into(),
        };
        let all = vec![memory(1, "Essay file", "2026-01-01", false), memory(2, "Tone", "2026-02-01", true)];
        let ids: Vec<i64> = visible_memories(&all, "").iter().map(|m| m.id).collect();
        assert_eq!(ids, vec![2, 1]);
        assert_eq!(visible_memories(&all, " ESSAY ").len(), 1);
        assert_eq!(memories_summary(&all), "2 memories · 1 visible to the model");
        assert_eq!(memories_summary(&all[..1]), "1 memory");
    }
}
