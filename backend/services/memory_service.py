"""Project memories: facts the chat model saves about a project and sees in its prompt."""

from typing import Any

from sqlalchemy import func
from sqlalchemy.exc import IntegrityError

from backend.database import Memory, Project, db
from backend.llm.contracts import ToolDefinition
from backend.services.chat_service import LocalTool


MAX_TOPIC_LENGTH = 100
MAX_CONTENT_LENGTH = 1000
# Character budget for the memories placed in the system prompt; the newest are kept.
PROMPT_MEMORY_CHARS = 4000


class MemoryConflict(ValueError):
    """Another memory of the project already uses the topic."""


def parse_topic(topic: Any) -> str:
    if not isinstance(topic, str) or not topic.strip():
        raise ValueError("topic is required.")
    topic = " ".join(topic.split())
    if len(topic) > MAX_TOPIC_LENGTH:
        raise ValueError(f"topic must be {MAX_TOPIC_LENGTH} characters or fewer.")
    return topic


def parse_content(content: Any) -> str:
    if not isinstance(content, str) or not content.strip():
        raise ValueError("content is required.")
    content = content.strip()
    if len(content) > MAX_CONTENT_LENGTH:
        raise ValueError(f"content must be {MAX_CONTENT_LENGTH} characters or fewer.")
    return content


def parse_hidden(hidden: Any) -> bool:
    if not isinstance(hidden, bool):
        raise ValueError("hidden must be a boolean.")
    return hidden


class MemoryService:
    def for_project(self, project_id: int) -> list[Memory]:
        return (
            Memory.query.filter_by(project_id=project_id)
            .order_by(Memory.created_at, Memory.id)
            .all()
        )

    def get(self, project_id: int, memory_id: int) -> Memory | None:
        memory = db.session.get(Memory, memory_id)
        if memory is None or memory.project_id != project_id:
            return None
        return memory

    def create(
        self, project_id: int, topic: Any, content: Any, hidden: Any = False
    ) -> Memory:
        memory = Memory(
            project_id=project_id,
            topic=parse_topic(topic),
            content=parse_content(content),
            hidden=parse_hidden(hidden),
        )
        if self._find_by_topic(project_id, memory.topic) is not None:
            raise MemoryConflict("A memory with this topic already exists.")
        db.session.add(memory)
        self._commit()
        return memory

    def update(self, memory: Memory, changes: dict[str, Any]) -> Memory:
        """Apply a partial update of topic, content and/or hidden."""
        if not isinstance(changes, dict) or not changes:
            raise ValueError("Give at least one field to change.")
        unknown = set(changes) - {"topic", "content", "hidden"}
        if unknown:
            raise ValueError(f"Unknown field: {', '.join(sorted(unknown))}.")

        # Validate everything before touching the memory so a rejected value changes nothing.
        topic = parse_topic(changes["topic"]) if "topic" in changes else None
        content = parse_content(changes["content"]) if "content" in changes else None
        hidden = parse_hidden(changes["hidden"]) if "hidden" in changes else None
        if topic is not None:
            existing = self._find_by_topic(memory.project_id, topic)
            if existing is not None and existing.id != memory.id:
                raise MemoryConflict("A memory with this topic already exists.")
            memory.topic = topic
        if content is not None:
            memory.content = content
        if hidden is not None:
            memory.hidden = hidden
        self._commit()
        return memory

    def delete(self, memory: Memory) -> None:
        db.session.delete(memory)
        db.session.commit()

    def save(self, project_id: int, topic: Any, content: Any) -> Memory:
        """Create the memory, or overwrite the one with the same topic (ignoring case).

        An overwritten memory keeps its hidden flag: hiding is the user's choice.
        """
        if db.session.get(Project, project_id) is None:
            raise ValueError("Project not found.")
        topic = parse_topic(topic)
        content = parse_content(content)
        memory = self._find_by_topic(project_id, topic)
        if memory is None:
            memory = Memory(project_id=project_id, topic=topic, content=content, hidden=False)
            db.session.add(memory)
        else:
            memory.topic = topic
            memory.content = content
        self._commit()
        return memory

    def prompt_memories(self, project_id: int) -> list[dict[str, str]]:
        """The visible memories that fit the prompt budget, oldest first."""
        memories = (
            Memory.query.filter_by(project_id=project_id, hidden=False)
            .order_by(Memory.updated_at.desc(), Memory.id.desc())
            .all()
        )
        kept: list[dict[str, str]] = []
        used = 0
        for memory in memories:
            size = len(memory.topic) + len(memory.content) + 4
            if used + size > PROMPT_MEMORY_CHARS:
                break
            kept.append({"topic": memory.topic, "content": memory.content})
            used += size
        return list(reversed(kept))

    @staticmethod
    def _find_by_topic(project_id: int, topic: str) -> Memory | None:
        return Memory.query.filter(
            Memory.project_id == project_id,
            func.lower(Memory.topic) == topic.lower(),
        ).first()

    @staticmethod
    def _commit() -> None:
        try:
            db.session.commit()
        except IntegrityError as error:
            db.session.rollback()
            raise MemoryConflict("A memory with this topic already exists.") from error


SAVE_MEMORY_TOOL = "save_memory"


def save_memory(project_id: int, arguments: dict[str, Any]) -> dict[str, Any]:
    if not isinstance(arguments, dict):
        raise ValueError("Give a topic and content.")
    unknown = set(arguments) - {"topic", "content"}
    if unknown:
        raise ValueError(f"Unknown argument: {', '.join(sorted(unknown))}.")
    memory = MemoryService().save(project_id, arguments.get("topic"), arguments.get("content"))
    return {"id": memory.id, "topic": memory.topic, "content": memory.content}


def save_memory_tool() -> LocalTool:
    """The chat tool that lets the model remember a fact about the open project."""
    return LocalTool(
        definition=ToolDefinition(
            name=SAVE_MEMORY_TOOL,
            description=(
                "Remember a lasting fact about this project that you discovered, so you don't "
                "have to look it up again in later chats (for example which file is the essay, "
                "what the essay is about, or a preference the user stated). Call it before you "
                "answer the user, right after you find the fact. Saving a topic that already "
                "exists replaces its content. Returns the saved memory."
            ),
            input_schema={
                "type": "object",
                "properties": {
                    "topic": {
                        "type": "string",
                        "description": (
                            f"A short label for the fact, at most {MAX_TOPIC_LENGTH} "
                            'characters, e.g. "essay file".'
                        ),
                    },
                    "content": {
                        "type": "string",
                        "description": (
                            f"What to remember, at most {MAX_CONTENT_LENGTH} characters, "
                            'e.g. "The essay is main.tex in the project root."'
                        ),
                    },
                },
                "required": ["topic", "content"],
                "additionalProperties": False,
            },
        ),
        run=save_memory,
    )
