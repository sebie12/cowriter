import bisect
import os

from sqlalchemy import false

from .extensions import db


def _isoformat(value):
    return value.isoformat() if value else None


provider_auth_methods = db.Table(
    "provider_auth_methods",
    db.Column("provider_id", db.Integer, db.ForeignKey("providers.id"), primary_key=True),
    db.Column("auth_method_id", db.Integer, db.ForeignKey("auth_methods.id"), primary_key=True),
)


class ProviderConnection(db.Model):
    __tablename__ = "provider_connections"
    __table_args__ = (
        db.Index(
            "uq_provider_connections_provider_account",
            "provider",
            "account_id",
            unique=True,
        ),
    )

    id = db.Column(db.Integer, primary_key=True)
    provider = db.Column(db.String(50), nullable=False)
    account_id = db.Column(db.String(100), nullable=False)
    account_label = db.Column(db.String(100), nullable=False)
    endpoint_url = db.Column(db.String(2048), nullable=True)
    status = db.Column(db.String(20), nullable=False, default="disconnected")
    expires_at = db.Column(db.DateTime, nullable=True)

    auth_method_id = db.Column(
        db.Integer,
        db.ForeignKey("auth_methods.id"),
        nullable=False)
    auth_method = db.relationship("AuthMethod")

    created_at = db.Column(
        db.DateTime,
        default=db.func.current_timestamp()
    )

    updated_at = db.Column(
        db.DateTime,
        default=db.func.current_timestamp(),
        onupdate=db.func.current_timestamp()
    )


class Provider(db.Model):
    __tablename__ = "providers"

    id = db.Column(db.Integer, primary_key=True)
    name = db.Column(db.String(50), nullable=False, unique=True)
    description = db.Column(db.String(255), nullable=True)

    auth_methods = db.relationship(
        "AuthMethod",
        secondary=provider_auth_methods,
        back_populates="providers"
    )

    def __str__(self):
        return self.name


class AuthMethod(db.Model):
    __tablename__ = "auth_methods"
    __table_args__ = (
        db.Index("ix_auth_methods_method_name", "method_name", unique=True),
    )

    id = db.Column(db.Integer, primary_key=True)
    method_name = db.Column(db.String(50), nullable=False)
    description = db.Column(db.String(255), nullable=True)

    providers = db.relationship(
        "Provider",
        secondary=provider_auth_methods,
        back_populates="auth_methods"
    )

    def __str__(self):
        return self.method_name

class Project(db.Model):
    __tablename__ = "projects"

    id = db.Column(db.Integer, primary_key=True)
    name = db.Column(db.String(200), nullable=False, unique=True)
    description = db.Column(db.Text, nullable=True)
    path = db.Column(db.String(255), nullable=True, unique=True)
    language = db.Column(db.String(10), nullable=True, default="en")
    # Structured writing settings; `description` is the prose rendered from them.
    settings = db.Column(db.JSON, nullable=True)
    # Replaced chat prompt sections, keyed like SystemPrompts' CHAT_PROMPT_SECTIONS.
    prompt_overrides = db.Column(db.JSON, nullable=True)
    draft = db.Column(db.JSON, nullable=True)
    # Embedding model for semantic search over the project's documents (unset: keyword only).
    embedding_connection_id = db.Column(
        db.Integer,
        db.ForeignKey("provider_connections.id", ondelete="SET NULL"),
        nullable=True,
    )
    embedding_model = db.Column(db.String(200), nullable=True)

    conversations = db.relationship(
        "Conversation",
        back_populates="project",
        cascade="all, delete-orphan",
        order_by=lambda: (Conversation.created_at, Conversation.id),
        passive_deletes=True,
    )

    # Not passive: the ORM deletes them with the project (the ON DELETE CASCADE covers bulk deletes).
    documents = db.relationship(
        "Document",
        back_populates="project",
        cascade="all, delete-orphan",
        order_by=lambda: (Document.created_at, Document.id),
    )

    # Not passive: the ORM deletes them with the project (the ON DELETE CASCADE covers bulk deletes).
    memories = db.relationship(
        "Memory",
        back_populates="project",
        cascade="all, delete-orphan",
        order_by=lambda: (Memory.created_at, Memory.id),
    )

    created_at = db.Column(
        db.DateTime,
        default=db.func.current_timestamp()
    )

    opened_at = db.Column(
        db.DateTime,
        default=db.func.current_timestamp()
    )

    updated_at = db.Column(
        db.DateTime,
        default=db.func.current_timestamp(),
        onupdate=db.func.current_timestamp()
    )

    def __str__(self):
        return self.name

    def to_dict(self):
        return {
            "id": self.id,
            "name": self.name,
            "description": self.description,
            "settings": self.settings,
            "prompt_overrides": self.prompt_overrides or {},
            "conversations": [
                conversation.to_dict() for conversation in self.conversations
            ],
            "path": self.path,
            # The folder can be moved or deleted outside the app; the sidebar offers to locate it.
            "path_missing": bool(self.path) and not os.path.isdir(self.path),
            "draft": self.draft,
            "embedding": (
                {"connection_id": self.embedding_connection_id, "model": self.embedding_model}
                if self.embedding_connection_id is not None and self.embedding_model
                else None
            ),
            "created_at": _isoformat(self.created_at),
            "updated_at": _isoformat(self.updated_at),
            "opened_at": _isoformat(self.opened_at),
        }

class Conversation(db.Model):
    __tablename__ = "conversations"

    id = db.Column(db.Integer, primary_key=True)
    project_id = db.Column(
        db.Integer,
        db.ForeignKey("projects.id", ondelete="CASCADE"),
        nullable=False,
        index=True,
    )

    project = db.relationship("Project", back_populates="conversations")

    messages = db.relationship(
        "Message",
        back_populates="conversation",
        cascade="all, delete-orphan",
        order_by=lambda: (Message.created_at, Message.id),
        passive_deletes=True,
    )

    tool_calls = db.relationship(
        "ToolCall",
        back_populates="conversation",
        cascade="all, delete-orphan",
        order_by=lambda: (ToolCall.created_at, ToolCall.id),
        passive_deletes=True,
    )

    created_at = db.Column(
        db.DateTime,
        default=db.func.current_timestamp()
    )

    updated_at = db.Column(
        db.DateTime,
        default=db.func.current_timestamp(),
        onupdate=db.func.current_timestamp()
    )

    def __str__(self):
        return f"Conversation {self.id} in Project {self.project_id}"

    def to_dict(self):
        return {
            "id": self.id,
            "project_id": self.project_id,
            "messages": [message.to_dict() for message in self.messages],
            "tool_calls": [tool_call.to_dict() for tool_call in self.tool_calls],
            "created_at": _isoformat(self.created_at),
            "updated_at": _isoformat(self.updated_at),
        }


class Message(db.Model):
    __tablename__ = "messages"

    id = db.Column(db.Integer, primary_key=True)
    role = db.Column(db.String(20), nullable=False)
    content = db.Column(db.Text, nullable=False)

    conversation_id = db.Column(
        db.Integer,
        db.ForeignKey("conversations.id", ondelete="CASCADE"),
        nullable=False,
        index=True,
    )
    conversation = db.relationship("Conversation", back_populates="messages")

    created_at = db.Column(
        db.DateTime,
        default=db.func.current_timestamp()
    )

    updated_at = db.Column(
        db.DateTime,
        default=db.func.current_timestamp(),
        onupdate=db.func.current_timestamp()
    )

    def __str__(self):
        return f"Message {self.id} in Conversation {self.conversation_id}"

    def to_dict(self):
        return {
            "id": self.id,
            "conversation_id": self.conversation_id,
            "role": self.role,
            "content": self.content,
            "created_at": _isoformat(self.created_at),
            "updated_at": _isoformat(self.updated_at),
        }

class ToolCall(db.Model):
    __tablename__ = "tool_calls"

    id = db.Column(db.Integer, primary_key=True)
    provider_call_id = db.Column(db.String(255), nullable=True)
    tool_name = db.Column(db.String(100), nullable=False)
    input_data = db.Column(db.JSON, nullable=False)
    output_data = db.Column(db.JSON, nullable=True)
    status = db.Column(db.String(20), nullable=False, default="pending")
    error = db.Column(db.Text, nullable=True)
    # The model that asked for the call; null for calls recorded before this was tracked.
    provider = db.Column(db.String(50), nullable=True)
    model = db.Column(db.String(255), nullable=True)

    conversation_id = db.Column(
        db.Integer,
        db.ForeignKey("conversations.id", ondelete="CASCADE"),
        nullable=False,
        index=True,
    )
    conversation = db.relationship("Conversation", back_populates="tool_calls")

    created_at = db.Column(
        db.DateTime,
        default=db.func.current_timestamp()
    )
    completed_at = db.Column(db.DateTime, nullable=True)

    def __str__(self):
        return f"Tool Call {self.id} in Conversation {self.conversation_id}"

    def to_dict(self):
        return {
            "id": self.id,
            "conversation_id": self.conversation_id,
            "provider_call_id": self.provider_call_id,
            "tool_name": self.tool_name,
            "input_data": self.input_data,
            "output_data": self.output_data,
            "status": self.status,
            "error": self.error,
            "provider": self.provider,
            "model": self.model,
            "created_at": _isoformat(self.created_at),
            "completed_at": _isoformat(self.completed_at),
        }


class ModelCall(db.Model):
    """One provider call made for a chat (each tool round counts), with its token use."""

    __tablename__ = "model_calls"

    id = db.Column(db.Integer, primary_key=True)
    conversation_id = db.Column(
        db.Integer,
        db.ForeignKey("conversations.id", ondelete="CASCADE"),
        nullable=False,
        index=True,
    )
    provider = db.Column(db.String(50), nullable=False)
    model = db.Column(db.String(255), nullable=False)
    # Null when the provider didn't report them.
    prompt_tokens = db.Column(db.Integer, nullable=True)
    completion_tokens = db.Column(db.Integer, nullable=True)
    created_at = db.Column(db.DateTime, default=db.func.current_timestamp())


class Document(db.Model):
    """A source file the user uploaded to a project; the bytes live in the DocumentStore."""

    __tablename__ = "documents"
    __table_args__ = (
        db.Index(
            "uq_documents_project_sha256",
            "project_id",
            "sha256",
            unique=True,
        ),
    )

    id = db.Column(db.Integer, primary_key=True)
    project_id = db.Column(
        db.Integer,
        db.ForeignKey("projects.id", ondelete="CASCADE"),
        nullable=False,
        index=True,
    )
    project = db.relationship("Project", back_populates="documents")

    filename = db.Column(db.String(255), nullable=False)
    stored_name = db.Column(db.String(64), nullable=False, unique=True)
    extension = db.Column(db.String(10), nullable=False)
    content_type = db.Column(db.String(100), nullable=False)
    size_bytes = db.Column(db.Integer, nullable=False)
    sha256 = db.Column(db.String(64), nullable=False)

    # Text extraction and search indexing, run in the background after upload.
    index_status = db.Column(db.String(20), nullable=False, default="pending", server_default="pending")
    index_error = db.Column(db.Text, nullable=True)
    # How the text was obtained (see backend/documents/extract.py), e.g. "layout-ocr".
    extraction = db.Column(db.String(20), nullable=True)
    pages_done = db.Column(db.Integer, nullable=False, default=0, server_default="0")
    page_count = db.Column(db.Integer, nullable=True)
    # Character offset where each page starts in the extracted text.
    page_starts = db.Column(db.JSON, nullable=True)
    indexed_at = db.Column(db.DateTime, nullable=True)

    # Bibliographic details shown in the sources list (backend/documents/metadata.py).
    # details_source: "file" while they are guesses read from the file, "user" once edited;
    # None until the document has been read.
    title = db.Column(db.String(300), nullable=True)
    authors = db.Column(db.JSON, nullable=True)
    year = db.Column(db.Integer, nullable=True)
    language = db.Column(db.String(8), nullable=True)
    details_source = db.Column(db.String(10), nullable=True)

    # Not passive: the ORM deletes them with the document (the ON DELETE CASCADE covers bulk deletes).
    chunks = db.relationship(
        "DocumentChunk",
        back_populates="document",
        cascade="all, delete-orphan",
        order_by=lambda: DocumentChunk.ordinal,
    )

    created_at = db.Column(
        db.DateTime,
        default=db.func.current_timestamp()
    )

    def __str__(self):
        return self.filename

    def page_of(self, offset):
        """The 1-based page holding a character offset of the extracted text."""
        starts = self.page_starts or [0]
        return max(1, bisect.bisect_right(starts, offset))

    def to_dict(self):
        return {
            "id": self.id,
            "project_id": self.project_id,
            "filename": self.filename,
            "extension": self.extension,
            "content_type": self.content_type,
            "size_bytes": self.size_bytes,
            "sha256": self.sha256,
            "index_status": self.index_status,
            "index_error": self.index_error,
            "extraction": self.extraction,
            "pages_done": self.pages_done or 0,
            "page_count": self.page_count,
            "indexed_at": _isoformat(self.indexed_at),
            "created_at": _isoformat(self.created_at),
            "title": self.title,
            "authors": list(self.authors or []),
            "year": self.year,
            "language": self.language,
            "details_source": self.details_source,
        }


class DocumentChunk(db.Model):
    """A searchable piece of a document's extracted text: a text window or one table."""

    __tablename__ = "document_chunks"
    __table_args__ = (
        db.Index("uq_document_chunks_document_ordinal", "document_id", "ordinal", unique=True),
    )

    id = db.Column(db.Integer, primary_key=True)
    document_id = db.Column(
        db.Integer,
        db.ForeignKey("documents.id", ondelete="CASCADE"),
        nullable=False,
        index=True,
    )
    document = db.relationship("Document", back_populates="chunks")
    # Denormalised so a project's chunks are found without joining documents.
    project_id = db.Column(db.Integer, nullable=False, index=True)

    ordinal = db.Column(db.Integer, nullable=False)
    kind = db.Column(db.String(10), nullable=False)  # text | table
    text = db.Column(db.Text, nullable=False)
    char_start = db.Column(db.Integer, nullable=False)
    char_end = db.Column(db.Integer, nullable=False)
    page_start = db.Column(db.Integer, nullable=False)
    page_end = db.Column(db.Integer, nullable=False)
    # Extra text indexed for keyword search but never shown: for a table read by the OCR model,
    # the PDF's own text of the table region, in case the model glued or misread words.
    search_text = db.Column(db.Text, nullable=True)

    # Not passive: the ORM deletes them with the chunk (the ON DELETE CASCADE covers bulk deletes).
    embeddings = db.relationship(
        "ChunkEmbedding",
        back_populates="chunk",
        cascade="all, delete-orphan",
    )


class ChunkEmbedding(db.Model):
    """A chunk's vector from one embedding model: L2-normalised float32 bytes."""

    __tablename__ = "chunk_embeddings"
    __table_args__ = (
        db.Index("uq_chunk_embeddings_chunk_model", "chunk_id", "model_key", unique=True),
        db.Index("ix_chunk_embeddings_project_model", "project_id", "model_key"),
    )

    id = db.Column(db.Integer, primary_key=True)
    chunk_id = db.Column(
        db.Integer,
        db.ForeignKey("document_chunks.id", ondelete="CASCADE"),
        nullable=False,
    )
    chunk = db.relationship("DocumentChunk", back_populates="embeddings")
    project_id = db.Column(db.Integer, nullable=False)
    # "<connection id>:<model>", so the same model name on two servers isn't mixed up.
    model_key = db.Column(db.String(255), nullable=False)
    dim = db.Column(db.Integer, nullable=False)
    vector = db.Column(db.LargeBinary, nullable=False)


class Memory(db.Model):
    """A fact the chat model (or the user) saved about a project, shown in its system prompt."""

    __tablename__ = "memories"
    __table_args__ = (
        db.Index("uq_memories_project_topic", "project_id", "topic", unique=True),
    )

    id = db.Column(db.Integer, primary_key=True)
    project_id = db.Column(
        db.Integer,
        db.ForeignKey("projects.id", ondelete="CASCADE"),
        nullable=False,
        index=True,
    )
    project = db.relationship("Project", back_populates="memories")

    topic = db.Column(db.String(100), nullable=False)
    content = db.Column(db.Text, nullable=False)
    # Hidden memories are kept but left out of the model's prompt.
    hidden = db.Column(db.Boolean, nullable=False, default=False, server_default=false())

    created_at = db.Column(
        db.DateTime,
        default=db.func.current_timestamp()
    )
    updated_at = db.Column(
        db.DateTime,
        default=db.func.current_timestamp(),
        onupdate=db.func.current_timestamp()
    )

    def __str__(self):
        return self.topic

    def to_dict(self):
        return {
            "id": self.id,
            "project_id": self.project_id,
            "topic": self.topic,
            "content": self.content,
            "hidden": bool(self.hidden),
            "created_at": _isoformat(self.created_at),
            "updated_at": _isoformat(self.updated_at),
        }


class Citation(db.Model):
    """A claim in the user's writing backed by one of the project's sources, cited as [number].

    Every citation of one document in a project shares its number, given in the order sources
    were first cited (IEEE style). Numbers are never reassigned: the draft's text holds them.
    """

    __tablename__ = "citations"
    __table_args__ = (
        db.Index("ix_citations_project_number", "project_id", "number"),
    )

    id = db.Column(db.Integer, primary_key=True)
    project_id = db.Column(
        db.Integer,
        db.ForeignKey("projects.id", ondelete="CASCADE"),
        nullable=False,
        index=True,
    )
    document_id = db.Column(
        db.Integer,
        db.ForeignKey("documents.id", ondelete="CASCADE"),
        nullable=False,
        index=True,
    )
    document = db.relationship("Document")
    number = db.Column(db.Integer, nullable=False)
    claim = db.Column(db.Text, nullable=False)
    # The source passage that supports the claim, and where it is.
    passage = db.Column(db.Text, nullable=True)
    chunk_id = db.Column(
        db.Integer,
        db.ForeignKey("document_chunks.id", ondelete="SET NULL"),
        nullable=True,
    )
    page = db.Column(db.Integer, nullable=True)
    # "draft": cited from the Work tab; "essay": imported from the project's LaTeX essay.
    origin = db.Column(db.String(10), nullable=False, default="draft", server_default="draft")
    # The essay's \cite key, for imported citations.
    cite_key = db.Column(db.String(200), nullable=True)

    created_at = db.Column(
        db.DateTime,
        default=db.func.current_timestamp()
    )

    def to_dict(self):
        return {
            "id": self.id,
            "project_id": self.project_id,
            "document_id": self.document_id,
            "number": self.number,
            "claim": self.claim,
            "passage": self.passage,
            "chunk_id": self.chunk_id,
            "page": self.page,
            "origin": self.origin,
            "cite_key": self.cite_key,
            "created_at": _isoformat(self.created_at),
        }
