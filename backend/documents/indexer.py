"""Background indexing of uploaded documents: extract text, chunk it, mark it searchable.

One worker thread takes document ids from a queue. Each document goes
pending → extracting (with page progress) → ready, or → failed with a readable error.
The layout worker process is kept alive while there is queued work and closed when the
queue is empty, so Paddle's memory is freed between uploads.
"""

import logging
import queue
import threading
from datetime import datetime, timezone
from typing import Any, Callable

from backend.database import ChunkEmbedding, Document, DocumentChunk, ProviderConnection, db
from backend.documents.chunking import chunk_markdown
from backend.documents.extract import Extraction, ExtractionError, extract_document
from backend.documents.layout import LayoutClient
from backend.documents.metadata import read_details
from backend.documents.vision import DEFAULT_OLLAMA_URL, VisionRecognizer

logger = logging.getLogger(__name__)

STATUS_PENDING = "pending"
STATUS_EXTRACTING = "extracting"
STATUS_READY = "ready"
STATUS_FAILED = "failed"


def ollama_url_for_ocr() -> str:
    """The first Ollama connection's server, else Ollama's default local address."""
    connection = (
        ProviderConnection.query.filter_by(provider="ollama")
        .filter(ProviderConnection.endpoint_url.isnot(None))
        .order_by(ProviderConnection.id)
        .first()
    )
    return connection.endpoint_url if connection else DEFAULT_OLLAMA_URL


class DocumentIndexer:
    def __init__(
        self,
        app: Any,
        store: Any,
        *,
        layout_factory: Callable[[], LayoutClient | None] = LayoutClient,
        vision_factory: Callable[[], VisionRecognizer | None] | None = None,
        extractor: Callable[..., Extraction] = extract_document,
        on_ready: Callable[[int], None] | None = None,
    ):
        self.app = app
        self.store = store
        self.layout_factory = layout_factory
        self.vision_factory = vision_factory or (lambda: VisionRecognizer(ollama_url_for_ocr()))
        self.extractor = extractor
        # Called with the project id after a document's chunks are saved (to embed them).
        self.on_ready = on_ready
        self._queue: queue.Queue[int] = queue.Queue()
        self._queued: set[int] = set()
        self._lock = threading.Lock()
        self._thread: threading.Thread | None = None

    def enqueue(self, document_id: int) -> None:
        with self._lock:
            if document_id in self._queued:
                return
            self._queued.add(document_id)
            self._queue.put(document_id)
            if self._thread is None or not self._thread.is_alive():
                self._thread = threading.Thread(
                    target=self._run, name="document-indexer", daemon=True
                )
                self._thread.start()

    def resume_pending(self) -> int:
        """Queue every document that isn't indexed yet, e.g. after a restart mid-indexing."""
        with self.app.app_context():
            ids = [
                document_id
                for (document_id,) in db.session.query(Document.id)
                .filter(Document.index_status.notin_([STATUS_READY, STATUS_FAILED]))
                .order_by(Document.id)
            ]
        for document_id in ids:
            self.enqueue(document_id)
        return len(ids)

    def fill_missing_details(self) -> int:
        """Read title, authors, year and language for indexed documents that have none yet.

        Uses the saved extracted text, so nothing is extracted again.
        """
        count = 0
        with self.app.app_context():
            documents = Document.query.filter(
                Document.index_status == STATUS_READY, Document.details_source.is_(None)
            ).all()
            for document in documents:
                try:
                    text = self.store.read_text(document.project_id, document.stored_name)
                except OSError:
                    continue
                self._read_details(document, text)
                count += 1
            db.session.commit()
        return count

    def _read_details(self, document: Document, text: str) -> None:
        """Guess the source's details from the file; the student's own edits are kept."""
        if document.details_source == "user":
            return
        try:
            details = read_details(
                self.store.path_for(document.project_id, document.stored_name),
                document.extension,
                text,
            )
        except Exception:
            logger.exception("Reading the details of document %s failed", document.id)
            return
        document.title = details.title
        document.authors = details.authors
        document.year = details.year
        document.language = details.language
        document.details_source = "file"

    def wait(self, timeout: float | None = None) -> bool:
        """Block until the queue is empty (for tests and scripts)."""
        thread = self._thread
        if thread is None:
            return True
        self._queue.join() if timeout is None else thread.join(timeout)
        return self._queue.unfinished_tasks == 0

    def _run(self) -> None:
        layout = None
        vision = None
        try:
            while True:
                try:
                    document_id = self._queue.get(timeout=1)
                except queue.Empty:
                    with self._lock:
                        if self._queue.empty():
                            self._thread = None
                            return
                    continue
                try:
                    with self._lock:
                        self._queued.discard(document_id)
                    if layout is None:
                        layout = self._make(self.layout_factory)
                    if vision is None:
                        with self.app.app_context():
                            vision = self._make(self.vision_factory)
                    self.index_document(document_id, layout=layout, vision=vision)
                except Exception:
                    logger.exception("Indexing document %s failed", document_id)
                finally:
                    self._queue.task_done()
        finally:
            if layout is not None:
                layout.close()

    @staticmethod
    def _make(factory):
        try:
            return factory()
        except Exception:
            logger.exception("Could not set up %s", getattr(factory, "__name__", factory))
            return None

    def index_document(self, document_id: int, *, layout=None, vision=None) -> None:
        with self.app.app_context():
            document = db.session.get(Document, document_id)
            if document is None:
                return
            project_id, stored_name, extension = (
                document.project_id, document.stored_name, document.extension
            )
            document.index_status = STATUS_EXTRACTING
            document.index_error = None
            document.pages_done = 0
            db.session.commit()

            def progress(done: int, total: int) -> None:
                current = db.session.get(Document, document_id)
                if current is not None:
                    current.pages_done = done
                    current.page_count = total
                    db.session.commit()

            try:
                extraction = self.extractor(
                    self.store.path_for(project_id, stored_name),
                    extension,
                    layout=layout,
                    vision=vision,
                    progress=progress,
                )
                chunks = chunk_markdown(
                    extraction.text, extraction.page_starts, extraction.table_layers
                )
                if not chunks:
                    raise ExtractionError("The document has no text.")
            except ExtractionError as error:
                self._fail(document_id, str(error))
                return
            except Exception as error:
                logger.exception("Extracting document %s failed", document_id)
                self._fail(document_id, f"Indexing failed ({type(error).__name__}).")
                return

            document = db.session.get(Document, document_id)
            if document is None:  # Deleted while it was being indexed.
                return
            self.store.write_text(project_id, stored_name, extraction.text)
            # Bulk deletes skip ORM cascades, so the old chunks' vectors go first.
            old_chunks = db.session.query(DocumentChunk.id).filter_by(document_id=document_id)
            ChunkEmbedding.query.filter(ChunkEmbedding.chunk_id.in_(old_chunks.scalar_subquery())).delete(
                synchronize_session=False
            )
            DocumentChunk.query.filter_by(document_id=document_id).delete()
            db.session.add_all(
                DocumentChunk(
                    document_id=document_id,
                    project_id=project_id,
                    ordinal=chunk.ordinal,
                    kind=chunk.kind,
                    text=chunk.text,
                    char_start=chunk.char_start,
                    char_end=chunk.char_end,
                    page_start=chunk.page_start,
                    page_end=chunk.page_end,
                    search_text=chunk.search_text,
                )
                for chunk in chunks
            )
            document.index_status = STATUS_READY
            document.extraction = extraction.method
            document.page_count = extraction.page_count
            document.pages_done = extraction.page_count
            document.page_starts = extraction.page_starts
            document.indexed_at = datetime.now(timezone.utc).replace(tzinfo=None)
            self._read_details(document, extraction.text)
            db.session.commit()
        if self.on_ready is not None:
            try:
                self.on_ready(project_id)
            except Exception:
                logger.exception("Could not queue embeddings for project %s", project_id)

    @staticmethod
    def _fail(document_id: int, message: str) -> None:
        db.session.rollback()
        document = db.session.get(Document, document_id)
        if document is not None:
            document.index_status = STATUS_FAILED
            document.index_error = message
            db.session.commit()
