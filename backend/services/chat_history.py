"""Stores a project's chat messages and model usage, summarizes it, and clears the chat."""

from datetime import datetime, timezone

from sqlalchemy.exc import SQLAlchemyError

from backend.database import Conversation, Message, ModelCall, ToolCall, db
from backend.services.conversation_service import ConversationService


def utc_from_iso(value: str | None) -> datetime:
    """Parse an event timestamp (ISO 8601, 'Z' allowed) into naive UTC, the DB's convention."""
    if isinstance(value, str):
        try:
            parsed = datetime.fromisoformat(value.replace("Z", "+00:00"))
        except ValueError:
            parsed = None
        if parsed is not None:
            if parsed.tzinfo is not None:
                parsed = parsed.astimezone(timezone.utc).replace(tzinfo=None)
            return parsed
    return datetime.now(timezone.utc).replace(tzinfo=None)


class ChatHistoryService:
    def __init__(self, conversations: ConversationService | None = None):
        self.conversations = conversations or ConversationService()

    def add_message(
        self,
        project_id: int,
        role: str,
        content: str,
        created_at: datetime | None = None,
    ) -> Message:
        conversation = self.conversations.get_or_create_for_project(project_id)
        message = Message(
            conversation_id=conversation.id,
            role=role,
            content=content,
            # Microsecond timestamps keep messages and tool calls in the order they happened.
            created_at=created_at or utc_from_iso(None),
        )
        db.session.add(message)
        self._commit()
        return message

    def add_model_call(
        self,
        project_id: int,
        provider: str,
        model: str,
        prompt_tokens: int | None,
        completion_tokens: int | None,
    ) -> ModelCall:
        conversation = self.conversations.get_or_create_for_project(project_id)
        call = ModelCall(
            conversation_id=conversation.id,
            provider=provider,
            model=model,
            prompt_tokens=prompt_tokens,
            completion_tokens=completion_tokens,
            created_at=utc_from_iso(None),
        )
        db.session.add(call)
        self._commit()
        return call

    def stats(self, project_id: int) -> dict:
        """Token use per model and tool use per model and overall, for the project's chat.

        Replies saved before usage was recorded count as `untracked_replies`, and their tool
        calls are grouped under a model of null.
        """
        conversation_ids = self._conversation_ids(project_id)
        calls = ModelCall.query.filter(ModelCall.conversation_id.in_(conversation_ids)).all() if conversation_ids else []
        tool_calls = (
            ToolCall.query.filter(ToolCall.conversation_id.in_(conversation_ids)).all() if conversation_ids else []
        )
        models: dict[tuple[str | None, str | None], dict] = {}

        def model_entry(provider: str | None, model: str | None) -> dict:
            return models.setdefault((provider, model), {
                "provider": provider, "model": model, "calls": 0,
                "prompt_tokens": 0, "completion_tokens": 0, "total_tokens": 0, "tools": {},
            })

        for call in calls:
            entry = model_entry(call.provider, call.model)
            entry["calls"] += 1
            entry["prompt_tokens"] += call.prompt_tokens or 0
            entry["completion_tokens"] += call.completion_tokens or 0
            entry["total_tokens"] = entry["prompt_tokens"] + entry["completion_tokens"]
        tools: dict[str, int] = {}
        for tool_call in tool_calls:
            tools[tool_call.tool_name] = tools.get(tool_call.tool_name, 0) + 1
            entry = model_entry(tool_call.provider, tool_call.model)
            entry["tools"][tool_call.tool_name] = entry["tools"].get(tool_call.tool_name, 0) + 1

        first_tracked = min((call.created_at for call in calls if call.created_at), default=None)
        untracked = 0
        if conversation_ids:
            replies = Message.query.filter(
                Message.conversation_id.in_(conversation_ids), Message.role == "assistant"
            )
            if first_tracked is not None:
                replies = replies.filter(Message.created_at < first_tracked)
            untracked = replies.count()

        prompt = sum(entry["prompt_tokens"] for entry in models.values())
        completion = sum(entry["completion_tokens"] for entry in models.values())
        ordered = sorted(models.values(), key=lambda entry: (entry["model"] is None, -entry["total_tokens"]))
        return {
            "total_tokens": prompt + completion,
            "prompt_tokens": prompt,
            "completion_tokens": completion,
            "models": ordered,
            "tools": dict(sorted(tools.items(), key=lambda item: (-item[1], item[0]))),
            "untracked_replies": untracked,
        }

    def _conversation_ids(self, project_id: int) -> list[int]:
        return [
            conversation_id
            for (conversation_id,) in db.session.query(Conversation.id).filter_by(project_id=project_id)
        ]

    def timeline(self, project_id: int) -> list[dict]:
        """The project's saved messages and tool calls, oldest first, each tagged with its `kind`."""
        conversation_ids = [
            conversation_id
            for (conversation_id,) in db.session.query(Conversation.id).filter_by(project_id=project_id)
        ]
        if not conversation_ids:
            return []
        messages = Message.query.filter(Message.conversation_id.in_(conversation_ids)).all()
        tool_calls = ToolCall.query.filter(ToolCall.conversation_id.in_(conversation_ids)).all()
        items = [
            (message.created_at, 0, message.id, {"kind": "message", **message.to_dict()})
            for message in messages
        ] + [
            (tool_call.created_at, 1, tool_call.id, {"kind": "tool_call", **tool_call.to_dict()})
            for tool_call in tool_calls
        ]
        items.sort(key=lambda item: (item[0] or datetime.min, item[1], item[2]))
        return [item[3] for item in items]

    def clear(self, project_id: int) -> None:
        """Delete the project's chat: its conversations, messages, and tool calls."""
        conversation_ids = [
            conversation_id
            for (conversation_id,) in db.session.query(Conversation.id).filter_by(project_id=project_id)
        ]
        if conversation_ids:
            # Bulk deletes: explicit, so nothing depends on the ORM's cascade settings.
            ModelCall.query.filter(ModelCall.conversation_id.in_(conversation_ids)).delete(
                synchronize_session=False
            )
            Message.query.filter(Message.conversation_id.in_(conversation_ids)).delete(
                synchronize_session=False
            )
            ToolCall.query.filter(ToolCall.conversation_id.in_(conversation_ids)).delete(
                synchronize_session=False
            )
            Conversation.query.filter(Conversation.id.in_(conversation_ids)).delete(
                synchronize_session=False
            )
        self._commit()
        db.session.expire_all()

    @staticmethod
    def _commit() -> None:
        try:
            db.session.commit()
        except SQLAlchemyError:
            db.session.rollback()
            raise
