import ipaddress
import json
import os
import re
from collections.abc import Iterator
from typing import Any
from urllib.parse import urlsplit

import ollama

from backend.auth.connections import ProviderConnectionError, ProviderConnectionResult, ProviderConnector
from backend.llm.usage import Stopwatch, ollama_usage, report_usage
from backend.llm import (
    ChatRequest,
    ChatResult,
    LLMError,
    ModelDescription,
    ModelTurn,
    ProviderConfig,
    ToolCall,
    ToolDefinition,
)

DEFAULT_OLLAMA_SERVER_URL = "http://127.0.0.1:11434"
# Ollama runs models with this context unless the Modelfile sets num_ctx.
DEFAULT_OLLAMA_CONTEXT = 4096


def normalize_ollama_server_url(value: str) -> str:
    if not isinstance(value, str) or not value.strip():
        raise ProviderConnectionError("server_url is required for Ollama.")

    try:
        parsed = urlsplit(value.strip())
        port = parsed.port
    except ValueError as error:
        raise ProviderConnectionError("server_url is not a valid URL.") from error

    if parsed.scheme not in {"http", "https"}:
        raise ProviderConnectionError("Ollama server URL must use HTTP or HTTPS.")
    if parsed.username or parsed.password:
        raise ProviderConnectionError("Ollama server URL must not include credentials.")
    if parsed.query or parsed.fragment or parsed.path not in {"", "/"}:
        raise ProviderConnectionError("Ollama server URL must not include a path, query, or fragment.")

    hostname = parsed.hostname
    if not hostname:
        raise ProviderConnectionError("Ollama server URL must include a host.")

    if hostname.lower() == "localhost":
        hostname = "127.0.0.1"
    else:
        try:
            address = ipaddress.ip_address(hostname)
        except ValueError as error:
            raise ProviderConnectionError("Ollama server must run on this computer.") from error
        if not address.is_loopback:
            raise ProviderConnectionError("Ollama server must run on this computer.")

    formatted_host = f"[{hostname}]" if ":" in hostname else hostname
    port_suffix = f":{port}" if port is not None else ""
    return f"{parsed.scheme}://{formatted_host}{port_suffix}"


def _context_options(request: ChatRequest) -> dict[str, Any]:
    if request.context_tokens is None:
        return {}
    return {"options": {"num_ctx": request.context_tokens}}


class OllamaProvider:
    provider_ids = {"ollama"}
    credential_fields = ()

    def __init__(self, client_factory=ollama.Client):
        self.client_factory = client_factory

    def validate_connection(self, server_url: str) -> str:
        normalized_url = normalize_ollama_server_url(server_url)

        try:
            with self.client_factory(
                host=normalized_url,
                timeout=5.0,
                follow_redirects=False,
                trust_env=False,
            ) as client:
                client.list()
        except ollama.ResponseError as error:
            raise ProviderConnectionError("The configured Ollama server returned an unexpected response.", 502) from error
        except ConnectionError as error:
            raise ProviderConnectionError("Could not connect to Ollama at the configured server URL.", 502) from error
        except Exception as error:
            raise ProviderConnectionError("Could not connect to Ollama at the configured server URL.", 502) from error

        return normalized_url

    def create_connection(
        self,
        *,
        provider_id: str,
        provider_name: str,
        auth_method: str,
        payload: dict[str, Any],
    ) -> ProviderConnectionResult:
        server_url = payload.get("server_url", os.environ.get("OLLAMA_HOST", DEFAULT_OLLAMA_SERVER_URL))
        if isinstance(server_url, str) and "://" not in server_url:
            server_url = f"http://{server_url}"
        normalized_url = self.validate_connection(server_url)

        account_label = payload.get("account_label")
        if account_label is not None and not isinstance(account_label, str):
            raise ProviderConnectionError("account_label must be a string.")
        if not account_label or not account_label.strip():
            account_label = f"{provider_name} at {urlsplit(normalized_url).netloc}"

        return ProviderConnectionResult(
            provider_id=provider_id,
            auth_method=auth_method,
            account_id=f"{provider_id}-local",
            account_label=account_label.strip(),
            credentials={},
            endpoint_url=normalized_url,
        )

    def list_models(self, config: ProviderConfig) -> list[str]:
        return [model.id for model in self.describe_models(config)]

    def describe_models(self, config: ProviderConfig) -> list[ModelDescription]:
        """The chat models with Ollama's capabilities and size, so the app can tell a model that
        can use tools (which the chat and proofreading need) from, say, an OCR model."""
        if not config.endpoint_url:
            raise LLMError("Ollama server is not configured.", 409)

        models = self._list_models(config.endpoint_url)
        # Embedding-only models (no "completion" capability) can't chat; leave them out.
        chat_models = []
        try:
            with self._client(config, 5.0) as client:
                for model in models:
                    try:
                        shown = client.show(model)
                    except Exception:
                        chat_models.append(ModelDescription(model))
                        continue
                    capabilities = getattr(shown, "capabilities", None)
                    if capabilities is not None and "embedding" in capabilities and "completion" not in capabilities:
                        continue
                    details = getattr(shown, "details", None)
                    chat_models.append(ModelDescription(
                        model,
                        tuple(capabilities) if capabilities is not None else None,
                        getattr(details, "parameter_size", None) or None,
                    ))
        except LLMError:
            raise
        except Exception:
            return [ModelDescription(model) for model in models]
        return chat_models

    def _list_models(self, endpoint_url: str) -> list[str]:
        try:
            normalized_url = normalize_ollama_server_url(endpoint_url)
        except ProviderConnectionError as error:
            raise LLMError(error.message, error.status_code) from error

        try:
            with self.client_factory(
                host=normalized_url,
                timeout=5.0,
                follow_redirects=False,
                trust_env=False,
            ) as client:
                response: ollama.ListResponse = client.list()
        except ollama.ResponseError as error:
            raise LLMError("The configured Ollama server could not list its models.", 502) from error
        except ConnectionError as error:
            raise LLMError("Could not connect to Ollama at the configured server URL.", 502) from error
        except Exception as error:
            raise LLMError("Could not retrieve models from Ollama.", 502) from error

        return sorted(
            {
                item.model.strip()
                for item in response.models
                if isinstance(item.model, str) and item.model.strip()
            },
            key=str.casefold,
        )

    def _client(self, config: ProviderConfig, timeout: float):
        try:
            normalized_url = normalize_ollama_server_url(config.endpoint_url or "")
        except ProviderConnectionError as error:
            raise LLMError(error.message, error.status_code) from error
        return self.client_factory(
            host=normalized_url, timeout=timeout, follow_redirects=False, trust_env=False
        )

    def list_embedding_models(self, config: ProviderConfig) -> list[str]:
        if not config.endpoint_url:
            raise LLMError("Ollama server is not configured.", 409)
        models = self._list_models(config.endpoint_url)
        embedding = []
        try:
            with self._client(config, 5.0) as client:
                for model in models:
                    try:
                        capabilities = client.show(model).capabilities or []
                    except ollama.ResponseError:
                        continue
                    if "embedding" in capabilities:
                        embedding.append(model)
        except LLMError:
            raise
        except Exception as error:
            raise LLMError("Could not retrieve models from Ollama.", 502) from error
        return embedding

    def embed(self, config: ProviderConfig, model: str, texts: list[str]) -> list[list[float]]:
        if not texts:
            return []
        try:
            # Generous timeout: the first call loads the model.
            with self._client(config, 300.0) as client:
                response = client.embed(model=model, input=list(texts), truncate=True)
        except LLMError:
            raise
        except ollama.ResponseError as error:
            if error.status_code == 404:
                raise LLMError(f"The embedding model {model} is not installed in Ollama.", 404) from error
            raise LLMError(f"Ollama could not embed with {model}: {error.error}", 502) from error
        except ConnectionError as error:
            raise LLMError("Could not connect to Ollama at the configured server URL.", 502) from error
        except Exception as error:
            raise LLMError(f"Ollama could not embed with {model}.", 502) from error
        vectors = [list(vector) for vector in response.embeddings]
        if len(vectors) != len(texts):
            raise LLMError("Ollama returned the wrong number of embeddings.", 502)
        return vectors

    def context_window(self, config: ProviderConfig, model: str) -> int:
        try:
            normalized_url = normalize_ollama_server_url(config.endpoint_url or "")
            with self.client_factory(
                host=normalized_url,
                timeout=5.0,
                follow_redirects=False,
                trust_env=False,
            ) as client:
                response = client.show(model)
        except Exception:
            return DEFAULT_OLLAMA_CONTEXT

        match = re.search(r"^num_ctx\s+(\d+)", response.parameters or "", re.MULTILINE)
        if match:
            return int(match.group(1))
        trained_lengths = [
            value
            for key, value in (response.modelinfo or {}).items()
            if key.endswith(".context_length") and isinstance(value, int) and value > 0
        ]
        if trained_lengths:
            return min(trained_lengths[0], DEFAULT_OLLAMA_CONTEXT)
        return DEFAULT_OLLAMA_CONTEXT

    def chat(
        self,
        request: ChatRequest,
        config: ProviderConfig,
    ) -> ChatResult:
        return ChatResult(message="".join(self.stream_chat(request, config)))

    def stream_chat(
        self,
        request: ChatRequest,
        config: ProviderConfig,
    ) -> Iterator[str]:
        if not config.endpoint_url:
            raise LLMError("Ollama server is not configured.", 409)

        try:
            normalized_url = normalize_ollama_server_url(config.endpoint_url)
        except ProviderConnectionError as error:
            raise LLMError(error.message, error.status_code) from error

        messages = []
        if request.system_prompt:
            messages.append({"role": "system", "content": request.system_prompt})
        messages.extend(request.model_messages())

        stopwatch = Stopwatch()
        try:
            with self.client_factory(
                host=normalized_url,
                timeout=120.0,
                follow_redirects=False,
                trust_env=False,
            ) as client:
                response = client.chat(
                    model=request.model,
                    messages=messages,
                    stream=True,
                    **({"format": request.json_schema} if request.json_schema else {}),
                    **_context_options(request),
                )
                has_content = False
                last_chunk = None
                thinking_chunks = 0
                for chunk in response:
                    last_chunk = chunk
                    thinking_chunks += bool(getattr(chunk.message, "thinking", None))
                    content = chunk.message.content
                    if isinstance(content, str) and content:
                        if content.strip():
                            has_content = True
                            stopwatch.first_token()
                        yield content
        except ollama.ResponseError as error:
            if error.status_code == 404:
                raise LLMError("The selected Ollama model is not installed.", 404) from error
            raise LLMError("Ollama could not complete the chat request.", 502) from error
        except ConnectionError as error:
            raise LLMError("Could not connect to Ollama at the configured server URL.", 502) from error
        except Exception as error:
            raise LLMError("Could not communicate with Ollama.", 502) from error

        if not has_content:
            raise LLMError("Ollama returned an empty response.", 502)
        # The final chunk carries Ollama's token counts and timings.
        report_usage(ollama_usage(
            last_chunk, model=request.model, kind="stream", stopwatch=stopwatch,
            thinking_chunks=thinking_chunks,
        ))

    def complete_chat(
        self,
        request: ChatRequest,
        config: ProviderConfig,
        messages: list[dict[str, Any]],
        tools: tuple[ToolDefinition, ...],
    ) -> ModelTurn:
        if not config.endpoint_url:
            raise LLMError("Ollama server is not configured.", 409)
        try:
            normalized_url = normalize_ollama_server_url(config.endpoint_url)
        except ProviderConnectionError as error:
            raise LLMError(error.message, error.status_code) from error

        ollama_messages = []
        for message in messages:
            converted = dict(message)
            if converted.get("tool_calls"):
                converted["tool_calls"] = [
                    {
                        "function": {
                            "name": call["function"]["name"],
                            "arguments": json.loads(call["function"]["arguments"]),
                        }
                    }
                    for call in converted["tool_calls"]
                ]
            converted.pop("tool_call_id", None)
            ollama_messages.append(converted)

        stopwatch = Stopwatch()
        try:
            with self.client_factory(
                host=normalized_url,
                timeout=120.0,
                follow_redirects=False,
                trust_env=False,
            ) as client:
                response = client.chat(
                    model=request.model,
                    messages=ollama_messages,
                    tools=[tool.model_payload() for tool in tools],
                    stream=False,
                    # A format grammar would stop the model from emitting tool calls.
                    **({"format": request.json_schema} if request.json_schema and not tools else {}),
                    **_context_options(request),
                )
        except ollama.ResponseError as error:
            if error.status_code == 404:
                raise LLMError("The selected Ollama model is not installed.", 404) from error
            raise LLMError("Ollama could not complete the chat request.", 502) from error
        except ConnectionError as error:
            raise LLMError("Could not connect to Ollama at the configured server URL.", 502) from error
        except Exception as error:
            raise LLMError("Could not communicate with Ollama.", 502) from error

        tool_calls = tuple(
            ToolCall(
                id=f"ollama-{index}",
                name=call.function.name,
                arguments=dict(call.function.arguments),
            )
            for index, call in enumerate(response.message.tool_calls or ())
        )
        content = response.message.content or ""
        if not content.strip() and not tool_calls:
            raise LLMError("Ollama returned an empty response.", 502)
        report_usage(ollama_usage(response, model=request.model, kind="complete", stopwatch=stopwatch))
        return ModelTurn(content=content, tool_calls=tool_calls)


class OllamaConnector(ProviderConnector):
    provider_ids = {"ollama"}
    auth_methods = {"local"}

    def __init__(self, provider: OllamaProvider | None = None):
        self.provider = provider or OllamaProvider()

    def connect(
        self,
        *,
        provider_id: str,
        provider_name: str,
        auth_method: str,
        payload: dict[str, Any],
    ) -> ProviderConnectionResult:
        return self.provider.create_connection(
            provider_id=provider_id,
            provider_name=provider_name,
            auth_method=auth_method,
            payload=payload,
        )
