import io
import tempfile
import unittest
from pathlib import Path

from flask import Flask

from backend.database import Document, DocumentChunk, Project, db
from backend.documents.extract import Extraction, ExtractionError
from backend.documents.indexer import DocumentIndexer
from backend.documents.search import KeywordSearch, build_index, snippet
from backend.services.document_store import DocumentStore
from backend.services.document_tools import (
    FIND_IN_DOCUMENTS_TOOL,
    READ_DOCUMENT_TOOL,
    document_tools,
)

TABLE = "| Horizon (sessions) | Switch share (%) |\n| --- | --- |\n| 1 | 2.7 |\n| 22 | 53.9 |"
PAPER = "\n\n".join([
    "# Contract Rolls Change the Persistence Benchmark",
    "We study 17 markets with 35,579 active-quote forecasts between 2021 and 2023.",
    f"Table 1: Coverage and contract changes by horizon.\n\n{TABLE}",
    "The educación sample from Lisboa covers distance learning during the pandemic.",
])


class IndexTestCase(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.app = Flask(__name__)
        cls.app.config.update(
            SQLALCHEMY_DATABASE_URI="sqlite:///:memory:",
            SQLALCHEMY_TRACK_MODIFICATIONS=False,
            TESTING=True,
        )
        db.init_app(cls.app)

    def setUp(self):
        temp_dir = tempfile.TemporaryDirectory()
        self.addCleanup(temp_dir.cleanup)
        self.store = DocumentStore(Path(temp_dir.name))
        self.context = self.app.app_context()
        self.context.push()
        self.addCleanup(self.context.pop)
        db.drop_all()
        db.create_all()
        self.project = Project(name="Thesis")
        self.other_project = Project(name="Other")
        db.session.add_all([self.project, self.other_project])
        db.session.commit()

    def add_document(self, project, filename, text, status="pending", extension="md"):
        stored = self.store.save(project.id, io.BytesIO(text.encode()), f"{filename}.{extension}")
        document = Document(
            project_id=project.id, filename=stored.filename, stored_name=stored.stored_name,
            extension=stored.extension, content_type=stored.content_type,
            size_bytes=stored.size_bytes, sha256=stored.sha256, index_status=status,
        )
        db.session.add(document)
        db.session.commit()
        return document

    def indexer(self, extractor=None):
        return DocumentIndexer(
            self.app, self.store,
            layout_factory=lambda: None, vision_factory=lambda: None,
            **({"extractor": extractor} if extractor else {}),
        )

    def index(self, document, extractor=None):
        self.indexer(extractor).index_document(document.id)
        db.session.expire_all()
        return db.session.get(Document, document.id)


class IndexerTests(IndexTestCase):
    def test_indexes_text_into_chunks_and_marks_the_document_ready(self):
        document = self.add_document(self.project, "paper", PAPER)

        document = self.index(document)

        self.assertEqual(document.index_status, "ready")
        self.assertEqual((document.extraction, document.page_count, document.pages_done), ("raw", 1, 1))
        self.assertIsNotNone(document.indexed_at)
        chunks = DocumentChunk.query.filter_by(document_id=document.id).order_by(DocumentChunk.ordinal).all()
        self.assertEqual([chunk.kind for chunk in chunks], ["text", "table", "text"])
        self.assertTrue(all(chunk.project_id == self.project.id for chunk in chunks))
        self.assertEqual(self.store.read_text(self.project.id, document.stored_name), PAPER)

    def test_reports_page_progress_while_extracting(self):
        document = self.add_document(self.project, "paper", "x")
        seen = []

        def extractor(path, extension, *, layout, vision, progress):
            progress(1, 2)
            seen.append(db.session.get(Document, document.id).pages_done)
            progress(2, 2)
            return Extraction(text="Page one.\n\nPage two.", page_starts=[0, 11], method="layout-ocr")

        document = self.index(document, extractor)

        self.assertEqual(seen, [1])
        self.assertEqual((document.page_count, document.page_starts), (2, [0, 11]))
        self.assertEqual(document.page_of(12), 2)

    def test_readable_extraction_errors_are_stored_on_the_document(self):
        document = self.add_document(self.project, "scan", "x")

        def extractor(*_args, **_kwargs):
            raise ExtractionError("The PDF has no text layer (it may be a scanned image).")

        document = self.index(document, extractor)

        self.assertEqual(document.index_status, "failed")
        self.assertIn("scanned image", document.index_error)

    def test_unexpected_errors_fail_with_a_generic_message(self):
        document = self.add_document(self.project, "paper", "x")

        def extractor(*_args, **_kwargs):
            raise KeyError("internal detail")

        with self.assertLogs("backend.documents.indexer", "ERROR"):
            document = self.index(document, extractor)

        self.assertEqual((document.index_status, document.index_error), ("failed", "Indexing failed (KeyError)."))

    def test_reindexing_replaces_the_chunks(self):
        document = self.add_document(self.project, "paper", PAPER)
        self.index(document)

        def extractor(*_args, **_kwargs):
            return Extraction(text="Only this now.")

        self.index(document, extractor)

        self.assertEqual(
            [chunk.text for chunk in DocumentChunk.query.filter_by(document_id=document.id)],
            ["Only this now."],
        )

    def test_document_deleted_while_indexing_is_dropped(self):
        document = self.add_document(self.project, "paper", "x")
        document_id, stored_name = document.id, document.stored_name

        def extractor(*_args, **_kwargs):
            db.session.delete(db.session.get(Document, document_id))
            db.session.commit()
            return Extraction(text="Text.")

        self.indexer(extractor).index_document(document_id)

        self.assertEqual(DocumentChunk.query.count(), 0)
        self.assertFalse(self.store.text_path_for(self.project.id, stored_name).exists())

    def test_background_queue_and_resume_index_unfinished_documents(self):
        ready = self.add_document(self.project, "done", "Done text.", status="ready")
        failed = self.add_document(self.project, "broken", "Broken text.", status="failed")
        stuck = self.add_document(self.project, "stuck", "Stuck text.", status="extracting")
        pending = self.add_document(self.project, "new", "New text.")
        indexer = self.indexer()

        self.assertEqual(indexer.resume_pending(), 2)
        self.assertTrue(indexer.wait(timeout=30))

        db.session.expire_all()
        statuses = {doc.filename: doc.index_status for doc in Document.query}
        self.assertEqual(statuses, {
            ready.filename: "ready", failed.filename: "failed",
            stuck.filename: "ready", pending.filename: "ready",
        })

    def test_deleting_a_document_deletes_its_chunks_and_text(self):
        document = self.index(self.add_document(self.project, "paper", PAPER))
        stored_name = document.stored_name

        db.session.delete(document)
        db.session.commit()
        self.store.delete(self.project.id, stored_name)

        self.assertEqual(DocumentChunk.query.count(), 0)
        self.assertFalse(self.store.text_path_for(self.project.id, stored_name).exists())


class KeywordSearchTests(IndexTestCase):
    def setUp(self):
        super().setUp()
        self.paper = self.index(self.add_document(self.project, "paper", PAPER))
        self.notes = self.index(self.add_document(
            self.project, "notes", "Notes on forecasting persistence and on random walks."
        ))
        self.index(self.add_document(self.other_project, "elsewhere", "53.9 persistence 35,579"))
        self.search = KeywordSearch()

    def test_finds_numbers_from_tables_and_returns_the_whole_table(self):
        hits, exact = self.search.search(self.project.id, "switch share 53.9")

        self.assertIsNone(exact)
        self.assertEqual(hits[0].kind, "table")
        self.assertIn(TABLE, hits[0].snippet)
        self.assertEqual(hits[0].to_dict()["filename"], "paper.md")

    def test_numbers_match_with_or_without_thousands_separators(self):
        for query in ("35,579", "35579"):
            hits, _ = self.search.search(self.project.id, query)
            self.assertIn("35,579", hits[0].snippet, query)

    def test_matching_ignores_accents_and_case(self):
        hits, _ = self.search.search(self.project.id, "EDUCACION lisboa")

        self.assertIn("educación", hits[0].snippet)

    def test_searches_only_the_project_and_optionally_one_document(self):
        hits, _ = self.search.search(self.project.id, "persistence")
        self.assertEqual({hit.document_id for hit in hits}, {self.paper.id, self.notes.id})

        hits, _ = self.search.search(self.project.id, "persistence", document_id=self.notes.id)
        self.assertEqual({hit.document_id for hit in hits}, {self.notes.id})

    def test_quoted_text_must_appear_verbatim(self):
        hits, exact = self.search.search(self.project.id, '"random walks"')
        self.assertTrue(exact)
        self.assertEqual([hit.document_id for hit in hits], [self.notes.id])

        hits, exact = self.search.search(self.project.id, '"walks random" persistence')
        self.assertFalse(exact)
        self.assertTrue(hits)

    def test_index_follows_new_and_reindexed_chunks(self):
        self.assertEqual(self.search.search(self.project.id, "zebra")[0], [])

        self.index(self.add_document(self.project, "zoo", "A zebra appears."))

        self.assertEqual(len(self.search.search(self.project.id, "zebra")[0]), 1)

    def test_pending_documents_are_not_searched(self):
        self.add_document(self.project, "later", "A unicorn appears.")

        self.assertEqual(self.search.search(self.project.id, "unicorn")[0], [])

    def test_rejects_queries_without_words(self):
        with self.assertRaises(ValueError):
            self.search.search(self.project.id, "  ?! ")

    def test_snippet_centres_on_the_rarest_matching_words(self):
        text = " ".join(["filler words here"] * 60) + " the coefficient beta equals 1.75 here " + " ".join(["more filler"] * 60)

        result = snippet(text, "text", ["beta", "1.75"], [])

        self.assertIn("beta equals 1.75", result)
        self.assertTrue(result.startswith("…") and result.endswith("…"))
        self.assertLess(len(result), 520)


    def test_snippet_never_starts_or_ends_inside_a_formula(self):
        formula = "$$ P_t(s) = " + " + ".join(f"h_{{{i}}} s_{{{i}}}" for i in range(20)) + " $$"
        inline = "\\(e_{b} = 0.45 \\pm 0.01\\)"
        text = (
            " ".join(["filler words"] * 80) + " " + formula + " so the coupling term is "
            + "small " * 8 + "here " + inline + " " + " ".join(["more filler"] * 80)
        )

        result = snippet(text, "text", ["coupling"], [])

        self.assertIn(formula, result)
        self.assertEqual(result.count("$$") % 2, 0)
        self.assertEqual(result.count("\\("), result.count("\\)"))


class InMemoryIndexTests(unittest.TestCase):
    def test_tex_in_table_cells_is_found_by_its_plain_spelling(self):
        index = build_index([
            (1, 1, "table", "| Eccentricity, \\(e_{b}\\) | \\(0.45 \\pm 0.01\\) |", 1, 1, 0),
            (2, 1, "text", "Eccentricity was discussed at length, eccentricity matters.", 1, 1, 100),
        ])

        ranked, exact, _terms, _phrases = index.rank('eccentricity eb "0.45 ± 0.01"')

        self.assertTrue(exact)
        self.assertEqual([position for position, _score in ranked], [0])

    def test_search_text_is_indexed_but_not_shown(self):
        glued = "| Estabilidade | InconsistênciasIntracodificador |\n| --- | --- |"
        index = build_index([
            (1, 1, "table", glued, 1, 1, 0, "Estabilidade Teste-reteste Inconsistências intracodificador"),
            (2, 1, "text", "Unrelated prose.", 1, 1, 100, None),
        ])

        ranked, *_ = index.rank("inconsistências intracodificador")

        self.assertEqual([position for position, _score in ranked], [0])
        self.assertEqual(index.rows[0][3], glued)


class DocumentToolTests(IndexTestCase):
    def setUp(self):
        super().setUp()
        self.tools = {tool.definition.name: tool for tool in document_tools(lambda: self.store)}
        self.paper = self.index(self.add_document(self.project, "paper", PAPER))

    def run_tool(self, name, arguments, project=None):
        return self.tools[name].run((project or self.project).id, arguments)

    def test_tools_are_offered_only_to_projects_with_documents(self):
        available = self.tools[FIND_IN_DOCUMENTS_TOOL].available
        self.assertTrue(available(self.project.id))
        self.assertFalse(available(self.other_project.id))

    def test_list_shows_status_and_failures(self):
        failed = self.add_document(self.project, "scan", "x", status="failed")
        failed.index_error = "No text."
        db.session.commit()

        result = self.run_tool("list_documents", {})

        self.assertEqual(result["documents"][0], {
            "document_id": self.paper.id, "filename": "paper.md", "status": "ready", "pages": 1,
        })
        self.assertEqual(result["documents"][1]["error"], "No text.")

    def test_find_returns_passages_and_notes_pending_documents_when_nothing_matches(self):
        result = self.run_tool(FIND_IN_DOCUMENTS_TOOL, {"text": "53.9"})
        self.assertEqual(result["results"][0]["pages"], "1")
        self.assertEqual(result["results"][0]["kind"], "table")

        self.add_document(self.project, "incoming", "x")
        result = self.run_tool(FIND_IN_DOCUMENTS_TOOL, {"text": "nonexistentword"})
        self.assertEqual(result["results"], [])
        self.assertIn("incoming.md", result["note"])

    def test_find_rejects_documents_of_other_projects(self):
        elsewhere = self.add_document(self.other_project, "elsewhere", "x")

        with self.assertRaisesRegex(ValueError, "No document"):
            self.run_tool(FIND_IN_DOCUMENTS_TOOL, {"text": "x", "document_id": elsewhere.id})

    def test_read_pages_through_the_text_with_the_budget(self):
        first = self.run_tool(READ_DOCUMENT_TOOL, {"document_id": self.paper.id, "max_chars": 60})
        self.assertTrue(first["truncated"])
        self.assertLessEqual(len(first["content"]), 60)

        rest = self.run_tool(READ_DOCUMENT_TOOL, {"document_id": self.paper.id, "offset": first["next_offset"]})
        self.assertEqual(first["content"] + rest["content"], PAPER)
        self.assertFalse(rest["truncated"])

    def test_read_refuses_unindexed_documents_and_bad_offsets(self):
        pending = self.add_document(self.project, "incoming", "x")

        with self.assertRaisesRegex(ValueError, "not readable yet"):
            self.run_tool(READ_DOCUMENT_TOOL, {"document_id": pending.id})
        with self.assertRaisesRegex(ValueError, "past the end"):
            self.run_tool(READ_DOCUMENT_TOOL, {"document_id": self.paper.id, "offset": 10**6})


if __name__ == "__main__":
    unittest.main()
