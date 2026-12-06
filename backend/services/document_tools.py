"""Chat tools over the project's uploaded source documents (papers, notes)."""

from typing import Any, Callable

from backend.database import Document, db
from backend.documents.search import DEFAULT_LIMIT, MAX_LIMIT, KeywordSearch
from backend.llm.contracts import ToolDefinition
from backend.services.chat_service import LocalTool
from backend.tools.paging import page_text

LIST_DOCUMENTS_TOOL = "list_documents"
FIND_IN_DOCUMENTS_TOOL = "find_in_documents"
READ_DOCUMENT_TOOL = "read_document"
DOCUMENT_TOOL_NAMES = (LIST_DOCUMENTS_TOOL, FIND_IN_DOCUMENTS_TOOL, READ_DOCUMENT_TOOL)


def _project_documents(project_id: int) -> list[Document]:
    return (
        Document.query.filter_by(project_id=project_id)
        .order_by(Document.created_at, Document.id)
        .all()
    )


def has_documents(project_id: int) -> bool:
    return db.session.query(Document.id).filter_by(project_id=project_id).first() is not None


def _parse_document_id(project_id: int, value: Any) -> Document:
    if isinstance(value, bool) or not isinstance(value, (int, str)) or not str(value).strip().isdigit():
        raise ValueError("document_id must be a document id from list_documents.")
    document = db.session.get(Document, int(value))
    if document is None or document.project_id != project_id:
        raise ValueError(
            f"No document with id {value} in this project; call list_documents to see them."
        )
    return document


def list_documents(project_id: int, _arguments: dict[str, Any]) -> dict[str, Any]:
    documents = []
    for document in _project_documents(project_id):
        entry = {
            "document_id": document.id,
            "filename": document.filename,
            "status": document.index_status,
            "pages": document.page_count,
        }
        if document.index_status == "failed" and document.index_error:
            entry["error"] = document.index_error
        documents.append(entry)
    if not documents:
        return {"documents": [], "note": "The user has not uploaded any source documents."}
    return {"documents": documents}


def find_in_documents(
    search: KeywordSearch,
) -> Callable[[int, dict[str, Any]], dict[str, Any]]:
    def run(project_id: int, arguments: dict[str, Any]) -> dict[str, Any]:
        document_id = arguments.get("document_id")
        if document_id is not None:
            document_id = _parse_document_id(project_id, document_id).id
        limit = arguments.get("limit", DEFAULT_LIMIT)
        if isinstance(limit, bool) or not isinstance(limit, int):
            raise ValueError(f"limit must be a whole number from 1 to {MAX_LIMIT}.")
        hits, exact = search.search(
            project_id, arguments.get("text"), document_id=document_id, limit=limit
        )
        result: dict[str, Any] = {"results": [hit.to_dict() for hit in hits]}
        if exact is False:
            result["note"] = (
                "No document contains the quoted text exactly; these are the closest matches."
            )
        if not hits:
            pending = [
                document.filename
                for document in _project_documents(project_id)
                if document.index_status in {"pending", "extracting"}
            ]
            result["note"] = "No matches. Try other words, numbers or names."
            if pending:
                result["note"] += " Still being indexed: " + ", ".join(pending) + "."
        return result

    return run


def read_document(project_id: int, arguments: dict[str, Any], store: Any) -> dict[str, Any]:
    document = _parse_document_id(project_id, arguments.get("document_id"))
    if document.index_status != "ready":
        raise ValueError(
            f"{document.filename} is not readable yet (status: {document.index_status})."
        )
    offset = arguments.get("offset", 0)
    if isinstance(offset, bool) or not isinstance(offset, int) or offset < 0:
        raise ValueError("offset must be a whole number of characters, 0 or more.")
    max_chars = arguments.get("max_chars")
    text = store.read_text(project_id, document.stored_name)
    if offset > 0 and offset >= len(text):
        raise ValueError("offset is past the end of the document.")
    content, next_offset = page_text(text, offset, max_chars)
    return {
        "filename": document.filename,
        "page": document.page_of(offset),
        "content": content,
        "offset": offset,
        "next_offset": next_offset,
        "total_chars": len(text),
        "truncated": next_offset is not None,
    }


def document_tools(store_lookup: Callable[[], Any], search: KeywordSearch | None = None) -> list[LocalTool]:
    """The tools, offered only when the open project has uploaded documents."""
    search = search or KeywordSearch()
    return [
        LocalTool(
            definition=ToolDefinition(
                name=LIST_DOCUMENTS_TOOL,
                description=(
                    "List the source documents the user uploaded to this project (papers, "
                    "notes), with their document_id, page count and indexing status."
                ),
                input_schema={"type": "object", "properties": {}, "additionalProperties": False},
            ),
            run=list_documents,
            available=has_documents,
        ),
        LocalTool(
            definition=ToolDefinition(
                name=FIND_IN_DOCUMENTS_TOOL,
                description=(
                    "Search the user's uploaded source documents by keywords. Use it for exact "
                    "numbers, names, terms, results from tables, or a passage you know the "
                    "wording of; put text that must appear word for word in double quotes. "
                    "Returns the best passages with filename, page and offset; tables come "
                    "back whole. Call read_document with the offset to read more around a "
                    "passage."
                ),
                input_schema={
                    "type": "object",
                    "properties": {
                        "text": {
                            "type": "string",
                            "description": "Keywords, numbers or names to look for.",
                        },
                        "document_id": {
                            "type": "integer",
                            "description": "Only search this document (from list_documents).",
                        },
                        "limit": {
                            "type": "integer",
                            "description": f"How many passages to return (1-{MAX_LIMIT}, default {DEFAULT_LIMIT}).",
                        },
                    },
                    "required": ["text"],
                    "additionalProperties": False,
                },
            ),
            run=find_in_documents(search),
            available=has_documents,
        ),
        LocalTool(
            definition=ToolDefinition(
                name=READ_DOCUMENT_TOOL,
                description=(
                    "Read an uploaded source document's text from a character offset (0 for "
                    "the start, or a passage's offset from find_in_documents). Long documents "
                    "come back in parts: when truncated is true, call again with offset set "
                    "to next_offset."
                ),
                input_schema={
                    "type": "object",
                    "properties": {
                        "document_id": {
                            "type": "integer",
                            "description": "The document to read (from list_documents).",
                        },
                        "offset": {
                            "type": "integer",
                            "description": "Character offset to start reading at (default 0).",
                        },
                    },
                    "required": ["document_id"],
                    "additionalProperties": False,
                },
            ),
            run=lambda project_id, arguments: read_document(project_id, arguments, store_lookup()),
            available=has_documents,
        ),
    ]
