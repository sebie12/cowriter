import io
import tempfile
import unittest
import zipfile
from pathlib import Path

from flask import Flask

from backend.blueprints.projects import projects_bp
from backend.database import Document, Project, db
from backend.documents.extract import Extraction
from backend.documents.indexer import DocumentIndexer
from backend.documents.metadata import (
    detect_language,
    from_first_page,
    read_details,
    split_authors,
)
from backend.documents.search import KeywordSearch
from backend.services.document_store import DocumentStore
from backend.services.file_opener import OpenError

PT_PAPER = """revista portuguesa de pedagogia

ANO 55, 2021, 1-28

# Ensino e aprendizagem à distância em tempos de COVID-19

Maria Assunção Flores1, Ana Margarida Veiga Simão2 e Paulo Flores4.

## Resumo

A pandemia da COVID-19 desencadeou mudanças e efeitos sem precedentes nas instituições
educativas. Também no ensino superior se assistiu a um processo rápido de transição do ensino
presencial para o ensino remoto. Este estudo teve como objetivo conhecer as perceções dos
estudantes do Ensino Superior sobre o ensino e a aprendizagem à distância durante o semestre,
e os dados foram recolhidos através de um inquérito por questionário realizado online junto
dos estudantes e divulgado através das suas associações, com uma visão mais negativa do que
positiva que surge associada a distintas respostas institucionais."""

EN_TEXT = (
    "We study the mobility of people in cities and the patterns that are found in their "
    "trajectories. The results of this analysis are compared with the data from a survey, "
    "and we show that these patterns are consistent with the model for most of the users in "
    "the sample, which is drawn from the records of a phone operator in the region."
)

TEX = r"""\documentclass{article}
% \title{Not this one}
\title{Understanding individual human mobility\thanks{Draft}}
\author{Marta C. Gonz\'alez \and C\'esar A. Hidalgo}
\date{June 2008}
\begin{document}\maketitle Text.\end{document}
"""


class MetadataTests(unittest.TestCase):
    def test_reads_title_authors_and_year_from_the_first_page(self):
        details = from_first_page(PT_PAPER)

        self.assertEqual(details.title, "Ensino e aprendizagem à distância em tempos de COVID-19")
        self.assertEqual(details.authors, ["Maria Assunção Flores", "Ana Margarida Veiga Simão", "Paulo Flores"])
        self.assertEqual(details.year, 2021)

    def test_detects_english_portuguese_and_spanish(self):
        spanish = (
            "La educación a distancia fue una de las respuestas de las universidades durante la "
            "pandemia, y los estudiantes que participaron en el estudio señalaron que el acceso a "
            "los recursos era desigual entre las regiones del país y que la conexión era lenta."
        )
        self.assertEqual(detect_language(PT_PAPER), "pt")
        self.assertEqual(detect_language(EN_TEXT), "en")
        self.assertEqual(detect_language(spanish), "es")
        self.assertIsNone(detect_language("Too short to tell."))

    def test_a_line_that_is_not_a_byline_gives_no_authors(self):
        self.assertEqual(split_authors("We study 17 markets between 2021 and 2023."), [])
        self.assertEqual(split_authors("Introduction"), [])
        self.assertEqual(split_authors("A. Silva; B. Costa & C. Lima"), ["A. Silva", "B. Costa", "C. Lima"])

    def test_reads_latex_title_and_authors_with_accents(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "paper.tex"
            path.write_text(TEX)
            details = read_details(path, "tex", EN_TEXT)

        self.assertEqual(details.title, "Understanding individual human mobility")
        self.assertEqual(details.authors, ["Marta C. González", "César A. Hidalgo"])
        self.assertEqual(details.year, 2008)
        self.assertEqual(details.language, "en")

    def test_reads_word_core_properties(self):
        core = (
            '<cp:coreProperties xmlns:cp="http://schemas.openxmlformats.org/package/2006/metadata/core-properties" '
            'xmlns:dc="http://purl.org/dc/elements/1.1/" xmlns:dcterms="http://purl.org/dc/terms/">'
            "<dc:title>Remote teaching in Portugal</dc:title><dc:creator>Ana Lopes</dc:creator>"
            "<dcterms:created>2019-03-01T10:00:00Z</dcterms:created></cp:coreProperties>"
        )
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "paper.docx"
            with zipfile.ZipFile(path, "w") as archive:
                archive.writestr("docProps/core.xml", core)
            details = read_details(path, "docx", "Body text.")

        self.assertEqual((details.title, details.authors, details.year), ("Remote teaching in Portugal", ["Ana Lopes"], 2019))

    def test_junk_and_missing_values_stay_empty(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "notes.md"
            path.write_text("x")
            details = read_details(path, "md", "# Microsoft Word - notes.docx\n\nplain notes")

        self.assertIsNone(details.title)
        self.assertEqual(details.authors, [])
        self.assertIsNone(details.year)


class SourceTestCase(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.app = Flask(__name__)
        cls.app.config.update(
            SQLALCHEMY_DATABASE_URI="sqlite:///:memory:",
            SQLALCHEMY_TRACK_MODIFICATIONS=False,
            TESTING=True,
        )
        db.init_app(cls.app)
        cls.app.register_blueprint(projects_bp)

    def setUp(self):
        temp_dir = tempfile.TemporaryDirectory()
        self.addCleanup(temp_dir.cleanup)
        self.store = DocumentStore(Path(temp_dir.name))
        self.app.extensions["document_store"] = self.store
        self.app.extensions["keyword_search"] = KeywordSearch()
        self.opened = []
        self.app.extensions["file_opener"] = self.opened.append
        with self.app.app_context():
            db.drop_all()
            db.create_all()
            project = Project(name="Thesis")
            db.session.add(project)
            db.session.commit()
            self.project_id = project.id
        self.client = self.app.test_client()

    def add_document(self, text, filename="paper.md", **fields):
        with self.app.app_context():
            stored = self.store.save(self.project_id, io.BytesIO(text.encode()), filename)
            document = Document(
                project_id=self.project_id, filename=stored.filename, stored_name=stored.stored_name,
                extension=stored.extension, content_type=stored.content_type,
                size_bytes=stored.size_bytes, sha256=stored.sha256, **fields,
            )
            db.session.add(document)
            db.session.commit()
            return document.id

    def index(self, document_id, extraction=None):
        indexer = DocumentIndexer(
            self.app, self.store, layout_factory=lambda: None, vision_factory=lambda: None,
            **({"extractor": lambda *_args, **_kwargs: extraction} if extraction else {}),
        )
        indexer.index_document(document_id)
        return indexer

    def document(self, document_id):
        with self.app.app_context():
            return db.session.get(Document, document_id).to_dict()


class IndexerDetailsTests(SourceTestCase):
    def test_indexing_reads_the_details_from_the_file(self):
        document_id = self.add_document(PT_PAPER)

        self.index(document_id)

        document = self.document(document_id)
        self.assertEqual(document["title"], "Ensino e aprendizagem à distância em tempos de COVID-19")
        self.assertEqual(document["authors"][0], "Maria Assunção Flores")
        self.assertEqual((document["year"], document["language"], document["details_source"]), (2021, "pt", "file"))

    def test_reindexing_keeps_details_the_student_edited(self):
        document_id = self.add_document(PT_PAPER)
        self.index(document_id)
        self.client.put(
            f"/api/projects/{self.project_id}/documents/{document_id}/details",
            json={"title": "Flores et al. survey"},
        )

        self.index(document_id)

        document = self.document(document_id)
        self.assertEqual((document["title"], document["details_source"]), ("Flores et al. survey", "user"))

    def test_fills_details_for_documents_indexed_before_they_existed(self):
        document_id = self.add_document(PT_PAPER, index_status="ready")
        with self.app.app_context():
            stored_name = db.session.get(Document, document_id).stored_name
        self.store.write_text(self.project_id, stored_name, PT_PAPER)
        indexer = DocumentIndexer(self.app, self.store, layout_factory=lambda: None, vision_factory=lambda: None)

        self.assertEqual(indexer.fill_missing_details(), 1)
        self.assertEqual(indexer.fill_missing_details(), 0)
        self.assertEqual(self.document(document_id)["language"], "pt")


class SourceRouteTests(SourceTestCase):
    def url(self, document_id, path):
        return f"/api/projects/{self.project_id}/documents/{document_id}/{path}"

    def test_updates_details_and_marks_them_as_the_students(self):
        document_id = self.add_document("text")

        response = self.client.put(self.url(document_id, "details"), json={
            "title": "  A  title ", "authors": ["Ana Lopes", " ", "B. Costa"], "year": 2019, "language": "pt",
        })

        self.assertEqual(response.status_code, 200, response.get_json())
        body = response.get_json()
        self.assertEqual(
            (body["title"], body["authors"], body["year"], body["language"], body["details_source"]),
            ("A title", ["Ana Lopes", "B. Costa"], 2019, "pt", "user"),
        )
        # Fields left out stay as they are; null clears one.
        body = self.client.put(self.url(document_id, "details"), json={"year": None}).get_json()
        self.assertEqual((body["title"], body["year"]), ("A title", None))

    def test_rejects_bad_details(self):
        document_id = self.add_document("text")
        for payload in ([], {"title": 3}, {"authors": "Ana"}, {"year": "2019"}, {"year": 3000}, {"language": "Portuguese"}):
            with self.subTest(payload=payload):
                self.assertEqual(self.client.put(self.url(document_id, "details"), json=payload).status_code, 400)
        self.assertEqual(self.client.put(self.url(999, "details"), json={}).status_code, 404)

    def test_returns_the_extracted_text_page_by_page(self):
        document_id = self.add_document("%PDF-1.7\n1 0 obj\n<<>>\nendobj\n%%EOF\n", filename="paper.pdf")
        self.index(document_id, Extraction(text="Page one.\n\nPage two.", page_starts=[0, 11], method="text-layer"))

        body = self.client.get(self.url(document_id, "pages")).get_json()

        self.assertEqual(body["pages"], [{"number": 1, "text": "Page one."}, {"number": 2, "text": "Page two."}])

    def test_pages_and_search_wait_until_the_document_is_read(self):
        document_id = self.add_document("text")
        self.assertEqual(self.client.get(self.url(document_id, "pages")).status_code, 409)
        self.assertEqual(self.client.get(self.url(document_id, "search") + "?q=text").status_code, 409)

    def test_searches_only_inside_one_source(self):
        first = self.add_document(PT_PAPER, filename="flores.md")
        second = self.add_document("Ensino remoto noutro artigo com estudantes.", filename="other.md")
        self.index(first)
        self.index(second)

        body = self.client.get(self.url(first, "search") + "?q=estudantes").get_json()

        self.assertTrue(body["results"])
        self.assertTrue(all(hit["document_id"] == first for hit in body["results"]))
        self.assertEqual(self.client.get(self.url(first, "search") + "?q=%20").status_code, 400)

    def test_opens_the_stored_file(self):
        document_id = self.add_document("text")

        self.assertEqual(self.client.post(self.url(document_id, "open")).status_code, 204)
        self.assertEqual(len(self.opened), 1)
        self.assertTrue(self.opened[0].is_file())

        def fail(_path):
            raise OpenError("No app on this computer could open the file.")

        self.app.extensions["file_opener"] = fail
        response = self.client.post(self.url(document_id, "open"))
        self.assertEqual(response.status_code, 409)
        self.assertEqual(response.get_json()["error"], "No app on this computer could open the file.")


if __name__ == "__main__":
    unittest.main()
