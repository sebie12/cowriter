"""Asks the selected model to fill a new project's title and writing settings.

Nothing is saved: the dialog shows the suggestions and the user creates the project.
The additional instructions are always left to the user.
"""

import json
import logging
from typing import Any

from backend.llm.contracts import ChatRequest, LLMError
from backend.prompts import SystemPrompts
from backend.services.essay_context import load_essay
from backend.services.project_settings import SETTING_OPTIONS, parse_title
from backend.services.proofread_service import MAX_CONTEXT_TOKENS, context_tokens_for


MAX_BRIEF_LENGTH = 1000
# Thinking models reason for a few thousand tokens before the short JSON answer; without
# room for that, Ollama's window fills up and the answer comes back empty.
THINKING_TOKENS = 4096
UNREADABLE_SUGGESTION = "The model returned unreadable suggestions; try again or a larger model."
NOTHING_TO_GO_ON = "Pick a project folder or describe the project first."
NO_ESSAY_FOUND = "No essay was found in the project folder; describe the project instead."
SUGGESTION_SCHEMA: dict[str, Any] = {
    "type": "object",
    "properties": {
        "title": {"type": "string"},
        **{
            field_name: {"type": "string", "enum": list(options)}
            for field_name, options in SETTING_OPTIONS.items()
        },
    },
    "required": ["title", *SETTING_OPTIONS],
}

logger = logging.getLogger(__name__)


class ProjectSuggestionService:
    def __init__(self, chat_service):
        self.chat_service = chat_service

    def suggest(
        self,
        *,
        connection_id: int,
        provider: str,
        model: str,
        brief: str | None = None,
        project_path: str | None = None,
    ) -> dict[str, Any]:
        """Return the suggested title and settings (None where the model gave nothing usable)."""
        brief = brief.strip() if isinstance(brief, str) and brief.strip() else None
        if brief and len(brief) > MAX_BRIEF_LENGTH:
            raise LLMError(f"The description must be {MAX_BRIEF_LENGTH} characters or fewer.", 400)
        if brief is None and project_path is None:
            raise LLMError(NOTHING_TO_GO_ON, 400)

        essay = None
        if project_path is not None:
            try:
                essay = load_essay(project_path)
            except OSError:
                logger.warning("Could not read the essay in %s", project_path, exc_info=True)
        if brief is None and essay is None:
            raise LLMError(NO_ESSAY_FOUND, 422)

        llm, config = self.chat_service.resolve_provider(
            connection_id=connection_id,
            requested_provider=provider,
        )
        system_prompt = SystemPrompts.project_suggestion(SETTING_OPTIONS)
        message = SystemPrompts.project_suggestion_message(
            brief, (essay.relative_path, essay.text, essay.truncated) if essay else None
        )
        request = ChatRequest(
            connection_id=connection_id,
            provider=provider,
            model=model,
            message=message,
            system_prompt=system_prompt,
            json_schema=SUGGESTION_SCHEMA,
            context_tokens=min(
                MAX_CONTEXT_TOKENS,
                context_tokens_for(system_prompt, message) + THINKING_TOKENS,
            ),
        )
        suggestion = parse_suggestion(llm.chat(request, config).message)
        return {**suggestion, "essay_file": essay.relative_path if essay else None}


def parse_suggestion(content: Any) -> dict[str, Any]:
    """Keep the title and each setting only when valid; fail if nothing usable is left."""
    payload = None
    if isinstance(content, str):
        start = content.find("{")
        end = content.rfind("}")
        if 0 <= start < end:
            try:
                payload = json.loads(content[start:end + 1])
            except ValueError:
                payload = None
    if not isinstance(payload, dict):
        logger.warning("Unreadable project suggestion: %r", str(content)[:2000])
        raise LLMError(UNREADABLE_SUGGESTION, 502)

    try:
        title = parse_title(payload.get("title"))
    except ValueError:
        title = None

    suggestion: dict[str, Any] = {"title": title}
    for field_name, options in SETTING_OPTIONS.items():
        value = payload.get(field_name)
        suggestion[field_name] = value if value in options else None

    if all(value is None for value in suggestion.values()):
        raise LLMError(UNREADABLE_SUGGESTION, 502)
    return suggestion
