import os
import sys
from pathlib import Path

from flask import Flask, jsonify, request
from werkzeug.exceptions import RequestEntityTooLarge
from flask_admin.contrib.sqla import ModelView

# Allow the documented `python backend/app.py` entry point to use package imports.
if __name__ == "__main__" and not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from backend.admin_views import AuthMethodModelView, ProviderModelView
from backend.auth.credentials import CredentialStore
from backend.blueprints import (
    auth_methods_bp,
    chat_bp,
    projects_bp,
    provider_connections_bp,
    providers_bp,
    tool_calls_bp,
)
from backend.database import admin, db, migrate
from backend.database.catalog import ensure_provider_catalog
from backend.database.models import (
    AuthMethod,
    Citation,
    Conversation,
    Document,
    Message,
    Project,
    Provider,
    ProviderConnection,
    ToolCall,
)
from backend.services import (
    ChatService,
    ConversationService,
    ProofreadService,
    ToolCallService,
)
from backend.services.chat_history import ChatHistoryService
from backend.services.document_store import DocumentStore
from backend.services.document_tools import document_tools, has_documents, has_semantic_search
from backend.documents.embeddings import Embedder, EmbeddingIndexer, SemanticSearch
from backend.documents.indexer import DocumentIndexer
from backend.documents.search import KeywordSearch
from backend.services.project_suggestions import ProjectSuggestionService
from backend.services.citation_service import CitationService
from backend.services.corroboration_service import CorroborationService
from backend.prompts import SystemPrompts
from backend.services.chat_service import FollowUp
from backend.services.memory_service import SAVE_MEMORY_TOOL, MemoryService, save_memory_tool
from backend.services.project_settings import (
    project_prompt_overrides,
    update_project_settings_tool,
)

app = Flask(__name__)

app.config["SECRET_KEY"] = os.environ.get("FLASK_SECRET_KEY", "cowriter-dev-secret-key")
default_database_path = Path(__file__).resolve().parents[1] / "instance" / "database.db"
# SQLite creates the database file but not its parent directory.
default_database_path.parent.mkdir(parents=True, exist_ok=True)
app.config["SQLALCHEMY_DATABASE_URI"] = os.environ.get(
    "COWRITER_DATABASE_URI",
    f"sqlite:///{default_database_path}",
)
app.config["SQLALCHEMY_TRACK_MODIFICATIONS"] = True
MAX_UPLOAD_MEGABYTES = 50
app.config["MAX_CONTENT_LENGTH"] = MAX_UPLOAD_MEGABYTES * 1024 * 1024

db.init_app(app)
admin.init_app(app)
migrate.init_app(app, db, compare_type=True, render_as_batch=True)
# Resolved lazily: the chat service that owns provider connections is created just below.
embedder = Embedder(lambda connection_id: app.extensions["chat_service"].embedder_for_connection(connection_id))
app.extensions["semantic_search"] = SemanticSearch(embedder)
# One keyword index cache shared by the chat tools and the Documents tab's per-source search.
app.extensions["keyword_search"] = KeywordSearch()
app.extensions["chat_service"] = ChatService(
    connection_lookup=lambda connection_id: db.session.get(ProviderConnection, connection_id),
    credential_store=CredentialStore(),
    project_lookup=lambda project_id: db.session.get(Project, project_id),
    conversation_resolver=ConversationService().get_or_create_for_project,
    tool_call_service=ToolCallService(),
    local_tools=[
        update_project_settings_tool(),
        save_memory_tool(),
        *document_tools(
            lambda: app.extensions["document_store"],
            search=app.extensions["keyword_search"],
            semantic=app.extensions["semantic_search"],
        ),
    ],
    history_loader=lambda project_id: ChatHistoryService().timeline(project_id),
    follow_up=FollowUp(SAVE_MEMORY_TOOL, SystemPrompts.memory_follow_up()),
)
app.extensions["chat_history"] = ChatHistoryService()
app.extensions["memory_service"] = MemoryService()
app.extensions["prompt_overrides_lookup"] = project_prompt_overrides
app.extensions["documents_lookup"] = has_documents
app.extensions["semantic_search_lookup"] = has_semantic_search
app.extensions["proofread_service"] = ProofreadService(app.extensions["chat_service"])
app.extensions["project_suggestions"] = ProjectSuggestionService(app.extensions["chat_service"])
app.extensions["citation_service"] = CitationService()
app.extensions["corroboration_service"] = CorroborationService(
    app.extensions["chat_service"],
    app.extensions["semantic_search"],
    app.extensions["keyword_search"],
    app.extensions["citation_service"],
)
app.extensions["document_store"] = DocumentStore(
    os.environ.get("COWRITER_DOCUMENTS_DIR") or default_database_path.parent / "documents"
)
app.extensions["embedding_indexer"] = EmbeddingIndexer(app, embedder)
app.extensions["document_indexer"] = DocumentIndexer(
    app, app.extensions["document_store"], on_ready=app.extensions["embedding_indexer"].enqueue
)

# ===== BLUEPRINTS =====
app.register_blueprint(provider_connections_bp)
app.register_blueprint(providers_bp)
app.register_blueprint(auth_methods_bp)
app.register_blueprint(chat_bp)
app.register_blueprint(projects_bp)
app.register_blueprint(tool_calls_bp)

# The desktop app is a native client and sends no Origin, so no browser origin is
# allowed by default; COWRITER_ALLOWED_ORIGINS opts one in (comma-separated).
allowed_origins = {
    origin.strip()
    for origin in os.environ.get("COWRITER_ALLOWED_ORIGINS", "").split(",")
    if origin.strip()
}

@app.after_request
def add_cors_headers(response):
    origin = request.headers.get("Origin")
    if origin in allowed_origins:
        response.headers["Access-Control-Allow-Origin"] = origin
        response.headers["Access-Control-Allow-Headers"] = "Content-Type"
        response.headers["Access-Control-Allow-Methods"] = "GET,POST,PUT,DELETE,OPTIONS"
        response.headers.add("Vary", "Origin")
    return response


@app.errorhandler(RequestEntityTooLarge)
def request_too_large(_error):
    return jsonify({"error": f"The upload is larger than {MAX_UPLOAD_MEGABYTES} MB."}), 413


@app.get("/api/health")
def health():
    return jsonify({"status": "ok"})


admin.add_view(ProviderModelView(Provider, db))
admin.add_view(AuthMethodModelView(AuthMethod, db))
admin.add_view(ModelView(ProviderConnection, db))
admin.add_view(ModelView(Project, db))
admin.add_view(ModelView(Conversation, db))
admin.add_view(ModelView(Message, db))
admin.add_view(ModelView(ToolCall, db))
admin.add_view(ModelView(Document, db))
admin.add_view(ModelView(Citation, db))

if __name__ == "__main__":
    with app.app_context():
        ensure_provider_catalog(db)
    # With the debug reloader only the child process (WERKZEUG_RUN_MAIN) serves requests.
    if os.environ.get("WERKZEUG_RUN_MAIN") == "true":
        app.extensions["document_indexer"].resume_pending()
        app.extensions["document_indexer"].fill_missing_details()
        app.extensions["embedding_indexer"].resume_all()
    app.run(host="127.0.0.1", port=5000, debug=True)
