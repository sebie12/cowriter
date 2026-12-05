import unittest
from types import SimpleNamespace

import ollama

from backend.auth.providers.Ollama import OllamaProvider
from backend.auth.providers.Openai import OpenAIProvider
from backend.llm import ChatRequest, ProviderConfig
from backend.llm.usage import listen, report_usage, Usage
from backend.tests.test_ollama import FakeClient
from backend.tests.test_openai import FakeOpenAIClient


OLLAMA = ProviderConfig(endpoint_url="http://127.0.0.1:11434")
REQUEST = ChatRequest(1, "ollama", "qwen3:8b", "Hello")


class OllamaUsageTests(unittest.TestCase):
    def test_streamed_chat_reports_counts_and_server_timings(self):
        chunks = [
            ollama.ChatResponse(message=ollama.Message(role="assistant", content="Hi")),
            ollama.ChatResponse(
                message=ollama.Message(role="assistant", content=" there"),
                done=True, prompt_eval_count=120, eval_count=30, total_duration=13_900_000_000,
                prompt_eval_duration=400_000_000, eval_duration=1_500_000_000, load_duration=2_000_000_000,
            ),
        ]
        # Thinking arrives first and isn't in Ollama's eval counters, only in the total.
        chunks.insert(0, ollama.ChatResponse(message=ollama.Message(role="assistant", content="", thinking="Hmm")))
        provider = OllamaProvider(client_factory=lambda **options: FakeClient(chat_response=chunks, **options))
        seen = []
        with listen(seen.append):
            self.assertEqual("".join(provider.stream_chat(REQUEST, OLLAMA)), "Hi there")
        [usage] = seen
        self.assertEqual((usage.prompt_tokens, usage.completion_tokens), (120, 30))
        self.assertEqual((usage.prompt_seconds, usage.generation_seconds, usage.load_seconds), (0.4, 1.5, 2.0))
        self.assertEqual(usage.kind, "stream")
        self.assertEqual((usage.thinking_seconds, usage.thinking_tokens), (10.0, 1))
        self.assertIsNotNone(usage.first_token_seconds)

    def test_tool_turn_reports_usage(self):
        response = ollama.ChatResponse(
            message=ollama.Message(role="assistant", content="Done"),
            prompt_eval_count=50, eval_count=5,
        )
        provider = OllamaProvider(client_factory=lambda **options: FakeClient(chat_response=response, **options))
        seen = []
        with listen(seen.append):
            provider.complete_chat(REQUEST, OLLAMA, [{"role": "user", "content": "Hello"}], ())
        self.assertEqual((seen[0].kind, seen[0].prompt_tokens, seen[0].completion_tokens), ("complete", 50, 5))
        self.assertIsNone(seen[0].prompt_seconds)


class OpenAIUsageTests(unittest.TestCase):
    def test_stream_reads_usage_from_the_final_chunk(self):
        client = FakeOpenAIClient(api_key="k")
        client.chat_response = iter([
            SimpleNamespace(choices=[SimpleNamespace(delta=SimpleNamespace(content="Hi"))], usage=None),
            SimpleNamespace(choices=[], usage=SimpleNamespace(
                prompt_tokens=10, completion_tokens=4,
                completion_tokens_details=SimpleNamespace(reasoning_tokens=2),
            )),
        ])
        provider = OpenAIProvider(client_factory=lambda **options: client)
        seen = []
        with listen(seen.append):
            "".join(provider.stream_chat(ChatRequest(1, "openai", "gpt-test", "Hello"), ProviderConfig(credentials={"api_key": "k"})))
        self.assertEqual((seen[0].prompt_tokens, seen[0].completion_tokens, seen[0].reasoning_tokens), (10, 4, 2))


class ListenerTests(unittest.TestCase):
    def test_a_failing_listener_does_not_break_the_call_and_is_removed_after(self):
        def broken(_usage):
            raise RuntimeError("boom")

        with listen(broken), self.assertLogs("backend.llm.usage", level="ERROR"):
            report_usage(Usage(provider="x", model="m", kind="stream", seconds=1.0))
        seen = []
        report_usage(Usage(provider="x", model="m", kind="stream", seconds=1.0))
        self.assertEqual(seen, [])


if __name__ == "__main__":
    unittest.main()
