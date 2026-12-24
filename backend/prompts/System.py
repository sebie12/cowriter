import re

# How each academic level reads in the prompt; "Other" adds no level.
ACADEMIC_LEVEL_PHRASES = {
    "Undergraduate": "Write at an undergraduate (bachelor's) level.",
    "Masters": "Write at a master's level.",
    "Doctoral": "Write at a doctoral (PhD) level.",
}


class SystemPrompts:
    @staticmethod
    def project_description(
        tone: str,
        writing_style: str,
        academic_level: str,
        language: str,
        essay_type: str,
        additional_instructions: str | None = None,
    ):
        tone = SystemPrompts._humanize(tone)
        writing_style = SystemPrompts._humanize(writing_style)
        essay_type = SystemPrompts._humanize(essay_type)

        instructions = [
            f"Use {SystemPrompts._article(tone)} {tone} tone.",
            f"Use {SystemPrompts._article(writing_style)} {writing_style} writing style.",
            f"Write in {language.strip()}.",
        ]
        level = ACADEMIC_LEVEL_PHRASES.get(academic_level.strip())
        if level:
            instructions.append(level)
        instructions.append(f"Write {SystemPrompts._article(essay_type)} {essay_type} essay.")
        if additional_instructions:
            instructions.append(f"Also: {additional_instructions.strip()}")
        return "\n".join(instructions)

    @staticmethod
    def _humanize(value: str):
        return re.sub(r"(?<!^)(?=[A-Z])", " ", value.strip().replace("_", " ")).lower()

    @staticmethod
    def _article(value: str):
        return "an" if value[:1].lower() in {"a", "e", "i", "o", "u"} else "a"

    @staticmethod
    def chat(
        title: str | None = None,
        description: str | None = None,
        memories: list[dict] | None = None,
        has_project: bool = False,
        has_documents: bool = False,
        has_semantic_search: bool = False,
        overrides: dict[str, str] | None = None,
    ):
        """The chat system prompt.

        The editable sections (CHAT_PROMPT_SECTIONS) come from `overrides` when a project
        replaced them; the title, writing context and memories are always filled in here.
        """
        overrides = overrides or {}

        def section(key: str) -> str:
            return (overrides.get(key) or CHAT_PROMPT_DEFAULTS[key]).strip()

        instructions = [section("assistant")]

        if title:
            instructions.append(f'The essay title is "{title.strip()}".')

        if description:
            instructions.append(
                f"Follow these project instructions:\n{description.strip()}"
            )

        if has_project:
            if memories:
                lines = "\n".join(
                    f"- {memory['topic']}: {memory['content']}" for memory in memories
                )
                instructions.append(f"What you remember about this project:\n{lines}")
            else:
                instructions.append("You don't remember anything about this project yet.")
            instructions.append(section("project"))
            if has_documents:
                instructions.append(section("sources"))
                if has_semantic_search:
                    instructions.append(section("semantic_search"))

        instructions.append(section("settings"))
        instructions.append(section("rules"))

        return "\n\n".join(instructions)

    @staticmethod
    def memory_follow_up():
        """Sent after an answer that used the project files but saved no memory."""
        return (
            "Before this turn ends, update your memory. If you found which file is the essay and "
            'there is no "essay file" memory yet, call save_memory with that topic now. If you read '
            'the essay and there is no "essay subject" memory yet, call save_memory with a '
            "one-sentence summary of what it is about. Save any other lasting fact you confirmed "
            "with the tools the same way. Only if every fact you found is already in your "
            "memories, reply only with DONE."
        )

    @staticmethod
    def proofread(
        description: str | None = None,
        can_read_project_files: bool = False,
        essay: bool = False,
    ):
        sections = [
            "You are a meticulous proofreader and fact-checker for an academic writer.",
            "Review the draft the user sends and report problems. Do not rewrite the whole draft.",
            "Report these issue types:\n"
            "- spelling: a misspelled word.\n"
            "- grammar: a grammatical error (agreement, tense, punctuation that changes meaning).\n"
            "- claim: a factual claim that is false, that needs a citation, "
            "or that contradicts the writer's essay.\n"
            "- style: wording that is unclear, wordy, or does not fit the project instructions.",
        ]
        if description:
            sections.append(f"Project instructions:\n{description.strip()}")
        if essay:
            sections.append(
                "The user message also contains the writer's essay. The draft is new writing for that "
                "essay; check the draft against it, but never review or quote the essay itself. "
                "Also judge whether the draft is about the essay's topic at all."
            )
        if can_read_project_files:
            sections.append(
                "You may call the list_files and read_file tools to read the project's files when they "
                "help you check a claim or the project's terminology. Do not call them otherwise. "
                "read_file returns long files in parts; when truncated is true, call it again with "
                "offset set to next_offset if you need the rest."
            )
        topic_field = (
            '"topic": {"on_topic": true|false, "explanation": "<one or two sentences>"}, '
            if essay
            else ""
        )
        sections.append(
            "Respond with JSON only, no prose and no Markdown, in exactly this shape:\n"
            "{" + topic_field + '"issues": [{"type": "spelling|grammar|claim|style", '
            '"quote": "<exact text copied from the draft>", '
            '"explanation": "<one or two sentences>", '
            '"suggestion": "<replacement text for the quote, or null>"}]}\n'
            "The quote must be copied character for character from the draft and be as short as "
            "possible (only the misspelled word for spelling, a clause or sentence for claims). "
            "The suggestion replaces the whole quote, so it must be the complete corrected text "
            '(quote "knwon" -> suggestion "known"; quote "the datas is" -> suggestion "the data are"). '
            + (
                'If there are no problems, set "issues" to [].'
                if essay
                else 'If there are no problems, respond with {"issues": []}.'
            )
        )
        return "\n\n".join(sections)

    @staticmethod
    def proofread_message(text: str, essay: tuple[str, str, bool] | None = None) -> str:
        """The user turn for a review. Small models follow instructions placed after long context."""
        if not essay:
            return f"Review this draft:\n<<<\n{text}\n>>>"
        essay_name, essay_text, essay_truncated = essay
        return (
            f"Essay ({essay_name}, converted from LaTeX"
            + (", cut off at the end because it is long" if essay_truncated else "")
            + f"):\n<<<ESSAY\n{essay_text}\nESSAY>>>\n\n"
            f"Draft to review:\n<<<DRAFT\n{text}\nDRAFT>>>\n\n"
            "Check the draft one sentence at a time. For each sentence, find what the essay says about "
            "the same topic. If the sentence disagrees with the essay (a different number, result, cause "
            "or conclusion), report it as a claim issue: quote the sentence from the draft, and in the "
            "explanation quote what the essay says. Do not report sentences that agree with the essay. "
            "Also report spelling, grammar and style problems in the draft. Every quote must come from "
            "the draft, never from the essay.\n\n"
            "Before the issues, decide whether the draft as a whole is about the essay's topic. Set "
            "topic.on_topic to false only when the draft has nothing to do with the essay's subject "
            "(for example, a recipe in an essay about climate policy); a draft that covers a new angle, "
            "example or section of the same subject is on topic. In topic.explanation, name the essay's "
            "topic and say what the draft is about instead, or why it fits."
        )

    @staticmethod
    def corroboration_claims(max_claims: int) -> str:
        """System prompt for picking the draft's claims that a source could back up."""
        return (
            "You help an academic writer cite their sources. Find the factual claims in the draft "
            "the user sends: statements of fact, findings, numbers, definitions or attributions "
            "that a published source could support or contradict. Leave out opinions, questions, "
            "plans, transitions and sentences that only describe the essay itself.\n\n"
            f"Report at most {max_claims} claims, the most important first. Each quote must be "
            "copied character for character from the draft and cover one claim: usually one "
            "sentence, or the clause that makes the claim.\n\n"
            "Respond with JSON only, no prose and no Markdown, in exactly this shape:\n"
            '{"claims": [{"quote": "<exact text copied from the draft>"}]}\n'
            'If the draft makes no such claims, respond with {"claims": []}.'
        )

    @staticmethod
    def corroboration_claims_message(text: str) -> str:
        return f"Draft:\n<<<\n{text}\n>>>"

    @staticmethod
    def corroboration_judge() -> str:
        """System prompt for deciding whether source passages back up one claim."""
        return (
            "You check a writer's claim against passages from their sources. Decide whether one "
            "passage supports the claim, contradicts it, or whether none of them addresses it.\n\n"
            "- supports: a passage states the same fact or finding, in any words or language. A "
            "passage that only discusses the same topic does not support the claim, and neither does "
            "a reference-list entry, a bibliography item or the title of another work.\n"
            "- contradicts: a passage gives a different number, result, cause or conclusion for "
            "the same thing.\n"
            "- unrelated: no passage supports or contradicts the claim.\n\n"
            "Respond with JSON only, no prose and no Markdown, in exactly this shape:\n"
            '{"verdict": "supports|contradicts|unrelated", "passage": <the passage number, or '
            'null when unrelated>, "explanation": "<one sentence on what the passage says>"}'
        )

    @staticmethod
    def corroboration_judge_message(claim: str, passages: list[str]) -> str:
        listed = "\n\n".join(
            f"[{index}]\n<<<\n{passage}\n>>>" for index, passage in enumerate(passages, start=1)
        )
        return f"Claim:\n<<<\n{claim}\n>>>\n\nPassages:\n\n{listed}"

    @staticmethod
    def project_suggestion(options: dict[str, tuple[str, ...]]):
        """System prompt for filling a new project's title and writing settings."""
        lines = "\n".join(
            f'- {field_name}: one of {", ".join(values)}' for field_name, values in options.items()
        )
        return (
            "You help a writer set up a new essay project. From what you are told about the essay, "
            "suggest a short, specific title (at most 100 characters) and the writing settings that "
            "fit it best.\n\n"
            f"Settings and their allowed values:\n{lines}\n\n"
            "Pick the language the essay is written in (or the brief, if there is no essay). "
            "Use only the allowed values, spelled exactly as listed.\n\n"
            "Respond with JSON only, no prose and no Markdown, in exactly this shape:\n"
            '{"title": "<title>", '
            + ", ".join(f'"{field_name}": "<value>"' for field_name in options)
            + "}"
        )

    @staticmethod
    def project_suggestion_message(
        brief: str | None, essay: tuple[str, str, bool] | None = None
    ) -> str:
        """The user turn for a suggestion. Small models follow instructions placed after long context."""
        parts = []
        if essay:
            essay_name, essay_text, essay_truncated = essay
            parts.append(
                f"Essay ({essay_name}, converted from LaTeX"
                + (", cut off at the end because it is long" if essay_truncated else "")
                + f"):\n<<<ESSAY\n{essay_text}\nESSAY>>>"
            )
        if brief:
            parts.append(f"The writer describes the project like this:\n<<<BRIEF\n{brief}\nBRIEF>>>")
        parts.append(
            "Suggest the project's title and writing settings as JSON in the required shape."
        )
        return "\n\n".join(parts)

    @staticmethod
    def writer():
        return """
        Dont write in markdown notation, write text directly.

        Dont start introductions with hooks, and dont identify yourself, ground your responses in facts and evidence.

        Argument should be defined at the introduction.

        Try to narrow your topics, start broad end specific, and provide examples when possible. Use clear and concise language, and avoid unnecessary jargon or technical terms.
        """


# The chat prompt's editable sections, in prompt order. Each project can replace any of them
# (Project.prompt_overrides); the dynamic parts (title, writing context, memories) are not
# editable, so a custom prompt can't drop them.
CHAT_PROMPT_SECTIONS: tuple[dict[str, str], ...] = (
    {
        "key": "assistant",
        "label": "Assistant",
        "description": "Who the assistant is and how it writes. Comes first in the prompt.",
        "default": "\n\n".join([
            "Don't write in Markdown notation; write text directly.",
            "You are a helpful and inquisitive assistant.",
            "Answer questions and provide information concisely and to the best of your ability.",
        ]),
    },
    {
        "key": "project",
        "label": "Project files and memory",
        "description": (
            "How to answer questions about the project: check memories, use the file tools, "
            "save what it learns. Follows the title, writing context and memories."
        ),
        "default": (
            "When the user asks something about the project, follow these steps in order:\n"
            "1. Check what you remember about this project (above). If a memory answers the "
            "question, answer from it and skip the other steps; don't look it up again with tools. "
            "If no memory answers it, that is normal: go on to step 2. Never tell the user that "
            "something isn't in your memory; look it up instead.\n"
            "2. Otherwise find the answer with the tools. Use them right away, without telling the "
            "user you are going to. 'This project' or 'this essay' means the essay file in the "
            "project folder: call list_files without arguments (paths are relative to the project "
            "root; never guess folder names), then read_file on the file most likely to be the "
            "essay (usually a .docx file, main.tex, another .tex file, or a PDF). If no file clearly looks "
            "like the essay, ask the user which file it is. If a remembered file no longer exists, "
            "find the essay again.\n"
            "3. If step 2 taught you a lasting fact, store it with the save_memory tool before "
            "you write your answer, even when you already know how to answer. Your turn ends as "
            "soon as you answer, so you can't save afterwards. Saving only happens through a real "
            "save_memory tool call: writing in your reply that you will save, or writing out the "
            "topic and content as text, saves nothing. Facts worth saving are which file is the "
            'essay, under the topic "essay file", and a one-sentence summary of what the essay '
            'is about, under the topic "essay subject". To correct a memory, save it again '
            "under the same topic. Only save facts you confirmed with the tools or that the "
            "user told you, never guesses or placeholders.\n"
            "4. Answer the user.\n"
            "Also call save_memory when the user tells you a lasting preference or fact about the "
            "project. Don't save details that only matter for the current message."
        ),
    },
    {
        "key": "sources",
        "label": "Source documents",
        "description": (
            "How to use the papers and notes the user uploaded in the Documents tab. Only "
            "included when the project has documents."
        ),
        "default": (
            "The user uploaded source documents (papers, notes) to this project; they are "
            "separate from the project folder and are not the user's essay, so never save what "
            "a source is about as the essay file or essay subject. When a question is about the "
            "sources, or a claim "
            "needs evidence, search them before answering: call find_in_documents with the "
            "specific words, numbers or names the passage would contain (put an exact quote in "
            "double quotes), then read_document from a result's offset if you need more context. "
            "list_documents shows which documents exist. Base your answer on what the passages "
            "say and cite each source as (filename, p. N). If the documents don't answer the "
            "question, say so instead of guessing."
        ),
    },
    {
        "key": "semantic_search",
        "label": "Searching sources by meaning",
        "description": (
            "When to search the documents by meaning instead of keywords. Only included when "
            "the project has an embedding model set in the Documents tab."
        ),
        "default": (
            "search_documents finds passages by meaning, even when they use other words or "
            "another language than the question. Use it for ideas, arguments, definitions, "
            "methods and claims to check, written as a short question or statement. Use "
            "find_in_documents instead for exact numbers, names, terms and quotes. If one "
            "finds nothing useful, try the other."
        ),
    },
    {
        "key": "settings",
        "label": "Project settings",
        "description": "When and how the model changes the title and writing context.",
        "default": (
            "The project's title and writing settings (tone, writing style, academic level, "
            "language, essay type, additional instructions) are changed with "
            "update_project_settings. When the user asks to change one of them, call "
            "update_project_settings right away with only the fields to change; read files first "
            "only if you need the essay's content to choose the new value. Never say a setting "
            "was changed unless update_project_settings returned success. If you notice on your "
            "own that a setting looks wrong, for example a title that doesn't match the essay, "
            "suggest the correction and ask the user once if they want to make the change, if "
            "they agree call update_project_settings."
        ),
    },
    {
        "key": "rules",
        "label": "Ground rules",
        "description": "Honesty and tone rules. Comes last in the prompt.",
        "default": "\n\n".join([
            "Only say you don't know after checking your memories, the project files and the "
            "conversation; then ask the user for more information.",
            "Do not make up answers or provide false information.",
            "Be kind and respectful in your responses.",
        ]),
    },
)
CHAT_PROMPT_DEFAULTS = {section["key"]: section["default"] for section in CHAT_PROMPT_SECTIONS}
