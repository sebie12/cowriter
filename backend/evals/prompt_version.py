"""Fingerprints of the prompts each eval task sends, so runs can be grouped by prompt version.

The prompts are rendered from the real templates with fixed placeholder inputs (a draft, an essay,
a project's settings and memories), together with the JSON schemas, follow-up instructions and
tool definitions the model sees. Any change to their wording gives a new version; refactors that
leave the text the same don't. The rendered texts are stored with each run (``prompts.json``) so
the dashboard can show what changed between two versions.
"""

import asyncio
import hashlib
import json
from typing import Any

# Placeholder inputs: only the templates around them matter.
DRAFT = "<draft>"
ESSAY = ("<essay file>", "<essay text>", False)
SETTINGS = {"tone": "Academic", "writing_style": "Formal", "academic_level": "Graduate",
            "language": "English", "essay_type": "Analytical", "additional_instructions": "<instructions>"}
MEMORIES = [{"topic": "<topic>", "content": "<content>"}]

COMPONENTS = ("proofreading", "autofill", "chat")
# Which prompt component each eval dataset depends on.
DATASET_COMPONENT = {"proofreading": "proofreading", "autofill": "autofill", "file_qa": "chat", "tool_loop": "chat"}


def _json(value: Any) -> str:
    return json.dumps(value, indent=2, sort_keys=True, ensure_ascii=False)


def _section(title: str, body: str) -> str:
    return f"=== {title} ===\n{body.strip()}\n"


def _mcp_tools() -> list[dict[str, Any]]:
    from mcp.server.mcpserver import MCPServer

    from backend.tools import register_file_tools

    server = MCPServer("prompt-fingerprint")
    register_file_tools(server)
    tools = asyncio.run(server.list_tools())
    return [{"name": t.name, "description": t.description, "parameters": t.input_schema} for t in tools]


def _tool(definition: Any) -> dict[str, Any]:
    return {"name": definition.name, "description": definition.description, "parameters": definition.input_schema}


def prompt_texts() -> dict[str, str]:
    """The text of every prompt part per component, rendered from the current code."""
    from backend.prompts import SystemPrompts
    from backend.services import proofread_service as proofread
    from backend.services.chat_service import CONTEXT_FULL_MESSAGE
    from backend.services.document_tools import document_tools
    from backend.services.memory_service import save_memory_tool
    from backend.services.project_settings import SETTING_OPTIONS, render_description, update_project_settings_tool
    from backend.services.project_suggestions import SUGGESTION_SCHEMA

    description = render_description(SETTINGS)
    texts = {
        "proofreading": "".join([
            _section("system (with essay)", SystemPrompts.proofread(description, can_read_project_files=True, essay=True)),
            _section("system (no essay)", SystemPrompts.proofread(description, can_read_project_files=True, essay=False)),
            _section("user (with essay)", SystemPrompts.proofread_message(DRAFT, ESSAY)),
            _section("user (no essay)", SystemPrompts.proofread_message(DRAFT)),
            _section("finalize", proofread.FINALIZE_INSTRUCTION),
            _section("finalize (with topic)", proofread.FINALIZE_WITH_TOPIC_INSTRUCTION),
            _section("schema", _json(proofread.REVIEW_SCHEMA)),
            _section("schema (with topic)", _json(proofread.TOPIC_REVIEW_SCHEMA)),
        ]),
        "autofill": "".join([
            _section("system", SystemPrompts.project_suggestion(SETTING_OPTIONS)),
            _section("user (essay and brief)", SystemPrompts.project_suggestion_message("<brief>", ESSAY)),
            _section("user (essay only)", SystemPrompts.project_suggestion_message(None, ESSAY)),
            _section("user (brief only)", SystemPrompts.project_suggestion_message("<brief>")),
            _section("schema", _json(SUGGESTION_SCHEMA)),
        ]),
        "chat": "".join([
            _section("system", SystemPrompts.chat(title="<title>", description=description, memories=MEMORIES,
                                                  has_project=True, has_documents=True)),
            _section("memory follow-up", SystemPrompts.memory_follow_up()),
            _section("context full", CONTEXT_FULL_MESSAGE),
            _section("tools", _json([_tool(update_project_settings_tool().definition),
                                     _tool(save_memory_tool().definition),
                                     *(_tool(tool.definition) for tool in document_tools(lambda: None)),
                                     *_mcp_tools()])),
        ]),
    }
    return texts


def _digest(text: str) -> str:
    return hashlib.sha256(text.encode("utf-8")).hexdigest()[:8]


def fingerprint(texts: dict[str, str]) -> dict[str, Any]:
    """``id`` covers every component; ``components`` tells which task's prompt changed."""
    components = {name: _digest(texts[name]) for name in COMPONENTS}
    return {"id": _digest("\n".join(f"{name}:{components[name]}" for name in COMPONENTS)), "components": components}


def current() -> tuple[dict[str, Any], dict[str, str]]:
    texts = prompt_texts()
    return fingerprint(texts), texts
