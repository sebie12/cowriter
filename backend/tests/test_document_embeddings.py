import re
import zlib

from backend.database import AuthMethod, ChunkEmbedding, DocumentChunk, Project, ProviderConnection, db
from backend.documents.embeddings import (
    Embedder,
    EmbeddingIndexer,
    EmbeddingModel,
    NotConfigured,
    SemanticSearch,
    delete_other_models,
    document_input,
    model_key,
    prompts_for,
    query_input,
)
from backend.llm.contracts import LLMError
from backend.services.document_tools import (
    SEARCH_DOCUMENTS_TOOL,
    document_tools,
    has_semantic_search,
)
from backend.tests.test_document_index import IndexTestCase

DIMENSIONS = 64


class FakeEmbeddingProvider:
    """Hashed bag of words: cosine similarity follows shared words."""

    def __init__(self, fail_with=None):
        self.fail_with = fail_with
        self.calls = []

    def list_embedding_models(self, _config):
        return ["fake-embed"]

    def embed(self, _config, model, texts):
        self.calls.append((model, list(texts)))
        if self.fail_with:
            raise self.fail_with
        vectors = []
        for text in texts:
            vector = [0.0] * DIMENSIONS
            for word in re.findall(r"\w+", text.casefold()):
                vector[zlib.crc32(word.encode()) % DIMENSIONS] += 1.0
            vectors.append(vector)
        return vectors


class EmbeddingTestCase(IndexTestCase):
    def setUp(self):
        super().setUp()
        method = AuthMethod(method_name="server_url")
        self.connection = ProviderConnection(
            provider="ollama", account_id="ollama-local", account_label="Ollama",
            status="connected", auth_method=method,
        )
        db.session.add_all([method, self.connection])
        db.session.commit()
        self.provider = FakeEmbeddingProvider()
        self.embedder = Embedder(lambda _connection_id: ("ollama", self.provider, None))
        self.rivers = self.index(self.add_document(
            self.project, "rivers", "Rivers carry sediment to the sea during floods."
        ))
        self.markets = self.index(self.add_document(
            self.project, "markets", "Futures markets roll contracts before delivery."
        ))
        self.index(self.add_document(self.other_project, "elsewhere", "Rivers and floods elsewhere."))

    def use_model(self, project, model="fake-embed"):
        project.embedding_connection_id = self.connection.id
        project.embedding_model = model
        db.session.commit()

    def embed(self, project):
        indexer = EmbeddingIndexer(self.app, self.embedder, batch_size=1)
        indexer.embed_project(project.id)
        db.session.expire_all()
        return indexer


class PromptTests(EmbeddingTestCase):
    def test_models_get_the_instructions_they_were_trained_with(self):
        self.assertTrue(query_input("qwen3-embedding:0.6b", "Q?").startswith("Instruct: "))
        self.assertEqual(query_input("embeddinggemma:latest", "Q?"), "task: search result | query: Q?")
        self.assertEqual(
            document_input("embeddinggemma", r"Value \(0.45 \pm 0.01\)", "paper.pdf"),
            "title: paper.pdf | text: Value 0.45 ± 0.01",
        )
        self.assertEqual(prompts_for("text-embedding-3-small").query, "{text}")


class EmbeddingIndexerTests(EmbeddingTestCase):
    def test_embeds_every_chunk_of_the_project_once(self):
        self.use_model(self.project)

        indexer = self.embed(self.project)
        self.embed(self.project)

        self.assertEqual(ChunkEmbedding.query.count(), 2)
        self.assertEqual(
            {row.model_key for row in ChunkEmbedding.query}, {model_key(self.connection.id, "fake-embed")}
        )
        self.assertEqual(len(self.provider.calls), 2)  # nothing left the second time
        status = indexer.status(self.project.id)
        self.assertEqual(
            (status["state"], status["embedded"], status["total"], status["model"]),
            ("ready", 2, 2, "fake-embed"),
        )

    def test_documents_still_being_read_keep_it_embedding(self):
        self.use_model(self.project)
        indexer = self.embed(self.project)
        self.add_document(self.project, "late", "Still being read.", status="extracting")

        status = indexer.status(self.project.id)

        self.assertEqual((status["state"], status["embedded"], status["total"]), ("embedding", 2, 2))

    def test_without_a_model_nothing_is_embedded(self):
        indexer = self.embed(self.project)

        self.assertEqual(ChunkEmbedding.query.count(), 0)
        self.assertEqual(indexer.status(self.project.id)["state"], "off")

    def test_a_provider_error_is_reported_and_cleared_by_a_retry(self):
        self.use_model(self.project)
        self.provider.fail_with = LLMError("The embedding model fake-embed is not installed in Ollama.", 404)

        indexer = self.embed(self.project)
        status = indexer.status(self.project.id)

        self.assertEqual(status["state"], "failed")
        self.assertIn("not installed", status["error"])
        self.provider.fail_with = None
        indexer.enqueue(self.project.id)
        self.assertTrue(indexer.wait(timeout=30))
        self.assertEqual(indexer.status(self.project.id)["state"], "ready")

    def test_reindexing_a_document_drops_its_old_vectors(self):
        self.use_model(self.project)
        self.embed(self.project)

        self.index(self.rivers)

        chunk_ids = {chunk.id for chunk in DocumentChunk.query}
        self.assertTrue(all(row.chunk_id in chunk_ids for row in ChunkEmbedding.query))
        self.assertEqual(ChunkEmbedding.query.count(), 1)

    def test_switching_models_keeps_only_the_new_models_vectors(self):
        self.use_model(self.project)
        self.embed(self.project)

        self.use_model(self.project, model="other-embed")
        delete_other_models(self.project.id, keep=model_key(self.connection.id, "other-embed"))
        db.session.commit()
        self.embed(self.project)

        self.assertEqual(
            {row.model_key for row in ChunkEmbedding.query}, {model_key(self.connection.id, "other-embed")}
        )

    def test_indexer_queues_embedding_when_a_document_is_ready(self):
        ready = []
        indexer = self.indexer()
        indexer.on_ready = ready.append

        indexer.index_document(self.rivers.id)

        self.assertEqual(ready, [self.project.id])


class SemanticSearchTests(EmbeddingTestCase):
    def setUp(self):
        super().setUp()
        self.use_model(self.project)
        self.embed(self.project)
        self.search = SemanticSearch(self.embedder)

    def test_ranks_the_projects_chunks_by_similarity(self):
        hits, coverage = self.search.search(self.project.id, "floods and sediment in rivers")

        self.assertEqual([hit.filename for hit in hits], ["rivers.md", "markets.md"])
        self.assertGreater(hits[0].score, hits[1].score)
        self.assertEqual(coverage, {"embedded": 2, "total": 2})

    def test_can_be_limited_to_one_document(self):
        hits, _coverage = self.search.search(
            self.project.id, "floods", document_id=self.markets.id
        )

        self.assertEqual([hit.document_id for hit in hits], [self.markets.id])

    def test_reports_chunks_that_are_not_embedded_yet(self):
        self.index(self.add_document(self.project, "late", "A late upload about deltas."))

        _hits, coverage = self.search.search(self.project.id, "deltas")

        self.assertEqual(coverage, {"embedded": 2, "total": 3})

    def test_needs_a_project_model(self):
        with self.assertRaises(NotConfigured):
            self.search.search(self.other_project.id, "rivers")


class SearchDocumentsToolTests(EmbeddingTestCase):
    def tool(self, semantic):
        tools = document_tools(lambda: self.store, semantic=semantic)
        return next(tool for tool in tools if tool.definition.name == SEARCH_DOCUMENTS_TOOL)

    def test_is_offered_only_with_an_embedding_model(self):
        self.assertFalse(has_semantic_search(self.project.id))
        self.use_model(self.project)
        self.assertTrue(has_semantic_search(self.project.id))
        names = [tool.definition.name for tool in document_tools(lambda: self.store)]
        self.assertNotIn(SEARCH_DOCUMENTS_TOOL, names)

    def test_returns_passages_by_meaning(self):
        self.use_model(self.project)
        self.embed(self.project)

        result = self.tool(SemanticSearch(self.embedder)).run(
            self.project.id, {"query": "sediment carried during floods", "limit": 1}
        )

        self.assertEqual([hit["filename"] for hit in result["results"]], ["rivers.md"])
        self.assertNotIn("note", result)

    def test_falls_back_to_keywords_when_the_model_is_unreachable(self):
        self.use_model(self.project)
        self.embed(self.project)
        self.provider.fail_with = LLMError("Could not connect to Ollama at the configured server URL.", 502)

        result = self.tool(SemanticSearch(self.embedder)).run(self.project.id, {"query": "futures"})

        self.assertEqual(result["results"][0]["filename"], "markets.md")
        self.assertIn("Searched by keywords instead (Could not connect", result["note"])

    def test_model_key_names_the_connection_and_model(self):
        self.assertEqual(EmbeddingModel(3, "m:latest").key, "3:m:latest")

    def test_deleting_the_connection_turns_semantic_search_off(self):
        self.use_model(self.project)

        db.session.delete(self.connection)
        db.session.commit()
        db.session.expire_all()

        self.assertIsNone(db.session.get(Project, self.project.id).embedding_connection_id)
        self.assertFalse(has_semantic_search(self.project.id))
