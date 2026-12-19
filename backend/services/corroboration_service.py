"""Checks a draft's claims against the project's sources and proposes citations.

1. The chat model picks the draft's factual claims (verbatim quotes, located like proofreading).
2. Each claim is searched in the project's sources by meaning (keywords without an embedding model).
3. The chat model judges whether one of the passages found supports or contradicts the claim:
   similarity alone can't tell a passage that backs a claim from one on the same topic.

Supported claims carry the number they would be cited with ([n], see CitationService).
"""

import json
import logging
import re
from typing import Any
from uuid import uuid4

from backend.database import Document, DocumentChunk, Project, db
from backend.documents.embeddings import NotConfigured, SemanticSearch
from backend.documents.search import KeywordSearch
from backend.llm.contracts import ChatRequest, LLMError
from backend.prompts import SystemPrompts
from backend.services.chat_service import ChatService
from backend.services.citation_service import CitationService
from backend.services.proofread_service import MAX_TEXT_LENGTH, _clean_text, _find_quote, context_tokens_for


MAX_CLAIMS = 12
PASSAGES_PER_CLAIM = 4
MAX_PASSAGE_CHARS = 1500
VERDICTS = {"supports", "contradicts", "unrelated"}
UNREADABLE_CLAIMS = "The model returned an unreadable list of claims; try again or a larger model."
_ALREADY_CITED = re.compile(
    r"(?:\s*\[\d+(?:\s*[,–-]\s*\d+)*\]|[\s~]*\\(?:cite[pt]?|citeal[tp]|autocite|textcite|parencite)\*?(?:\[[^\]]*\])*\{[^}]+\})"
)

CLAIMS_SCHEMA: dict[str, Any] = {
    "type": "object",
    "properties": {
        "claims": {
            "type": "array",
            "items": {
                "type": "object",
                "properties": {"quote": {"type": "string"}},
                "required": ["quote"],
            },
        },
    },
    "required": ["claims"],
}
JUDGE_SCHEMA: dict[str, Any] = {
    "type": "object",
    "properties": {
        "verdict": {"type": "string", "enum": sorted(VERDICTS)},
        "passage": {"type": ["integer", "null"]},
        "explanation": {"type": "string"},
    },
    "required": ["verdict", "passage", "explanation"],
}

logger = logging.getLogger(__name__)


def _json_object(content: Any) -> dict[str, Any] | None:
    if not isinstance(content, str):
        return None
    start, end = content.find("{"), content.rfind("}")
    if not 0 <= start < end:
        return None
    try:
        payload = json.loads(content[start:end + 1])
    except ValueError:
        return None
    return payload if isinstance(payload, dict) else None


_SENTENCE_END_CITATION = re.compile(
    r"(?:\[\d+(?:\s*[,–-]\s*\d+)*\]|\\(?:cite[pt]?|citeal[tp]|autocite|textcite|parencite)\*?(?:\[[^\]]*\])*\{[^}]+\})\s*$"
)


def _sentence_has_citation(text: str, start: int, end: int) -> bool:
    if _ALREADY_CITED.match(text, end) or _ALREADY_CITED.search(text[start:end].rstrip()[-40:]):
        return True
    i = end
    length = len(text)
    while i < length:
        ch = text[i]
        if ch == "\n":
            j = i + 1
            while j < length and text[j] in " \t\r":
                j += 1
            if j < length and text[j] == "\n":
                break
        if ch in "!?":
            break
        if ch == "." and (i + 1 >= length or not text[i + 1].isalnum()):
            break
        i += 1
    tail = text[end:i]
    return bool(_SENTENCE_END_CITATION.search(tail))


def locate_claims(text: str, claims: list[Any]) -> list[tuple[int, int]]:
    """Spans of the quoted claims in the draft, in order, without repeats or ones already cited."""
    spans: list[tuple[int, int]] = []
    for claim in claims[:MAX_CLAIMS]:
        quote = claim.get("quote") if isinstance(claim, dict) else None
        if not isinstance(quote, str) or not quote.strip():
            continue
        span = _find_quote(text, quote.strip(), 0)
        if span is None:
            continue
        start, end = span
        # Keep trailing punctuation out of the span: the citation goes before it.
        while end > start and text[end - 1] in ".;:!?,":
            end -= 1
        if _sentence_has_citation(text, start, end):
            continue
        if any(start < other_end and other_start < end for other_start, other_end in spans):
            continue
        spans.append((start, end))
    return sorted(spans)


class CorroborationService:
    def __init__(
        self,
        chat_service: ChatService,
        semantic: SemanticSearch,
        keyword: KeywordSearch,
        citations: CitationService | None = None,
    ):
        self.chat_service = chat_service
        self.semantic = semantic
        self.keyword = keyword
        self.citations = citations or CitationService()

    def check(
        self,
        *,
        project_id: int,
        connection_id: int,
        provider: str,
        model: str,
        text: str,
    ) -> dict[str, Any]:
        """{"findings": [...], "claims_checked": int, "note": str | None}."""
        if len(text) > MAX_TEXT_LENGTH:
            raise LLMError(f"The draft must be {MAX_TEXT_LENGTH} characters or fewer to check.", 413)
        if not text.strip():
            return {"findings": [], "claims_checked": 0, "note": None}

        llm, config = self.chat_service.resolve_provider(
            connection_id=connection_id,
            requested_provider=provider,
        )

        def ask(system_prompt: str, message: str, schema: dict[str, Any]) -> str:
            request = ChatRequest(
                connection_id=connection_id,
                provider=provider,
                model=model,
                message=message,
                system_prompt=system_prompt,
                json_schema=schema,
                context_tokens=context_tokens_for(system_prompt, message),
            )
            return llm.chat(request, config).message

        payload = _json_object(ask(
            SystemPrompts.corroboration_claims(MAX_CLAIMS),
            SystemPrompts.corroboration_claims_message(text),
            CLAIMS_SCHEMA,
        ))
        claims = payload.get("claims") if payload else None
        if not isinstance(claims, list):
            raise LLMError(UNREADABLE_CLAIMS, 502)
        spans = locate_claims(text, claims)

        notes: list[str] = []
        numbers = self.citations.numbers(project_id)
        existing_keys = self.citations.cite_keys(project_id)
        project = db.session.get(Project, project_id)
        project_path = project.path if project else None
        bib_keys = (
            self.citations.lookup_bib_keys(
                project_path,
                Document.query.filter_by(project_id=project_id).all(),
                existing_keys,
            )
            if project_path
            else {}
        )
        next_number = max(numbers.values(), default=0) + 1
        findings: list[dict[str, Any]] = []
        for start, end in spans:
            claim = text[start:end]
            passages, note = self._search(project_id, claim)
            if note and note not in notes:
                notes.append(note)
            if not passages:
                continue
            verdict = self._judge(ask, claim, passages)
            if verdict is None:
                continue
            kind, passage, explanation = verdict
            document_id = passage["document_id"]
            number = None
            cite_key = None
            if kind == "supports":
                number = numbers.get(document_id)
                if number is None:
                    number = numbers[document_id] = next_number
                    next_number += 1
                cite_key = bib_keys.get(document_id) or existing_keys.get(document_id)
            findings.append({
                "id": f"source-{uuid4()}",
                "verdict": kind,
                "start": start,
                "end": end,
                "quote": claim,
                "explanation": explanation,
                "document_id": document_id,
                "filename": passage["filename"],
                "chunk_id": passage["chunk_id"],
                "page": passage["page"],
                "passage": passage["text"],
                "number": number,
                "cite_key": cite_key,
            })
        return {
            "findings": findings,
            "claims_checked": len(spans),
            "note": " ".join(notes) or None,
        }

    def _search(self, project_id: int, claim: str) -> tuple[list[dict[str, Any]], str | None]:
        """The best passages for a claim, with their full text, and a note if search was degraded."""
        note = None
        try:
            hits, coverage = self.semantic.search(project_id, claim, limit=PASSAGES_PER_CLAIM)
            if coverage["embedded"] < coverage["total"]:
                note = (
                    f"Only {coverage['embedded']} of {coverage['total']} passages are searchable by meaning "
                    "so far; the rest were not checked."
                )
        except (NotConfigured, LLMError) as error:
            hits, _exact = self.keyword.search(project_id, claim, limit=PASSAGES_PER_CLAIM)
            reason = "no embedding model is set" if isinstance(error, NotConfigured) else error.message
            note = f"Sources were searched by keywords ({reason}), so reworded claims may be missed."
        if not hits:
            return [], note
        chunks = {
            chunk.id: chunk
            for chunk in DocumentChunk.query.filter(DocumentChunk.id.in_([hit.chunk_id for hit in hits]))
        }
        passages = []
        for hit in hits:
            chunk = chunks.get(hit.chunk_id)
            body = chunk.text if chunk else hit.snippet
            passages.append({
                "chunk_id": hit.chunk_id,
                "document_id": hit.document_id,
                "filename": hit.filename,
                "page": hit.page_start,
                "text": body[:MAX_PASSAGE_CHARS].strip(),
            })
        return passages, note

    @staticmethod
    def _judge(ask, claim: str, passages: list[dict[str, Any]]):
        """(verdict, passage, explanation) when a passage supports or contradicts the claim."""
        reply = ask(
            SystemPrompts.corroboration_judge(),
            SystemPrompts.corroboration_judge_message(claim, [passage["text"] for passage in passages]),
            JUDGE_SCHEMA,
        )
        payload = _json_object(reply)
        if payload is None:
            logger.warning("Unreadable corroboration verdict: %r", str(reply)[:1000])
            return None
        verdict = payload.get("verdict")
        index = payload.get("passage")
        if verdict not in VERDICTS or verdict == "unrelated":
            return None
        if isinstance(index, bool) or not isinstance(index, int) or not 1 <= index <= len(passages):
            return None
        return verdict, passages[index - 1], _clean_text(payload.get("explanation"), 1000) or ""


def has_ready_documents(project_id: int) -> bool:
    return (
        db.session.query(Document.id).filter_by(project_id=project_id, index_status="ready").first()
        is not None
    )
