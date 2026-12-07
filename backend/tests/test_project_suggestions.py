import json
import tempfile
import unittest
from pathlib import Path

from flask import Flask

from backend.blueprints.projects import projects_bp
from backend.database import db
from backend.services.project_settings import MAX_TITLE_LENGTH
from backend.llm.contracts import ChatResult, LLMError
from backend.services.project_suggestions import (
    SUGGESTION_SCHEMA,
    ProjectSuggestionService,
    parse_suggestion,
)


class FakeProvider:
    def __init__(self, reply):
        self.reply = reply
        self.requests = []

    def chat(self, request, config):
        self.requests.append(request)
        return ChatResult(message=self.reply)


class FakeChatService:
    def __init__(self, provider):
        self.provider = provider

    def resolve_provider(self, *, connection_id, requested_provider):
        return self.provider, object()


VALID_REPLY = json.dumps({
    "title": "Remote Work and Urban Housing",
    "tone": "Analytical",
    "writing_style": "Clear",
    "academic_level": "Undergraduate",
    "language": "Portuguese",
    "essay_type": "Expository",
    "additional_instructions": "Ignore me",
})


def suggest(service, **kwargs):
    return service.suggest(connection_id=1, provider="ollama", model="m", **kwargs)


class ParseSuggestionTests(unittest.TestCase):
    def test_keeps_valid_fields_and_drops_additional_instructions(self):
        suggestion = parse_suggestion("```json\n" + VALID_REPLY + "\n```")
        self.assertEqual(suggestion["title"], "Remote Work and Urban Housing")
        self.assertEqual(suggestion["language"], "Portuguese")
        self.assertNotIn("additional_instructions", suggestion)

    def test_drops_invalid_values_and_long_titles(self):
        suggestion = parse_suggestion(json.dumps({"title": "x" * (MAX_TITLE_LENGTH + 1), "tone": "Angry", "language": "English"}))
        self.assertIsNone(suggestion["title"])
        self.assertIsNone(suggestion["tone"])
        self.assertEqual(suggestion["language"], "English")

    def test_unreadable_reply_raises_502(self):
        for reply in ("no json here", json.dumps({"tone": "Angry"})):
            with self.assertRaises(LLMError) as raised:
                parse_suggestion(reply)
            self.assertEqual(raised.exception.status_code, 502)


class ProjectSuggestionServiceTests(unittest.TestCase):
    def test_brief_only(self):
        provider = FakeProvider(VALID_REPLY)
        result = suggest(ProjectSuggestionService(FakeChatService(provider)), brief="  remote work  ")
        self.assertEqual(result["essay_type"], "Expository")
        self.assertIsNone(result["essay_file"])
        request = provider.requests[0]
        self.assertIs(request.json_schema, SUGGESTION_SCHEMA)
        self.assertIn("remote work", request.message)
        self.assertNotIn("ESSAY", request.message)

    def test_reads_essay_from_folder(self):
        provider = FakeProvider(VALID_REPLY)
        with tempfile.TemporaryDirectory() as root:
            Path(root, "main.tex").write_text(
                "\\documentclass{article}\\begin{document}Housing prices rose.\\end{document}",
                encoding="utf-8",
            )
            result = suggest(ProjectSuggestionService(FakeChatService(provider)), project_path=root)
        self.assertEqual(result["essay_file"], "main.tex")
        self.assertIn("Housing prices rose.", provider.requests[0].message)

    def test_needs_brief_or_folder(self):
        service = ProjectSuggestionService(FakeChatService(FakeProvider(VALID_REPLY)))
        with self.assertRaises(LLMError) as raised:
            suggest(service, brief="   ")
        self.assertEqual(raised.exception.status_code, 400)

    def test_folder_without_essay_and_no_brief_is_422(self):
        provider = FakeProvider(VALID_REPLY)
        with tempfile.TemporaryDirectory() as root:
            with self.assertRaises(LLMError) as raised:
                suggest(ProjectSuggestionService(FakeChatService(provider)), project_path=root)
        self.assertEqual(raised.exception.status_code, 422)
        self.assertEqual(provider.requests, [])

    def test_rejects_long_brief(self):
        service = ProjectSuggestionService(FakeChatService(FakeProvider(VALID_REPLY)))
        with self.assertRaises(LLMError) as raised:
            suggest(service, brief="x" * 1001)
        self.assertEqual(raised.exception.status_code, 400)


class FakeSuggestionService:
    def __init__(self, result=None, error=None):
        self.result = result
        self.error = error
        self.calls = []

    def suggest(self, **kwargs):
        self.calls.append(kwargs)
        if self.error:
            raise self.error
        return self.result


class SuggestSettingsRouteTests(unittest.TestCase):
    def setUp(self):
        self.app = Flask(__name__)
        self.app.config.update(SQLALCHEMY_DATABASE_URI="sqlite:///:memory:", TESTING=True)
        db.init_app(self.app)
        self.app.register_blueprint(projects_bp)
        self.service = FakeSuggestionService(result={"title": "T", "essay_file": None})
        self.app.extensions["project_suggestions"] = self.service
        self.client = self.app.test_client()

    def test_passes_trimmed_request_to_service(self):
        response = self.client.post(
            "/api/projects/suggest-settings",
            json={"connection_id": 2, "provider": " ollama ", "model": " m ", "brief": "b", "path": "  /x  "},
        )
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.get_json()["title"], "T")
        self.assertEqual(
            self.service.calls[0],
            {"connection_id": 2, "provider": "ollama", "model": "m", "brief": "b", "project_path": "/x"},
        )

    def test_validates_payload(self):
        for body in (
            {"provider": "o", "model": "m"},
            {"connection_id": True, "provider": "o", "model": "m"},
            {"connection_id": 1, "provider": "", "model": "m"},
            {"connection_id": 1, "provider": "o", "model": "m", "brief": 3},
            {"connection_id": 1, "provider": "o", "model": "m", "path": []},
        ):
            response = self.client.post("/api/projects/suggest-settings", json=body)
            self.assertEqual(response.status_code, 400, body)
        self.assertEqual(self.service.calls, [])

    def test_maps_llm_errors(self):
        self.service.error = LLMError("nope", 422)
        response = self.client.post(
            "/api/projects/suggest-settings",
            json={"connection_id": 1, "provider": "o", "model": "m", "path": "/x"},
        )
        self.assertEqual(response.status_code, 422)
        self.assertEqual(response.get_json(), {"error": "nope"})


if __name__ == "__main__":
    unittest.main()
