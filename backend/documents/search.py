"""Keyword (BM25) search over a project's document chunks.

Matching folds case and accents ("educacion" finds "educación") and keeps numbers whole
("12,280", "1.75"). Text in quotes inside the query must appear verbatim. Each project's index
is built in memory on first use and rebuilt when its set of chunks changes.
"""

import math
import re
import threading
import unicodedata
from collections import Counter, defaultdict
from dataclasses import dataclass, field

from sqlalchemy import func

from backend.database import Document, DocumentChunk, db
from backend.documents.tex_text import flatten_math

K1 = 1.5
B = 0.75
DEFAULT_LIMIT = 5
MAX_LIMIT = 10
SNIPPET_CHARS = 500
MAX_TABLE_SNIPPET_CHARS = 2400

_TOKEN = re.compile(r"\d+(?:[.,]\d+)+|\w+")
_THOUSANDS = re.compile(r"^\d{1,3}(?:[.,]\d{3})+$")
_QUOTED = re.compile(r"[\"“”«»]([^\"“”«»]+)[\"“”«»]")
_COMBINING = re.compile(r"[̀-ͯ᪰-᫿᷀-᷿⃐-⃿︠-︯]")


def normalize(text: str) -> str:
    return _COMBINING.sub("", unicodedata.normalize("NFKD", text)).casefold()


def tokens(normalized: str) -> list[str]:
    found: list[str] = []
    for token in _TOKEN.findall(normalized):
        found.append(token)
        if _THOUSANDS.match(token):
            # "12,280" also matches "12280" (and "12.280", the pt/es spelling).
            found.append(re.sub(r"[.,]", "", token))
    return found


def _normalize_with_map(text: str) -> tuple[str, list[int]]:
    """Normalized text and, for each of its characters, the index it came from."""
    characters: list[str] = []
    origin: list[int] = []
    for index, character in enumerate(text):
        for part in _COMBINING.sub("", unicodedata.normalize("NFKD", character)).casefold():
            characters.append(part)
            origin.append(index)
    return "".join(characters), origin


@dataclass(frozen=True)
class SearchHit:
    chunk_id: int
    document_id: int
    filename: str
    kind: str
    page_start: int
    page_end: int
    char_start: int
    score: float
    snippet: str

    def to_dict(self) -> dict:
        pages = (
            str(self.page_start)
            if self.page_start == self.page_end
            else f"{self.page_start}-{self.page_end}"
        )
        return {
            "document_id": self.document_id,
            "filename": self.filename,
            "pages": pages,
            "kind": self.kind,
            "offset": self.char_start,
            "text": self.snippet,
        }


@dataclass
class _Index:
    rows: list[tuple] = field(default_factory=list)  # (id, document_id, kind, text, p0, p1, start)
    flat: list[str] = field(default_factory=list)  # normalized, whitespace collapsed
    lengths: list[int] = field(default_factory=list)
    postings: dict[str, list[tuple[int, int]]] = field(default_factory=dict)

    @property
    def average_length(self) -> float:
        return (sum(self.lengths) / len(self.lengths)) if self.lengths else 0.0

    def idf(self, term: str) -> float:
        frequency = len(self.postings.get(term, ()))
        return math.log(1 + (len(self.rows) - frequency + 0.5) / (frequency + 0.5))

    def rank(
        self,
        query: str,
        *,
        document_id: int | None = None,
        limit: int = DEFAULT_LIMIT,
    ) -> tuple[list[tuple[int, float]], bool | None, list[str], list[str]]:
        """(position, score) best first, whether quoted text was found, the terms and phrases."""
        if not isinstance(query, str) or not query.strip():
            raise ValueError("text is required.")
        normalized_query = normalize(query)
        terms = list(dict.fromkeys(tokens(normalized_query)))
        if not terms:
            raise ValueError("text has no searchable words or numbers.")

        candidates = range(len(self.rows))
        if document_id is not None:
            candidates = [i for i in candidates if self.rows[i][1] == document_id]
        phrases = [" ".join(phrase.split()) for phrase in _QUOTED.findall(normalized_query)]
        phrases = [phrase for phrase in phrases if phrase]
        exact: bool | None = None
        if phrases:
            matching = [i for i in candidates if all(phrase in self.flat[i] for phrase in phrases)]
            exact = bool(matching)
            if matching:
                candidates = matching
        allowed = set(candidates)

        scores: dict[int, float] = defaultdict(float)
        average = self.average_length or 1.0
        for term in terms:
            idf = self.idf(term)
            for position, count in self.postings.get(term, ()):
                if position not in allowed:
                    continue
                norm = K1 * (1 - B + B * self.lengths[position] / average)
                scores[position] += idf * count * (K1 + 1) / (count + norm)
        if exact:
            for position in allowed:
                scores.setdefault(position, 0.0)
        ranked = sorted(scores.items(), key=lambda item: (-item[1], item[0]))[:limit]
        return ranked, exact, terms, phrases


def build_index(rows: list[tuple]) -> _Index:
    """An in-memory BM25 index over (id, document_id, kind, text, page_start, page_end, char_start)
    rows, optionally followed by a search_text that is indexed but never shown."""
    index = _Index(rows=rows)
    postings: dict[str, list[tuple[int, int]]] = defaultdict(list)
    for position, row in enumerate(rows):
        # TeX math is indexed as it reads (r"\(0.45 \pm 0.01\)" as "0.45 ± 0.01").
        searchable = row[3] if len(row) < 8 or not row[7] else f"{row[3]}\n{row[7]}"
        normalized = normalize(flatten_math(searchable))
        index.flat.append(" ".join(normalized.split()))
        counts = Counter(tokens(normalized))
        index.lengths.append(sum(counts.values()))
        for term, count in counts.items():
            postings[term].append((position, count))
    index.postings = dict(postings)
    return index


class KeywordSearch:
    def __init__(self):
        self._cache: dict[int, tuple[tuple, _Index]] = {}
        self._lock = threading.Lock()

    def _chunk_query(self, project_id: int):
        return (
            db.session.query(DocumentChunk)
            .join(Document, Document.id == DocumentChunk.document_id)
            .filter(DocumentChunk.project_id == project_id, Document.index_status == "ready")
        )

    def _index(self, project_id: int) -> _Index:
        signature = tuple(
            self._chunk_query(project_id)
            .with_entities(func.count(DocumentChunk.id), func.max(DocumentChunk.id))
            .one()
        )
        with self._lock:
            cached = self._cache.get(project_id)
            if cached and cached[0] == signature:
                return cached[1]
        rows = (
            self._chunk_query(project_id)
            .with_entities(
                DocumentChunk.id,
                DocumentChunk.document_id,
                DocumentChunk.kind,
                DocumentChunk.text,
                DocumentChunk.page_start,
                DocumentChunk.page_end,
                DocumentChunk.char_start,
                DocumentChunk.search_text,
            )
            .order_by(DocumentChunk.document_id, DocumentChunk.ordinal)
            .all()
        )
        index = build_index([tuple(row) for row in rows])
        with self._lock:
            self._cache[project_id] = (signature, index)
        return index

    def search(
        self,
        project_id: int,
        query: str,
        *,
        document_id: int | None = None,
        limit: int = DEFAULT_LIMIT,
    ) -> tuple[list[SearchHit], bool | None]:
        """Best chunks first, and whether the quoted text was found (None without quotes)."""
        limit = max(1, min(int(limit), MAX_LIMIT))
        index = self._index(project_id)
        ranked, exact, terms, phrases = index.rank(query, document_id=document_id, limit=limit)
        filenames = dict(
            db.session.query(Document.id, Document.filename)
            .filter(Document.id.in_({index.rows[position][1] for position, _ in ranked}))
            .all()
        ) if ranked else {}
        hits = []
        for position, score in ranked:
            chunk_id, doc_id, kind, text, page_start, page_end, char_start = index.rows[position][:7]
            hits.append(SearchHit(
                chunk_id=chunk_id,
                document_id=doc_id,
                filename=filenames.get(doc_id, ""),
                kind=kind,
                page_start=page_start,
                page_end=page_end,
                char_start=char_start,
                score=round(score, 4),
                snippet=snippet(text, kind, terms, phrases, index),
            ))
        return hits, exact


# Display formulas and inline math (also with markdown-escaped backslashes, as in tables).
_MATH_SPAN = re.compile(r"\$\$.+?\$\$|(\\\\?)\(.+?\1\)", re.DOTALL)


def _outside_math(text: str, start: int, end: int) -> tuple[int, int]:
    """Moves the snippet's edges out of formulas: half a formula can't be shown as math."""
    for match in _MATH_SPAN.finditer(text, max(0, start - SNIPPET_CHARS * 2), min(len(text), end + SNIPPET_CHARS * 2)):
        low, high = match.span()
        if low < start < high:
            start = low if end - low <= SNIPPET_CHARS * 2 else high
        if low < end < high:
            end = high if high - start <= SNIPPET_CHARS * 2 else low
    return start, max(start, end)


def snippet(text: str, kind: str, terms: list[str], phrases: list[str], index: _Index | None = None) -> str:
    """The part of a chunk around its best match; tables come whole (up to a cap)."""
    if kind == "table" or len(text) <= SNIPPET_CHARS:
        if len(text) <= MAX_TABLE_SNIPPET_CHARS:
            return text
        return text[:MAX_TABLE_SNIPPET_CHARS].rsplit("\n", 1)[0] + "\n…"
    normalized, origin = _normalize_with_map(text)
    weights = {term: (index.idf(term) if index else 1.0) for term in terms}
    matches: list[tuple[int, str]] = []
    for phrase in phrases:
        position = normalized.find(phrase)
        if position >= 0:
            matches.append((position, f"\0{phrase}"))
            weights[f"\0{phrase}"] = 100.0
    for term in terms:
        for match in re.finditer(rf"(?<!\w){re.escape(term)}(?!\w)", normalized):
            matches.append((match.start(), term))
    if not matches:
        center = 0
    else:
        half = SNIPPET_CHARS // 2
        center = max(
            (position for position, _ in matches),
            key=lambda position: sum(
                weights[term]
                for term in {term for other, term in matches if abs(other - position) <= half}
            ),
        )
    origin_center = origin[center] if origin else 0
    start = max(0, origin_center - SNIPPET_CHARS // 3)
    end = min(len(text), start + SNIPPET_CHARS)
    start = max(0, end - SNIPPET_CHARS)
    if start > 0:
        space = text.find(" ", start)
        start = space + 1 if 0 <= space < start + 40 else start
    if end < len(text):
        space = text.rfind(" ", end - 40, end)
        end = space if space > start else end
    start, end = _outside_math(text, start, end)
    return ("…" if start > 0 else "") + text[start:end].strip() + ("…" if end < len(text) else "")
