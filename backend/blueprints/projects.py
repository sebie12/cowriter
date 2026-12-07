from flask import Blueprint, current_app, jsonify, request, url_for
from sqlalchemy.exc import IntegrityError

from backend.llm import LLMError
from backend.database import Conversation, Document, Message, Project, db
from backend.services.document_store import DocumentError
from backend.services.chat_history import ChatHistoryService
from backend.services.memory_service import MemoryConflict, MemoryService
from backend.services.project_service import ProjectService
from backend.services.project_settings import (
    parse_prompt_overrides,
    parse_settings,
    parse_title,
    render_description,
)


projects_bp = Blueprint(
    "projects",
    __name__,
    url_prefix="/api/projects",
)
ALLOWED_MESSAGE_ROLES = {"system", "user", "assistant"}


def parse_project_description(description):
    """Return (settings, rendered description), or (None, None) when there are none."""
    if description is None:
        return None, None
    settings = parse_settings(description)
    return settings, render_description(settings)


def parse_project_payload(payload):
    if not isinstance(payload, dict):
        raise ValueError("Request body must be a JSON object.")

    name = payload.get("name")
    description = payload.get("description")
    conversation_payloads = payload.get("conversations", [])
    path = payload.get("path")

    name = parse_title(name)
    settings, description = parse_project_description(description)

    if path is not None and not isinstance(path, str):
        raise ValueError("path must be a string or null.")
    if isinstance(path, str):
        path = path.strip() or None
        if path and len(path) > 255:
            raise ValueError("path must be 255 characters or fewer.")
    if path is not None and Project.query.filter_by(path=path).first() is not None:
        raise ValueError("A project with this path already exists.")

    if not isinstance(conversation_payloads, list):
        raise ValueError("conversations must be an array.")

    conversations = []
    for conversation_payload in conversation_payloads:
        if not isinstance(conversation_payload, dict):
            raise ValueError("conversations contains an invalid conversation.")

        message_payloads = conversation_payload.get("messages", [])
        if not isinstance(message_payloads, list):
            raise ValueError("conversation.messages must be an array.")

        messages = []
        for message_payload in message_payloads:
            if not isinstance(message_payload, dict):
                raise ValueError("conversation.messages contains an invalid message.")
            role = message_payload.get("role")
            content = message_payload.get("content")
            if role not in ALLOWED_MESSAGE_ROLES:
                raise ValueError("message.role must be system, user, or assistant.")
            if not isinstance(content, str) or not content.strip():
                raise ValueError("message.content is required.")
            messages.append(Message(role=role, content=content.strip()))

        conversations.append(Conversation(messages=messages))

    return Project(
        name=name,
        description=description,
        settings=settings,
        path=path,
        conversations=conversations,
    )

@projects_bp.route("", methods=["GET"], strict_slashes=False)
def get_projects():
    projects = ProjectService().get_all_projects()
    return jsonify([project.to_dict() for project in projects])


@projects_bp.route("/<int:project_id>", methods=["GET"], strict_slashes=False)
def get_project(project_id):
    project = ProjectService().get_project_by_id(project_id)
    if not project:
        return jsonify({"error": "Project not found."}), 404
    return jsonify(project.to_dict())


@projects_bp.route("/<int:project_id>", methods=["DELETE"], strict_slashes=False)
def delete_project(project_id):
    project = ProjectService().get_project_by_id(project_id)
    if not project:
        return jsonify({"error": "Project not found."}), 404

    ProjectService().delete_project(project_id)
    store = current_app.extensions.get("document_store")
    if store is not None:
        store.delete_project(project_id)
    return jsonify({"message": "Project deleted successfully."}), 200

@projects_bp.route("", methods=["POST"], strict_slashes=False)
def create_project():
    try:
        project = parse_project_payload(request.get_json(silent=True))
    except ValueError as error:
        return jsonify({"error": str(error)}), 400

    try:
        ProjectService().create_project(project)
    except IntegrityError:
        return jsonify({"error": "A project with this name or path already exists."}), 409

    response = jsonify(project.to_dict())
    response.headers["Location"] = url_for("projects.get_project", project_id=project.id)
    return response, 201

@projects_bp.route("/<int:project_id>", methods=["PUT"], strict_slashes=False)
def update_project(project_id):
    """Partial update of the title, writing settings (`description`) and prompt overrides."""
    project = ProjectService().get_project_by_id(project_id)
    if not project:
        return jsonify({"error": "Project not found."}), 404
    payload = request.get_json(silent=True)
    if not isinstance(payload, dict):
        return jsonify({"error": "Request body must be a JSON object."}), 400
    unknown = set(payload) - {"name", "description", "prompt_overrides"}
    if unknown:
        return jsonify({"error": f"Unknown field: {', '.join(sorted(unknown))}."}), 400

    # Validate everything before touching the project so a rejected value changes nothing.
    try:
        name = parse_title(payload["name"]) if "name" in payload else None
        if "description" in payload:
            settings, description = parse_project_description(payload["description"])
        overrides = (
            parse_prompt_overrides(payload["prompt_overrides"])
            if "prompt_overrides" in payload
            else None
        )
    except ValueError as error:
        return jsonify({"error": str(error)}), 400

    if name is not None:
        project.name = name
    if "description" in payload:
        project.settings = settings
        project.description = description
    if overrides is not None:
        project.prompt_overrides = overrides or None
    try:
        db.session.commit()
    except IntegrityError:
        db.session.rollback()
        return jsonify({"error": "Another project already uses this name."}), 409
    return jsonify(project.to_dict()), 200


@projects_bp.post("/<int:project_id>/open")
def open_project(project_id):
    project = ProjectService().project_opened(project_id)
    if not project:
        return jsonify({"error": "Project not found."}), 404

    return jsonify(project.to_dict()), 200


@projects_bp.delete("/<int:project_id>/conversation")
def delete_conversation(project_id):
    project = ProjectService().get_project_by_id(project_id)
    if not project:
        return jsonify({"error": "Project not found."}), 404
    ChatHistoryService().clear(project_id)
    return ("", 204)


@projects_bp.get("/<int:project_id>/conversation/stats")
def conversation_stats(project_id):
    """Token use per model and tool use, for the project's chat."""
    project = ProjectService().get_project_by_id(project_id)
    if not project:
        return jsonify({"error": "Project not found."}), 404
    return jsonify(ChatHistoryService().stats(project_id)), 200


MAX_DRAFT_BYTES = 2_000_000


@projects_bp.put("/<int:project_id>/draft")
def save_draft(project_id):
    project = ProjectService().get_project_by_id(project_id)
    if not project:
        return jsonify({"error": "Project not found."}), 404

    payload = request.get_json(silent=True)
    if not isinstance(payload, dict) or "draft" not in payload:
        return jsonify({"error": "draft is required."}), 400
    draft = payload["draft"]
    if draft is not None and (not isinstance(draft, dict) or draft.get("type") != "doc"):
        return jsonify({"error": "draft must be an editor document or null."}), 400
    if len(request.get_data()) > MAX_DRAFT_BYTES:
        return jsonify({"error": "draft is too large."}), 413

    project.draft = draft
    db.session.commit()
    return jsonify({"draft": project.draft, "updated_at": project.to_dict()["updated_at"]})


def _document_store():
    return current_app.extensions["document_store"]


def _queue_indexing(document_id):
    """Hand the document to the background indexer; route tests run without one."""
    indexer = current_app.extensions.get("document_indexer")
    if indexer is not None:
        indexer.enqueue(document_id)


@projects_bp.get("/<int:project_id>/documents")
def list_documents(project_id):
    project = ProjectService().get_project_by_id(project_id)
    if not project:
        return jsonify({"error": "Project not found."}), 404
    return jsonify([document.to_dict() for document in project.documents])


@projects_bp.post("/<int:project_id>/documents")
def upload_document(project_id):
    project = ProjectService().get_project_by_id(project_id)
    if not project:
        return jsonify({"error": "Project not found."}), 404
    upload = request.files.get("file")
    if upload is None:
        return jsonify({"error": "file is required."}), 400

    store = _document_store()
    try:
        stored = store.save(project_id, upload.stream, upload.filename)
    except DocumentError as error:
        return jsonify({"error": str(error)}), 400

    existing = Document.query.filter_by(project_id=project_id, sha256=stored.sha256).first()
    if existing is not None:
        store.delete(project_id, stored.stored_name)
        return jsonify({"error": "This document is already uploaded.", "document": existing.to_dict()}), 409

    document = Document(
        project_id=project_id,
        filename=stored.filename,
        stored_name=stored.stored_name,
        extension=stored.extension,
        content_type=stored.content_type,
        size_bytes=stored.size_bytes,
        sha256=stored.sha256,
    )
    db.session.add(document)
    try:
        db.session.commit()
    except IntegrityError:
        db.session.rollback()
        store.delete(project_id, stored.stored_name)
        return jsonify({"error": "This document is already uploaded."}), 409
    except Exception:
        db.session.rollback()
        store.delete(project_id, stored.stored_name)
        raise
    _queue_indexing(document.id)
    return jsonify(document.to_dict()), 201


def _embedding_status(project_id):
    indexer = current_app.extensions.get("embedding_indexer")
    if indexer is None:  # Route tests run without one.
        project = db.session.get(Project, project_id)
        embedding = project.to_dict()["embedding"] or {}
        return {
            "state": "off" if not embedding else "embedding",
            "connection_id": embedding.get("connection_id"),
            "model": embedding.get("model"),
            "embedded": 0,
            "total": 0,
            "error": None,
        }
    return indexer.status(project_id)


@projects_bp.get("/<int:project_id>/documents/embedding")
def get_document_embedding(project_id):
    if db.session.get(Project, project_id) is None:
        return jsonify({"error": "Project not found."}), 404
    return jsonify(_embedding_status(project_id))


@projects_bp.put("/<int:project_id>/documents/embedding")
def set_document_embedding(project_id):
    """Pick the embedding model for semantic search ({"connection_id": null} turns it off).

    Saving the current model again retries embedding after an error.
    """
    project = db.session.get(Project, project_id)
    if project is None:
        return jsonify({"error": "Project not found."}), 404
    payload = request.get_json(silent=True)
    if not isinstance(payload, dict) or "connection_id" not in payload:
        return jsonify({"error": "connection_id is required (null turns semantic search off)."}), 400
    connection_id = payload["connection_id"]
    model = payload.get("model")

    from backend.documents.embeddings import delete_other_models, model_key

    if connection_id is None:
        project.embedding_connection_id = None
        project.embedding_model = None
        delete_other_models(project_id, keep=None)
        db.session.commit()
        return jsonify(_embedding_status(project_id))

    if isinstance(connection_id, bool) or not isinstance(connection_id, int):
        return jsonify({"error": "connection_id must be a connection id or null."}), 400
    if not isinstance(model, str) or not model.strip() or len(model.strip()) > 200:
        return jsonify({"error": "model is required."}), 400
    model = model.strip()
    try:
        current_app.extensions["chat_service"].embedder_for_connection(connection_id)
    except LLMError as error:
        return jsonify({"error": error.message}), error.status_code

    project.embedding_connection_id = connection_id
    project.embedding_model = model
    delete_other_models(project_id, keep=model_key(connection_id, model))
    db.session.commit()
    indexer = current_app.extensions.get("embedding_indexer")
    if indexer is not None:
        indexer.enqueue(project_id)
    return jsonify(_embedding_status(project_id))


@projects_bp.post("/<int:project_id>/documents/<int:document_id>/reindex")
def reindex_document(project_id, document_id):
    document = db.session.get(Document, document_id)
    if document is None or document.project_id != project_id:
        return jsonify({"error": "Document not found."}), 404
    if document.index_status == "extracting":
        return jsonify({"error": "This document is being indexed already."}), 409
    document.index_status = "pending"
    document.index_error = None
    document.pages_done = 0
    db.session.commit()
    _queue_indexing(document.id)
    return jsonify(document.to_dict()), 202


@projects_bp.delete("/<int:project_id>/documents/<int:document_id>")
def delete_document(project_id, document_id):
    document = db.session.get(Document, document_id)
    if document is None or document.project_id != project_id:
        return jsonify({"error": "Document not found."}), 404
    stored_name = document.stored_name
    db.session.delete(document)
    db.session.commit()
    _document_store().delete(project_id, stored_name)
    return ("", 204)


@projects_bp.get("/<int:project_id>/memories")
def list_memories(project_id):
    project = ProjectService().get_project_by_id(project_id)
    if not project:
        return jsonify({"error": "Project not found."}), 404
    return jsonify([memory.to_dict() for memory in MemoryService().for_project(project_id)])


@projects_bp.post("/<int:project_id>/memories")
def create_memory(project_id):
    project = ProjectService().get_project_by_id(project_id)
    if not project:
        return jsonify({"error": "Project not found."}), 404
    payload = request.get_json(silent=True)
    if not isinstance(payload, dict):
        return jsonify({"error": "Request body must be a JSON object."}), 400
    try:
        memory = MemoryService().create(
            project_id,
            payload.get("topic"),
            payload.get("content"),
            payload.get("hidden", False),
        )
    except MemoryConflict as error:
        return jsonify({"error": str(error)}), 409
    except ValueError as error:
        return jsonify({"error": str(error)}), 400
    return jsonify(memory.to_dict()), 201


@projects_bp.put("/<int:project_id>/memories/<int:memory_id>")
def update_memory(project_id, memory_id):
    service = MemoryService()
    memory = service.get(project_id, memory_id)
    if memory is None:
        return jsonify({"error": "Memory not found."}), 404
    payload = request.get_json(silent=True)
    if not isinstance(payload, dict):
        return jsonify({"error": "Request body must be a JSON object."}), 400
    try:
        memory = service.update(memory, payload)
    except MemoryConflict as error:
        return jsonify({"error": str(error)}), 409
    except ValueError as error:
        return jsonify({"error": str(error)}), 400
    return jsonify(memory.to_dict()), 200


@projects_bp.delete("/<int:project_id>/memories/<int:memory_id>")
def delete_memory(project_id, memory_id):
    service = MemoryService()
    memory = service.get(project_id, memory_id)
    if memory is None:
        return jsonify({"error": "Memory not found."}), 404
    service.delete(memory)
    return ("", 204)


@projects_bp.post("/<int:project_id>/proofread")
def proofread(project_id):
    project = ProjectService().get_project_by_id(project_id)
    if not project:
        return jsonify({"error": "Project not found."}), 404

    payload = request.get_json(silent=True)
    if not isinstance(payload, dict):
        return jsonify({"error": "Request body must be a JSON object."}), 400
    connection_id = payload.get("connection_id")
    provider = payload.get("provider")
    model = payload.get("model")
    text = payload.get("text")
    if isinstance(connection_id, bool) or not isinstance(connection_id, int) or connection_id < 1:
        return jsonify({"error": "connection_id is required."}), 400
    if not isinstance(provider, str) or not provider.strip():
        return jsonify({"error": "provider is required."}), 400
    if not isinstance(model, str) or not model.strip():
        return jsonify({"error": "model is required."}), 400
    if not isinstance(text, str):
        return jsonify({"error": "text is required."}), 400

    project_path = project.path.strip() if isinstance(project.path, str) and project.path.strip() else None
    try:
        review = current_app.extensions["proofread_service"].review(
            connection_id=connection_id,
            provider=provider.strip(),
            model=model.strip(),
            text=text,
            description=project.description,
            project_path=project_path,
        )
    except LLMError as error:
        return jsonify({"error": error.message}), error.status_code
    return jsonify(review)


@projects_bp.post("/suggest-settings")
def suggest_settings():
    """Ask the selected model for a new project's title and writing settings; nothing is saved."""
    payload = request.get_json(silent=True)
    if not isinstance(payload, dict):
        return jsonify({"error": "Request body must be a JSON object."}), 400
    connection_id = payload.get("connection_id")
    provider = payload.get("provider")
    model = payload.get("model")
    brief = payload.get("brief")
    path = payload.get("path")
    if isinstance(connection_id, bool) or not isinstance(connection_id, int) or connection_id < 1:
        return jsonify({"error": "connection_id is required."}), 400
    if not isinstance(provider, str) or not provider.strip():
        return jsonify({"error": "provider is required."}), 400
    if not isinstance(model, str) or not model.strip():
        return jsonify({"error": "model is required."}), 400
    if brief is not None and not isinstance(brief, str):
        return jsonify({"error": "brief must be a string or null."}), 400
    if path is not None and not isinstance(path, str):
        return jsonify({"error": "path must be a string or null."}), 400

    try:
        suggestion = current_app.extensions["project_suggestions"].suggest(
            connection_id=connection_id,
            provider=provider.strip(),
            model=model.strip(),
            brief=brief,
            project_path=path.strip() if isinstance(path, str) and path.strip() else None,
        )
    except LLMError as error:
        return jsonify({"error": error.message}), error.status_code
    return jsonify(suggestion)
