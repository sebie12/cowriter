from dataclasses import dataclass, field
from collections.abc import Iterator
from typing import Any, Mapping, Protocol


class LLMError(Exception):
    def __init__(self, message: str, status_code: int = 400):
        super().__init__(message)
        self.message = message
        self.status_code = status_code


@dataclass(frozen=True)
class ChatRequest:
    connection_id: int
    provider: str
    model: str
    message: str
    system_prompt: str | None = None
    history: tuple[dict[str, str], ...] = ()
    project_id: int | None = None
    # When set, providers constrain the final answer to JSON (matching this schema where supported).
    json_schema: dict[str, Any] | None = field(default=None, hash=False, compare=False)
    # Context window to request from providers that let callers size it (Ollama's num_ctx).
    context_tokens: int | None = None

    def model_messages(self) -> list[dict[str, str]]:
        # Plain content: providers apply the model's own chat template.
        messages = [
            {"role": history_message["role"], "content": history_message["content"]}
            for history_message in self.history
        ]
        messages.append({"role": "user", "content": self.message})
        return messages


@dataclass(frozen=True)
class ModelDescription:
    """A model a connection offers, with what the provider says it can do."""

    id: str
    # Provider-reported abilities, e.g. ("completion", "tools", "vision"); None when the provider doesn't say.
    capabilities: tuple[str, ...] | None = None
    # e.g. "4.2B"; None when unknown.
    parameter_size: str | None = None


@dataclass(frozen=True)
class ChatResult:
    message: str


@dataclass(frozen=True)
class ToolDefinition:
    name: str
    description: str
    input_schema: dict[str, Any]

    def model_payload(self) -> dict[str, Any]:
        return {
            "type": "function",
            "function": {
                "name": self.name,
                "description": self.description,
                "parameters": self.input_schema,
            },
        }


@dataclass(frozen=True)
class ToolCall:
    id: str
    name: str
    arguments: dict[str, Any]


@dataclass(frozen=True)
class ModelTurn:
    content: str
    tool_calls: tuple[ToolCall, ...] = ()


@dataclass(frozen=True)
class ProviderConfig:
    endpoint_url: str | None = None
    credentials: Mapping[str, str] = field(default_factory=dict, repr=False)


class LLMProvider(Protocol):
    provider_ids: set[str]
    credential_fields: tuple[str, ...]

    def chat(self, request: ChatRequest, config: ProviderConfig) -> ChatResult:
        ...

    def stream_chat(self, request: ChatRequest, config: ProviderConfig) -> Iterator[str]:
        ...

    def complete_chat(
        self,
        request: ChatRequest,
        config: ProviderConfig,
        messages: list[dict[str, Any]],
        tools: tuple[ToolDefinition, ...],
    ) -> ModelTurn:
        ...

    def list_models(self, config: ProviderConfig) -> list[str]:
        ...

    def context_window(self, config: ProviderConfig, model: str) -> int | None:
        """Tokens the model can take in one request, or None if unknown."""
        ...


class EmbeddingProvider(Protocol):
    """Providers that can also turn text into vectors (for semantic document search)."""

    def list_embedding_models(self, config: ProviderConfig) -> list[str]:
        ...

    def embed(self, config: ProviderConfig, model: str, texts: list[str]) -> list[list[float]]:
        """One vector per text, in order. Texts longer than the model's input are truncated."""
        ...
