import io
import tempfile
import unittest
from pathlib import Path

from flask import Flask, jsonify
from werkzeug.exceptions import RequestEntityTooLarge

from backend.blueprints.projects import projects_bp
from backend.database import AuthMethod, ChunkEmbedding, Document, DocumentChunk, Project, ProviderConnection, db
from backend.llm import LLMError
from backend.services.document_store import DocumentStore, display_filename

PDF_BYTES = b"%PDF-1.7\n1 0 obj\n<<>>\nendobj\n%%EOF\n"


class FakeIndexer:
    def __init__(self):
        self.queued = []

    def enqueue(self, document_id):
        self.queued.append(document_id)


class DocumentRouteTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.app = Flask(__name__)
        cls.app.config.update(
            SQLALCHEMY_DATABASE_URI="sqlite:///:memory:",
            SQLALCHEMY_TRACK_MODIFICATIONS=False,
            TESTING=True,
            MAX_CONTENT_LENGTH=64 * 1024,
        )
        db.init_app(cls.app)
        cls.app.register_blueprint(projects_bp)

        @cls.app.errorhandler(RequestEntityTooLarge)
        def too_large(_error):
            return jsonify({"error": "too large"}), 413

    def setUp(self):
        self.temp_dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp_dir.cleanup)
        self.root = Path(self.temp_dir.name)
        self.app.extensions["document_store"] = DocumentStore(self.root)
        self.indexer = FakeIndexer()
        self.app.extensions["document_indexer"] = self.indexer
        with self.app.app_context():
            db.drop_all()
            db.create_all()
            project = Project(name="Thesis")
            db.session.add(project)
            db.session.commit()
            self.project_id = project.id
        self.client = self.app.test_client()

    def upload(self, data, filename, project_id=None):
        return self.client.post(
            f"/api/projects/{project_id or self.project_id}/documents",
            data={"file": (io.BytesIO(data), filename)},
            content_type="multipart/form-data",
        )

    def stored_files(self, project_id=None):
        directory = self.root / str(project_id or self.project_id)
        return sorted(path.name for path in directory.iterdir()) if directory.exists() else []

    def test_uploads_lists_and_deletes_documents(self):
        created = self.upload(PDF_BYTES, "Smith 2020.pdf")
        self.assertEqual(created.status_code, 201, created.get_json())
        document = created.get_json()
        self.assertEqual(document["filename"], "Smith 2020.pdf")
        self.assertEqual(document["extension"], "pdf")
        self.assertEqual(document["content_type"], "application/pdf")
        self.assertEqual(document["size_bytes"], len(PDF_BYTES))
        self.assertNotIn("stored_name", document)
        self.assertIsNotNone(document["created_at"])
        self.assertEqual(
            (document["index_status"], document["pages_done"], document["page_count"]),
            ("pending", 0, None),
        )
        self.assertEqual(self.indexer.queued, [document["id"]])

        files = self.stored_files()
        self.assertEqual(len(files), 1)
        self.assertTrue(files[0].endswith(".pdf"))
        self.assertEqual((self.root / str(self.project_id) / files[0]).read_bytes(), PDF_BYTES)

        listed = self.client.get(f"/api/projects/{self.project_id}/documents").get_json()
        self.assertEqual([item["id"] for item in listed], [document["id"]])

        deleted = self.client.delete(f"/api/projects/{self.project_id}/documents/{document['id']}")
        self.assertEqual(deleted.status_code, 204)
        self.assertEqual(self.client.get(f"/api/projects/{self.project_id}/documents").get_json(), [])
        self.assertEqual(self.stored_files(), [])

    def test_accepts_plain_text_types(self):
        for name in ("notes.txt", "README.md", "essay.tex"):
            response = self.upload(f"content of {name}".encode(), name)
            self.assertEqual(response.status_code, 201, response.get_json())
        response = self.upload(b"PK\x03\x04rest-of-zip", "paper.docx")
        self.assertEqual(response.status_code, 201, response.get_json())

    def test_duplicate_upload_returns_conflict_and_keeps_one_copy(self):
        first = self.upload(PDF_BYTES, "a.pdf").get_json()
        duplicate = self.upload(PDF_BYTES, "renamed.pdf")
        self.assertEqual(duplicate.status_code, 409)
        self.assertEqual(duplicate.get_json()["document"]["id"], first["id"])
        self.assertEqual(len(self.stored_files()), 1)

    def test_rejects_unsupported_or_disguised_files(self):
        for data, name in (
            (b"MZ\x90\x00binary", "tool.exe"),
            (b"MZ\x90\x00binary", "tool.pdf"),
            (b"not a zip", "paper.docx"),
            (b"", "empty.txt"),
            (b"data", ""),
        ):
            response = self.upload(data, name)
            self.assertEqual(response.status_code, 400, name)
            self.assertIn("error", response.get_json())
        self.assertEqual(self.stored_files(), [])

    def test_missing_file_field_returns_400(self):
        response = self.client.post(
            f"/api/projects/{self.project_id}/documents",
            data={"other": "x"},
            content_type="multipart/form-data",
        )
        self.assertEqual(response.status_code, 400)

    def test_unknown_project_returns_404(self):
        self.assertEqual(self.upload(PDF_BYTES, "a.pdf", project_id=999).status_code, 404)
        self.assertEqual(self.client.get("/api/projects/999/documents").status_code, 404)

    def test_oversized_upload_returns_413(self):
        response = self.upload(b"x" * (128 * 1024), "big.txt")
        self.assertEqual(response.status_code, 413)
        self.assertEqual(self.stored_files(), [])

    def test_delete_checks_project_ownership(self):
        document_id = self.upload(PDF_BYTES, "a.pdf").get_json()["id"]
        with self.app.app_context():
            other = Project(name="Other")
            db.session.add(other)
            db.session.commit()
            other_id = other.id
        response = self.client.delete(f"/api/projects/{other_id}/documents/{document_id}")
        self.assertEqual(response.status_code, 404)
        self.assertEqual(len(self.stored_files()), 1)

    def test_deleting_project_removes_documents_and_files(self):
        self.upload(PDF_BYTES, "a.pdf")
        self.assertEqual(self.client.delete(f"/api/projects/{self.project_id}").status_code, 200)
        with self.app.app_context():
            self.assertEqual(Document.query.count(), 0)
        self.assertFalse((self.root / str(self.project_id)).exists())

    def test_duplicate_upload_is_not_queued_again(self):
        self.upload(PDF_BYTES, "a.pdf")
        self.upload(PDF_BYTES, "copy.pdf")
        self.assertEqual(len(self.indexer.queued), 1)

    def test_reindex_requeues_a_failed_document(self):
        document_id = self.upload(PDF_BYTES, "a.pdf").get_json()["id"]
        with self.app.app_context():
            document = db.session.get(Document, document_id)
            document.index_status, document.index_error = "failed", "No text."
            db.session.commit()

        response = self.client.post(f"/api/projects/{self.project_id}/documents/{document_id}/reindex")

        self.assertEqual(response.status_code, 202)
        self.assertEqual((response.get_json()["index_status"], response.get_json()["index_error"]), ("pending", None))
        self.assertEqual(self.indexer.queued, [document_id, document_id])

    def test_reindex_refuses_documents_being_indexed_and_other_projects(self):
        document_id = self.upload(PDF_BYTES, "a.pdf").get_json()["id"]
        with self.app.app_context():
            db.session.get(Document, document_id).index_status = "extracting"
            db.session.commit()

        busy = self.client.post(f"/api/projects/{self.project_id}/documents/{document_id}/reindex")
        missing = self.client.post(f"/api/projects/{self.project_id + 1}/documents/{document_id}/reindex")

        self.assertEqual((busy.status_code, missing.status_code), (409, 404))

    def test_deleting_documents_removes_their_chunks_and_extracted_text(self):
        document_id = self.upload(PDF_BYTES, "a.pdf").get_json()["id"]
        with self.app.app_context():
            document = db.session.get(Document, document_id)
            db.session.add(DocumentChunk(
                document_id=document_id, project_id=self.project_id, ordinal=0, kind="text",
                text="Chunk.", char_start=0, char_end=6, page_start=1, page_end=1,
            ))
            db.session.commit()
            self.app.extensions["document_store"].write_text(self.project_id, document.stored_name, "Chunk.")

        self.client.delete(f"/api/projects/{self.project_id}/documents/{document_id}")

        with self.app.app_context():
            self.assertEqual(DocumentChunk.query.count(), 0)
        self.assertEqual(self.stored_files(), [])

    def test_saves_draft(self):
        draft = {"type": "doc", "content": [{"type": "paragraph"}]}
        response = self.client.put(f"/api/projects/{self.project_id}/draft", json={"draft": draft})
        self.assertEqual(response.status_code, 200)
        project = self.client.get(f"/api/projects/{self.project_id}").get_json()
        self.assertEqual(project["draft"], draft)

    def test_rejects_invalid_draft(self):
        response = self.client.put(f"/api/projects/{self.project_id}/draft", json={"draft": "text"})
        self.assertEqual(response.status_code, 400)
        response = self.client.put(f"/api/projects/{self.project_id}/draft", json={})
        self.assertEqual(response.status_code, 400)


class DisplayFilenameTests(unittest.TestCase):
    def test_strips_directories_and_control_characters(self):
        self.assertEqual(display_filename("../../etc/passwd.txt"), "passwd.txt")
        self.assertEqual(display_filename("C:\\Users\\me\\paper.pdf"), "paper.pdf")
        self.assertEqual(display_filename("bad\x00name.md"), "badname.md")
        self.assertEqual(display_filename(None), "")

    def test_truncates_long_names_keeping_extension(self):
        name = display_filename("a" * 400 + ".pdf")
        self.assertEqual(len(name), 255)
        self.assertTrue(name.endswith(".pdf"))


if __name__ == "__main__":
    unittest.main()


class FakeChatService:
    def embedder_for_connection(self, connection_id):
        if connection_id == 404:
            raise LLMError("Provider connection not found.", 404)
        return "ollama", object(), None


class FakeEmbeddingIndexer:
    def __init__(self):
        self.queued = []

    def enqueue(self, project_id):
        self.queued.append(project_id)

    def status(self, project_id):
        project = db.session.get(Project, project_id)
        return {"state": "embedding" if project.embedding_model else "off", "model": project.embedding_model}


class EmbeddingRouteTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.app = Flask(__name__)
        cls.app.config.update(
            SQLALCHEMY_DATABASE_URI="sqlite:///:memory:", SQLALCHEMY_TRACK_MODIFICATIONS=False, TESTING=True,
        )
        db.init_app(cls.app)
        cls.app.register_blueprint(projects_bp)

    def setUp(self):
        self.embedding_indexer = FakeEmbeddingIndexer()
        self.app.extensions["chat_service"] = FakeChatService()
        self.app.extensions["embedding_indexer"] = self.embedding_indexer
        with self.app.app_context():
            db.drop_all()
            db.create_all()
            method = AuthMethod(method_name="server_url")
            connection = ProviderConnection(
                provider="ollama", account_id="ollama-local", account_label="Ollama",
                status="connected", auth_method=method,
            )
            project = Project(name="Thesis")
            db.session.add_all([method, connection, project])
            db.session.commit()
            self.project_id, self.connection_id = project.id, connection.id
        self.client = self.app.test_client()
        self.url = f"/api/projects/{self.project_id}/documents/embedding"

    def test_sets_the_model_and_queues_embedding(self):
        response = self.client.put(self.url, json={"connection_id": self.connection_id, "model": " qwen3-embedding:0.6b "})

        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.get_json(), {"state": "embedding", "model": "qwen3-embedding:0.6b"})
        self.assertEqual(self.embedding_indexer.queued, [self.project_id])
        self.assertEqual(self.client.get(self.url).get_json()["model"], "qwen3-embedding:0.6b")
        with self.app.app_context():
            embedding = db.session.get(Project, self.project_id).to_dict()["embedding"]
        self.assertEqual(embedding, {"connection_id": self.connection_id, "model": "qwen3-embedding:0.6b"})

    def test_turning_it_off_clears_the_model_and_its_vectors(self):
        self.client.put(self.url, json={"connection_id": self.connection_id, "model": "m"})
        with self.app.app_context():
            document = Document(
                project_id=self.project_id, filename="a.md", stored_name="a.md", extension="md",
                content_type="text/markdown", size_bytes=1, sha256="0" * 64, index_status="ready",
            )
            db.session.add(document)
            db.session.flush()
            chunk = DocumentChunk(
                document_id=document.id, project_id=self.project_id, ordinal=0, kind="text", text="x",
                char_start=0, char_end=1, page_start=1, page_end=1,
            )
            db.session.add(chunk)
            db.session.flush()
            db.session.add(ChunkEmbedding(
                chunk_id=chunk.id, project_id=self.project_id, model_key=f"{self.connection_id}:m",
                dim=1, vector=b"\0\0\0\0",
            ))
            db.session.commit()

        response = self.client.put(self.url, json={"connection_id": None})

        self.assertEqual(response.get_json()["state"], "off")
        with self.app.app_context():
            self.assertEqual(ChunkEmbedding.query.count(), 0)
            self.assertIsNone(db.session.get(Project, self.project_id).embedding_model)

    def test_rejects_bad_payloads_and_connections(self):
        cases = [
            ({}, 400),
            ({"connection_id": "1", "model": "m"}, 400),
            ({"connection_id": self.connection_id, "model": " "}, 400),
            ({"connection_id": 404, "model": "m"}, 404),
        ]
        for payload, status in cases:
            with self.subTest(payload=payload):
                self.assertEqual(self.client.put(self.url, json=payload).status_code, status)
        self.assertEqual(self.client.get("/api/projects/999/documents/embedding").status_code, 404)
