import json
import unittest

from backend.documents.embeddings import NotConfigured
from backend.documents.search import KeywordSearch, SearchHit
from backend.llm.contracts import LLMError
from backend.services.citation_service import CitationService
from backend.services.corroboration_service import CorroborationService, locate_claims
from backend.tests.test_document_index import IndexTestCase


class Reply:
    def __init__(self, message):
        self.message = message


class ScriptedProvider:
    """Answers each chat call with the next scripted reply, a dict sent as JSON."""

    def __init__(self, *replies):
        self.replies = list(replies)
        self.requests = []

    def chat(self, request, _config):
        self.requests.append(request)
        reply = self.replies.pop(0)
        return Reply(reply if isinstance(reply, str) else json.dumps(reply))


class FakeChatService:
    def __init__(self, provider):
        self.provider = provider

    def resolve_provider(self, *, connection_id, requested_provider):
        return self.provider, None


class NoSemantic:
    def search(self, *_args, **_kwargs):
        raise NotConfigured()


class FixedSemantic:
    def __init__(self, hits, coverage=None):
        self.hits = hits
        self.coverage = coverage or {"embedded": 1, "total": 1}

    def search(self, *_args, **_kwargs):
        return self.hits, self.coverage


DRAFT = (
    "Rivers carry sediment to the sea during floods. I think this matters. "
    "Futures markets roll contracts before delivery [4]."
)


class LocateClaimsTests(unittest.TestCase):
    def test_drops_missing_repeated_and_already_cited_claims_and_trailing_punctuation(self):
        spans = locate_claims(DRAFT, [
            {"quote": "Futures markets roll contracts before delivery"},
            {"quote": "Rivers carry sediment to the sea during floods."},
            {"quote": "Rivers carry sediment"},
            {"quote": "not in the draft"},
            "junk",
        ])
        self.assertEqual([DRAFT[start:end] for start, end in spans], ["Rivers carry sediment to the sea during floods"])


class CorroborationTests(IndexTestCase):
    def setUp(self):
        super().setUp()
        self.rivers = self.index(self.add_document(
            self.project, "rivers", "Rivers carry sediment to the sea during floods, the survey found."
        ))
        self.markets = self.index(self.add_document(
            self.project, "markets", "Futures markets roll contracts some days before delivery."
        ))
        self.citations = CitationService()

    def service(self, provider, semantic=None):
        return CorroborationService(
            FakeChatService(provider), semantic or NoSemantic(), KeywordSearch(), self.citations
        )

    def check(self, service, text):
        return service.check(project_id=self.project.id, connection_id=1, provider="ollama", model="m", text=text)

    def test_supported_claim_gets_the_next_citation_number_and_full_passage(self):
        self.citations.add(self.project.id, document_id=self.markets.id, claim="Earlier claim.")
        provider = ScriptedProvider(
            {"claims": [{"quote": "Floods carry river sediment to the sea."}]},
            {"verdict": "supports", "passage": 1, "explanation": "The survey says so."},
        )
        result = self.check(self.service(provider), "Floods carry river sediment to the sea.")
        [finding] = result["findings"]
        self.assertEqual(finding["verdict"], "supports")
        self.assertEqual(finding["document_id"], self.rivers.id)
        self.assertEqual(finding["number"], 2)
        self.assertEqual(finding["quote"], "Floods carry river sediment to the sea")
        self.assertIn("the survey found", finding["passage"])
        self.assertEqual(finding["page"], 1)
        self.assertIn("keywords (no embedding model is set)", result["note"])
        # The judge sees the claim and the numbered passages under a JSON schema.
        self.assertIn("[1]", provider.requests[1].message)
        self.assertEqual(provider.requests[1].json_schema["required"], ["verdict", "passage", "explanation"])

    def test_already_cited_source_keeps_its_number_and_new_sources_count_up(self):
        self.citations.add(self.project.id, document_id=self.rivers.id, claim="Earlier claim.")
        text = "Rivers carry sediment during floods. Futures markets roll contracts before delivery."
        provider = ScriptedProvider(
            {"claims": [{"quote": "Futures markets roll contracts before delivery."},
                        {"quote": "Rivers carry sediment during floods."}]},
            {"verdict": "supports", "passage": 1, "explanation": "Rivers."},
            {"verdict": "supports", "passage": 1, "explanation": "Markets."},
        )
        findings = self.check(self.service(provider), text)["findings"]
        self.assertEqual([(f["document_id"], f["number"]) for f in findings], [(self.rivers.id, 1), (self.markets.id, 2)])

    def test_contradictions_have_no_number_and_unrelated_or_bad_verdicts_are_dropped(self):
        text = "Rivers carry sediment during floods. Futures markets roll contracts. Floods are rare."
        provider = ScriptedProvider(
            {"claims": [{"quote": "Rivers carry sediment during floods."},
                        {"quote": "Futures markets roll contracts."},
                        {"quote": "Floods are rare."}]},
            {"verdict": "contradicts", "passage": 1, "explanation": "Different."},
            {"verdict": "unrelated", "passage": None, "explanation": ""},
            "not json",
        )
        findings = self.check(self.service(provider), text)["findings"]
        self.assertEqual([(f["verdict"], f["number"]) for f in findings], [("contradicts", None)])

    def test_semantic_hits_are_used_and_partial_coverage_noted(self):
        hit = SearchHit(
            chunk_id=self.markets.chunks[0].id, document_id=self.markets.id, filename="markets.md",
            kind="text", page_start=1, page_end=1, char_start=0, score=0.9, snippet="…",
        )
        provider = ScriptedProvider(
            {"claims": [{"quote": "Contracts are rolled ahead of expiry."}]},
            {"verdict": "supports", "passage": 1, "explanation": "Same."},
        )
        service = self.service(provider, FixedSemantic([hit], {"embedded": 1, "total": 2}))
        result = self.check(service, "Contracts are rolled ahead of expiry.")
        self.assertEqual(result["findings"][0]["passage"], "Futures markets roll contracts some days before delivery.")
        self.assertIn("Only 1 of 2 passages", result["note"])

    def test_unreadable_claims_list_is_an_error_and_empty_drafts_skip_the_model(self):
        with self.assertRaises(LLMError) as caught:
            self.check(self.service(ScriptedProvider("no idea")), "Some claim.")
        self.assertEqual(caught.exception.status_code, 502)
        provider = ScriptedProvider()
        self.assertEqual(self.check(self.service(provider), "  ")["findings"], [])
        self.assertEqual(provider.requests, [])


class FakeCorroboration:
    def __init__(self):
        self.calls = []

    def check(self, **kwargs):
        self.calls.append(kwargs)
        return {"findings": [], "claims_checked": 0, "note": None}


class CitationRouteTests(IndexTestCase):
    @classmethod
    def setUpClass(cls):
        super().setUpClass()
        from backend.blueprints.projects import projects_bp

        cls.app.register_blueprint(projects_bp)

    def setUp(self):
        super().setUp()
        self.corroboration = FakeCorroboration()
        self.app.extensions["corroboration_service"] = self.corroboration
        self.app.extensions["citation_service"] = CitationService()
        self.client = self.app.test_client()
        self.base = f"/api/projects/{self.project.id}"

    def test_corroborate_validates_and_needs_ready_sources(self):
        body = {"connection_id": 1, "provider": "ollama", "model": "m", "text": "A claim."}
        self.assertEqual(self.client.post(f"{self.base}/corroborate", json={**body, "model": " "}).status_code, 400)
        self.assertEqual(self.client.post(f"{self.base}/corroborate", json=body).status_code, 409)
        self.index(self.add_document(self.project, "paper", "Some text."))
        response = self.client.post(f"{self.base}/corroborate", json=body)
        self.assertEqual(response.status_code, 200)
        self.assertEqual(self.corroboration.calls[0]["project_id"], self.project.id)
        self.assertEqual(self.client.post("/api/projects/999/corroborate", json=body).status_code, 404)

    def test_create_list_and_delete_citations(self):
        paper = self.index(self.add_document(self.project, "paper", "Some text."))
        created = self.client.post(
            f"{self.base}/citations", json={"document_id": paper.id, "claim": "A claim.", "page": 2}
        )
        self.assertEqual(created.status_code, 201)
        self.assertEqual(created.get_json()["number"], 1)
        self.assertEqual(self.client.post(f"{self.base}/citations", json={"claim": "x"}).status_code, 400)
        listed = self.client.get(f"{self.base}/citations").get_json()["citations"]
        self.assertEqual([(row["claim"], row["page"]) for row in listed], [("A claim.", 2)])
        citation_id = created.get_json()["id"]
        self.assertEqual(self.client.delete(f"{self.base}/citations/{citation_id}").status_code, 204)
        self.assertEqual(self.client.delete(f"{self.base}/citations/{citation_id}").status_code, 404)

    def test_import_needs_a_project_folder(self):
        response = self.client.post(f"{self.base}/citations/import-essay")
        self.assertEqual(response.status_code, 409)
