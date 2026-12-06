"""Semantic search over a project's document chunks.

The project picks an embedding model (a provider connection plus a model name). A background
worker embeds every chunk of its ready documents with that model and stores the vectors in
``chunk_embeddings`` (L2-normalised float32), keyed by ``<connection id>:<model>``. A search
embeds the question and ranks the project's vectors by cosine similarity with numpy: a project
holds at most tens of thousands of chunks, so an exact scan takes milliseconds.

Embedding models are trained with their own instructions for questions and passages
(``prompts_for``); using the right ones matters more than which model is picked.
"""

import logging
import queue
import threading
from dataclasses import dataclass
from typing import Any, Callable

import numpy as np
from sqlalchemy import and_, func

from backend.database import ChunkEmbedding, Document, DocumentChunk, Project, db
from backend.documents.search import DEFAULT_LIMIT, MAX_LIMIT, SearchHit, snippet, tokens, normalize
from backend.documents.tex_text import flatten_math
from backend.llm.contracts import LLMError

logger = logging.getLogger(__name__)

BATCH_SIZE = 16
QUERY_TASK = "Given a question about a research document, retrieve the passages that answer it"

STATE_OFF = "off"
STATE_EMBEDDING = "embedding"
STATE_READY = "ready"
STATE_FAILED = "failed"


# ---------------------------------------------------------------- model instructions


@dataclass(frozen=True)
class Prompts:
    query: str  # with {text}
    document: str  # with {text} and {title}


_PROMPTS: tuple[tuple[str, Prompts], ...] = (
    ("qwen3-embedding", Prompts(f"Instruct: {QUERY_TASK}\nQuery: {{text}}", "{text}")),
    ("embeddinggemma", Prompts("task: search result | query: {text}", "title: {title} | text: {text}")),
    ("nomic-embed", Prompts("search_query: {text}", "search_document: {text}")),
    ("e5", Prompts("query: {text}", "passage: {text}")),
    ("snowflake-arctic-embed", Prompts("Represent this sentence for searching relevant passages: {text}", "{text}")),
    ("mxbai-embed", Prompts("Represent this sentence for searching relevant passages: {text}", "{text}")),
)
_PLAIN = Prompts("{text}", "{text}")


def prompts_for(model: str) -> Prompts:
    """The query/passage instructions a model was trained with (none for unknown models)."""
    name = model.rsplit("/", 1)[-1].casefold()
    return next((prompts for marker, prompts in _PROMPTS if marker in name), _PLAIN)


def document_input(model: str, text: str, title: str | None = None) -> str:
    # TeX reads as text ("\(0.45 \pm 0.01\)" as "0.45 ± 0.01"), as in keyword search.
    return prompts_for(model).document.format(text=flatten_math(text), title=title or "none")


def query_input(model: str, query: str) -> str:
    return prompts_for(model).query.format(text=query)


def model_key(connection_id: int, model: str) -> str:
    return f"{connection_id}:{model}"


def normalized_matrix(vectors: list[list[float]]) -> np.ndarray:
    matrix = np.asarray(vectors, dtype=np.float32)
    if matrix.ndim != 2 or not matrix.size:
        raise LLMError("The embedding model returned no vectors.", 502)
    norms = np.linalg.norm(matrix, axis=1, keepdims=True)
    return matrix / np.where(norms == 0, 1, norms)


# ---------------------------------------------------------------- embedding calls


@dataclass(frozen=True)
class EmbeddingModel:
    connection_id: int
    model: str

    @property
    def key(self) -> str:
        return model_key(self.connection_id, self.model)


def project_model(project: Project | None) -> EmbeddingModel | None:
    if project is None or project.embedding_connection_id is None or not project.embedding_model:
        return None
    return EmbeddingModel(project.embedding_connection_id, project.embedding_model)


class Embedder:
    """Embeds texts with a connection's model. `resolve(connection_id)` gives (id, provider, config)."""

    def __init__(self, resolve: Callable[[int], tuple[str, Any, Any]]):
        self.resolve = resolve

    def embed(self, model: EmbeddingModel, texts: list[str]) -> np.ndarray:
        _provider_id, provider, config = self.resolve(model.connection_id)
        return normalized_matrix(provider.embed(config, model.model, texts))


# ---------------------------------------------------------------- background indexing


def _ready_chunks(project_id: int):
    return (
        db.session.query(DocumentChunk)
        .join(Document, Document.id == DocumentChunk.document_id)
        .filter(DocumentChunk.project_id == project_id, Document.index_status == "ready")
    )


class EmbeddingIndexer:
    """One worker thread that embeds projects' missing chunks, a batch at a time."""

    def __init__(self, app: Any, embedder: Embedder, *, batch_size: int = BATCH_SIZE):
        self.app = app
        self.embedder = embedder
        self.batch_size = batch_size
        self._queue: queue.Queue[int] = queue.Queue()
        self._queued: set[int] = set()
        self._active: int | None = None
        self._errors: dict[int, str] = {}
        self._lock = threading.Lock()
        self._thread: threading.Thread | None = None

    def enqueue(self, project_id: int) -> None:
        with self._lock:
            self._errors.pop(project_id, None)
            if project_id in self._queued:
                return
            self._queued.add(project_id)
            self._queue.put(project_id)
            if self._thread is None or not self._thread.is_alive():
                self._thread = threading.Thread(target=self._run, name="document-embedder", daemon=True)
                self._thread.start()

    def resume_all(self) -> int:
        """Queue every project with an embedding model (missing vectors are found per project)."""
        with self.app.app_context():
            ids = [
                project_id
                for (project_id,) in db.session.query(Project.id)
                .filter(Project.embedding_connection_id.isnot(None), Project.embedding_model.isnot(None))
                .order_by(Project.id)
            ]
        for project_id in ids:
            self.enqueue(project_id)
        return len(ids)

    def wait(self, timeout: float | None = None) -> bool:
        thread = self._thread
        if thread is None:
            return True
        self._queue.join() if timeout is None else thread.join(timeout)
        return self._queue.unfinished_tasks == 0

    def status(self, project_id: int) -> dict[str, Any]:
        """Embedding progress for the project's ready documents. Needs an app context."""
        project = db.session.get(Project, project_id)
        model = project_model(project)
        if model is None:
            return {"state": STATE_OFF, "connection_id": None, "model": None, "embedded": 0, "total": 0, "error": None}
        total = _ready_chunks(project_id).count()
        embedded = (
            _ready_chunks(project_id)
            .join(ChunkEmbedding, ChunkEmbedding.chunk_id == DocumentChunk.id)
            .filter(ChunkEmbedding.model_key == model.key)
            .count()
        )
        # Documents still being read will need vectors too.
        reading = (
            db.session.query(Document.id)
            .filter(Document.project_id == project_id, Document.index_status.in_(["pending", "extracting"]))
            .first()
            is not None
        )
        with self._lock:
            error = self._errors.get(project_id)
            busy = project_id in self._queued or self._active == project_id
        if error:
            state = STATE_FAILED
        elif embedded < total or busy or reading:
            state = STATE_EMBEDDING
        else:
            state = STATE_READY
        return {
            "state": state,
            "connection_id": model.connection_id,
            "model": model.model,
            "embedded": embedded,
            "total": total,
            "error": error,
        }

    def _run(self) -> None:
        while True:
            try:
                project_id = self._queue.get(timeout=1)
            except queue.Empty:
                with self._lock:
                    if self._queue.empty():
                        self._thread = None
                        return
                continue
            try:
                with self._lock:
                    self._queued.discard(project_id)
                    self._active = project_id
                self.embed_project(project_id)
            except Exception:
                logger.exception("Embedding project %s failed", project_id)
                with self._lock:
                    self._errors[project_id] = "Embedding failed unexpectedly; see the server log."
            finally:
                with self._lock:
                    self._active = None
                self._queue.task_done()

    def embed_project(self, project_id: int) -> None:
        with self.app.app_context():
            while True:
                project = db.session.get(Project, project_id)
                model = project_model(project)
                if model is None:
                    return
                batch = (
                    _ready_chunks(project_id)
                    .outerjoin(
                        ChunkEmbedding,
                        and_(ChunkEmbedding.chunk_id == DocumentChunk.id, ChunkEmbedding.model_key == model.key),
                    )
                    .filter(ChunkEmbedding.id.is_(None))
                    .with_entities(DocumentChunk.id, DocumentChunk.text, Document.filename)
                    .order_by(DocumentChunk.id)
                    .limit(self.batch_size)
                    .all()
                )
                if not batch:
                    return
                texts = [document_input(model.model, text, filename) for _id, text, filename in batch]
                try:
                    matrix = self.embedder.embed(model, texts)
                except LLMError as error:
                    db.session.rollback()
                    with self._lock:
                        self._errors[project_id] = error.message
                    return
                # The user may have switched models while this batch was embedding.
                db.session.expire_all()
                if project_model(db.session.get(Project, project_id)) != model:
                    continue
                db.session.add_all(
                    ChunkEmbedding(
                        chunk_id=chunk_id,
                        project_id=project_id,
                        model_key=model.key,
                        dim=int(matrix.shape[1]),
                        vector=matrix[row].tobytes(),
                    )
                    for row, (chunk_id, _text, _filename) in enumerate(batch)
                )
                db.session.commit()


def delete_other_models(project_id: int, keep: str | None) -> None:
    """Drop the project's vectors from models other than `keep` (all of them when None)."""
    stale = ChunkEmbedding.query.filter(ChunkEmbedding.project_id == project_id)
    if keep is not None:
        stale = stale.filter(ChunkEmbedding.model_key != keep)
    stale.delete(synchronize_session=False)


# ---------------------------------------------------------------- search


@dataclass
class _Matrix:
    signature: tuple
    rows: list[tuple]  # chunk id, document id, kind, text, page_start, page_end, char_start
    documents: np.ndarray
    vectors: np.ndarray


class NotConfigured(Exception):
    """The project has no embedding model."""


class SemanticSearch:
    def __init__(self, embedder: Embedder):
        self.embedder = embedder
        self._cache: dict[tuple[int, str], _Matrix] = {}
        self._lock = threading.Lock()

    def _vectors_query(self, project_id: int, key: str):
        return (
            db.session.query(ChunkEmbedding)
            .join(DocumentChunk, DocumentChunk.id == ChunkEmbedding.chunk_id)
            .join(Document, Document.id == DocumentChunk.document_id)
            .filter(
                ChunkEmbedding.project_id == project_id,
                ChunkEmbedding.model_key == key,
                Document.index_status == "ready",
            )
        )

    def _matrix(self, project_id: int, key: str) -> _Matrix | None:
        signature = tuple(
            self._vectors_query(project_id, key)
            .with_entities(func.count(ChunkEmbedding.id), func.max(ChunkEmbedding.id))
            .one()
        )
        with self._lock:
            cached = self._cache.get((project_id, key))
            if cached and cached.signature == signature:
                return cached
        if not signature[0]:
            return None
        found = (
            self._vectors_query(project_id, key)
            .with_entities(
                DocumentChunk.id, DocumentChunk.document_id, DocumentChunk.kind, DocumentChunk.text,
                DocumentChunk.page_start, DocumentChunk.page_end, DocumentChunk.char_start,
                ChunkEmbedding.vector,
            )
            .order_by(DocumentChunk.document_id, DocumentChunk.ordinal)
            .all()
        )
        dims = {len(row[7]) for row in found}
        if len(dims) != 1:  # Mixed vector sizes: the model changed under the same name.
            found = [row for row in found if len(row[7]) == len(found[-1][7])]
        matrix = _Matrix(
            signature=signature,
            rows=[tuple(row[:7]) for row in found],
            documents=np.fromiter((row[1] for row in found), dtype=np.int64, count=len(found)),
            vectors=np.frombuffer(b"".join(row[7] for row in found), dtype=np.float32).reshape(len(found), -1),
        )
        with self._lock:
            self._cache[(project_id, key)] = matrix
        return matrix

    def search(
        self,
        project_id: int,
        query: Any,
        *,
        document_id: int | None = None,
        limit: int = DEFAULT_LIMIT,
    ) -> tuple[list[SearchHit], dict[str, int]]:
        """Best chunks first, and coverage {"embedded", "total"} of the project's chunks."""
        if not isinstance(query, str) or not query.strip():
            raise ValueError("query is required.")
        limit = max(1, min(int(limit), MAX_LIMIT))
        model = project_model(db.session.get(Project, project_id))
        if model is None:
            raise NotConfigured()
        total = _ready_chunks(project_id).count()
        matrix = self._matrix(project_id, model.key)
        if matrix is None:
            return [], {"embedded": 0, "total": total}
        query_vector = self.embedder.embed(model, [query_input(model.model, query.strip())])[0]
        if query_vector.shape[0] != matrix.vectors.shape[1]:
            raise LLMError("The embedding model's vectors changed size; re-embed the documents.", 409)
        scores = matrix.vectors @ query_vector
        if document_id is not None:
            scores = np.where(matrix.documents == document_id, scores, -np.inf)
        count = min(limit, int(np.isfinite(scores).sum()))
        if count == 0:
            return [], {"embedded": len(matrix.rows), "total": total}
        top = np.argpartition(-scores, count - 1)[:count]
        top = top[np.argsort(-scores[top], kind="stable")]

        filenames = dict(
            db.session.query(Document.id, Document.filename)
            .filter(Document.id.in_({matrix.rows[i][1] for i in top}))
            .all()
        )
        terms = list(dict.fromkeys(tokens(normalize(query))))
        hits = []
        for position in top:
            chunk_id, doc_id, kind, text, page_start, page_end, char_start = matrix.rows[position]
            hits.append(SearchHit(
                chunk_id=chunk_id,
                document_id=doc_id,
                filename=filenames.get(doc_id, ""),
                kind=kind,
                page_start=page_start,
                page_end=page_end,
                char_start=char_start,
                score=round(float(scores[position]), 4),
                snippet=snippet(text, kind, terms, []),
            ))
        return hits, {"embedded": len(matrix.rows), "total": total}
