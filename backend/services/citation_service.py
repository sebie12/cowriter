"""The project's citations: claims backed by its sources, numbered [n] in order of first citation.

A document keeps its number once cited, and the next new source gets the highest number plus
one. Numbers are never reassigned, since the draft's text holds them. Citations can also be
imported from the project's essay and matched to an uploaded source by title (and authors and
year): a LaTeX essay's \\cite keys are looked up in its .bib files, and a Word essay's citations
are read from its citation fields or its text and reference list (`docx_citations.py`).
"""

import difflib
import re
import unicodedata
from collections.abc import Sequence
from dataclasses import dataclass
from pathlib import Path
from typing import Any

from sqlalchemy import func

from backend.database import Citation, Document, DocumentChunk, db
from backend.services.essay_context import _COMMENT, _inline_includes, _inside, _tex_files, find_essay_file


MAX_CLAIM_CHARS = 2000
MAX_PASSAGE_CHARS = 4000
MAX_BIB_FILES = 20
# A .bib title must be this close to a source's title (difflib ratio on folded words) to match.
TITLE_MATCH = 0.85

_CITE = re.compile(r"\\(?:[a-zA-Z]*cite[a-zA-Z]*)\*?\s*(?:\[[^\]]*\]\s*){0,2}\{([^}]*)\}")
_BIBLIOGRAPHY = re.compile(r"\\(?:bibliography|addbibresource)\s*(?:\[[^\]]*\])?\s*\{([^}]+)\}")
_SENTENCE_END = re.compile(r"(?<=[.!?])\s+(?=[A-Z\\])|\n\s*\n")
_ENTRY = re.compile(r"@\s*([a-zA-Z]+)\s*[{(]\s*([^,\s]+)\s*,")


class CitationError(ValueError):
    """A request the service refuses, with the HTTP status to answer it with."""

    def __init__(self, message: str, status_code: int = 400):
        super().__init__(message)
        self.message = message
        self.status_code = status_code


@dataclass(frozen=True)
class BibEntry:
    key: str
    title: str | None
    authors: list[str]
    year: int | None
    # The whole reference as written, when the title couldn't be told apart (a Word essay's list).
    text: str | None = None


def fold(text: str) -> str:
    """Lowercase words without accents, braces or TeX commands, single-spaced."""
    text = re.sub(r"\\[a-zA-Z]+\s*", " ", text)
    text = unicodedata.normalize("NFKD", text)
    text = "".join(character for character in text if not unicodedata.combining(character))
    return " ".join(re.findall(r"\w+", text.casefold()))


def _surname(author: str) -> str:
    author = author.strip()
    if "," in author:
        return fold(author.split(",", 1)[0])
    words = fold(author).split()
    return words[-1] if words else ""


# ---------------------------------------------------------------------------- BibTeX


def _braced_value(source: str, start: int) -> tuple[str, int]:
    """The value starting at `start` ({...}, "..." or a bare word/number) and where it ends."""
    if start >= len(source):
        return "", start
    opener = source[start]
    if opener == "{":
        depth = 0
        for index in range(start, len(source)):
            if source[index] == "{":
                depth += 1
            elif source[index] == "}":
                depth -= 1
                if depth == 0:
                    return source[start + 1:index], index + 1
        return source[start + 1:], len(source)
    if opener == '"':
        depth = 0
        for index in range(start + 1, len(source)):
            character = source[index]
            if character == "{":
                depth += 1
            elif character == "}":
                depth -= 1
            elif character == '"' and depth == 0:
                return source[start + 1:index], index + 1
        return source[start + 1:], len(source)
    match = re.match(r"[^,}\s]+", source[start:])
    value = match.group(0) if match else ""
    return value, start + len(value)


def _entry_fields(body: str) -> dict[str, str]:
    fields: dict[str, str] = {}
    position = 0
    pattern = re.compile(r"\s*,?\s*([a-zA-Z_-]+)\s*=\s*")
    while position < len(body):
        match = pattern.match(body, position)
        if not match:
            break
        value, position = _braced_value(body, match.end())
        # "a" # "b" concatenations are rare in bibliographies; the first part is enough.
        fields[match.group(1).casefold()] = " ".join(value.replace("{", "").replace("}", "").split())
    return fields


def parse_bib(source: str) -> dict[str, BibEntry]:
    """BibTeX entries by key, with their title, authors and year."""
    entries: dict[str, BibEntry] = {}
    for match in _ENTRY.finditer(source):
        kind = match.group(1).casefold()
        if kind in {"comment", "string", "preamble"}:
            continue
        # The entry's body runs to its closing brace.
        depth = 1
        index = match.end()
        while index < len(source) and depth:
            if source[index] in "{(":
                depth += 1
            elif source[index] in "})":
                depth -= 1
            index += 1
        fields = _entry_fields(source[match.end():index - 1])
        year_match = re.search(r"\d{4}", fields.get("year") or fields.get("date") or "")
        authors = [
            author.strip()
            for author in re.split(r"\s+and\s+", fields.get("author", ""))
            if author.strip()
        ]
        entries[match.group(2)] = BibEntry(
            key=match.group(2),
            title=fields.get("title") or None,
            authors=authors,
            year=int(year_match.group(0)) if year_match else None,
        )
    return entries


# ---------------------------------------------------------------------------- the essay's \cite


@dataclass(frozen=True)
class EssayCite:
    key: str
    sentence: str


def _plain_sentence(source: str) -> str:
    """The LaTeX sentence as rough prose for the Citations tab."""
    text = _CITE.sub("", source)
    text = re.sub(r"\\(?:emph|textit|textbf|text)\s*\{([^}]*)\}", r"\1", text)
    text = re.sub(r"\\[a-zA-Z]+\*?(?:\[[^\]]*\])?(?:\{[^}]*\})?", "", text)
    text = text.replace("~", " ").replace("{", "").replace("}", "")
    text = " ".join(text.split()).strip()
    # The removed \cite leaves a space before the punctuation.
    return re.sub(r"\s+([.,;:!?])", r"\1", text)


def essay_cites(source: str) -> list[EssayCite]:
    """Every cited key in order of first appearance, each with the sentence that first cites it."""
    body = source
    begin = body.find("\\begin{document}")
    if begin >= 0:
        body = body[begin + len("\\begin{document}"):]
    found: dict[str, EssayCite] = {}
    for match in _CITE.finditer(body):
        starts = [boundary.end() for boundary in _SENTENCE_END.finditer(body, 0, match.start())]
        start = starts[-1] if starts else 0
        end_match = _SENTENCE_END.search(body, match.end())
        end = end_match.start() if end_match else len(body)
        sentence = _plain_sentence(body[start:end])[:MAX_CLAIM_CHARS]
        for key in match.group(1).split(","):
            key = key.strip()
            if key and key != "*" and key not in found:
                found[key] = EssayCite(key=key, sentence=sentence)
    return list(found.values())


def _bib_files(root: Path, essay_source: str, essay_file: Path) -> list[Path]:
    named: list[Path] = []
    for match in _BIBLIOGRAPHY.finditer(essay_source):
        for name in match.group(1).split(","):
            name = name.strip()
            if not name:
                continue
            path = essay_file.parent / name
            if path.suffix.lower() != ".bib":
                path = path.with_name(path.name + ".bib")
            if path.is_file() and _inside(root, path):
                named.append(path)
    # Without \bibliography (or with a missing file), any .bib in the project.
    return named or _tex_files(root, "*.bib")[:MAX_BIB_FILES]


def _document_titles(document: Document) -> list[str]:
    """What a source is called: its title, else its filename when that reads like one."""
    if document.title:
        return [document.title]
    stem = re.sub(r"[_-]+", " ", Path(document.filename).stem)
    return [stem] if len(fold(stem).split()) >= 3 else []


def _coverage(title: str, text: str) -> float:
    """How much of a title's wording a whole reference contains (1.0: every word)."""
    words = [word for word in fold(title).split() if len(word) >= 3]
    if len(words) < 2:
        folded = fold(title)
        return 1.0 if folded and f" {folded} " in f" {fold(text)} " else 0.0
    have = set(fold(text).split())
    return sum(word in have for word in words) / len(words)


def match_document(entry: BibEntry, documents: list[Document]) -> Document | None:
    """The source this reference describes: its title matches, authors and year break ties."""
    if not entry.title and not entry.text:
        return None
    title = fold(entry.title) if entry.title else None
    surnames = {_surname(author) for author in entry.authors}
    best: tuple[float, Document] | None = None
    for document in documents:
        ratio = 0.0
        for candidate in _document_titles(document):
            if title:
                ratio = max(ratio, difflib.SequenceMatcher(None, title, fold(candidate)).ratio())
            if entry.text:
                ratio = max(ratio, _coverage(candidate, entry.text))
        if ratio < TITLE_MATCH:
            continue
        score = ratio
        if entry.year and document.year == entry.year:
            score += 0.05
        if surnames & {_surname(author) for author in (document.authors or [])}:
            score += 0.05
        if best is None or score > best[0]:
            best = (score, document)
    return best[1] if best else None


def resolve_bib_file(root: Path, essay_file: Path, *, create_if_missing: bool = False) -> tuple[Path, bool]:
    root_resolved = root.resolve()
    source = _COMMENT.sub("", _inline_includes(root, essay_file))
    first_declared: Path | None = None
    for match in _BIBLIOGRAPHY.finditer(source):
        for name in match.group(1).split(","):
            name = name.strip()
            if not name:
                continue
            rel = Path(name)
            if rel.suffix.lower() != ".bib":
                rel = rel.with_name(rel.name + ".bib")
            for base in (essay_file.parent, root):
                candidate = base / rel
                if not _inside(root_resolved, candidate):
                    continue
                if first_declared is None:
                    first_declared = candidate
                if candidate.is_file():
                    return candidate, False
    existing_bibs = _tex_files(root, "*.bib")
    if existing_bibs:
        preferred_names = {"references.bib", "bibliografia.bib", "refs.bib"}
        best = min(
            existing_bibs,
            key=lambda p: (
                0 if p.name.lower() in preferred_names else 1,
                len(p.relative_to(root).parts),
                str(p).lower(),
            ),
        )
        return best, False
    target = first_declared if first_declared is not None else essay_file.parent / "references.bib"
    if not _inside(root_resolved, target):
        target = root / "references.bib"
    if create_if_missing and not target.exists():
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text("", encoding="utf-8")
        return target, True
    return target, False


def _escape_bibtex(text: str) -> str:
    collapsed = re.sub(r"\s+", " ", text).strip()
    replacements = (
        ("\\", r"\textbackslash{}"),
        ("&", r"\&"),
        ("%", r"\%"),
        ("#", r"\#"),
        ("_", r"\_"),
        ("$", r"\$"),
    )
    cleaned = collapsed.replace("{", "").replace("}", "")
    for old, new in replacements:
        cleaned = cleaned.replace(old, new)
    return cleaned


def generate_bib_key(document: Document, existing_keys: set[str]) -> str:
    stem = ""
    authors = [a for a in (document.authors or []) if isinstance(a, str) and a.strip()]
    if authors:
        stem = re.sub(r"[^a-z0-9]", "", _surname(authors[0]).lower())
    if not stem and document.title:
        words = fold(document.title).split()
        chosen = next((w for w in words if len(w) >= 3), words[0] if words else "")
        stem = re.sub(r"[^a-z0-9]", "", chosen.lower())
    if not stem:
        stem = re.sub(r"[^a-z0-9]", "", fold(Path(document.filename).stem).lower())[:20]
    if not stem:
        stem = "ref"
    if document.year:
        base = f"{stem}{document.year}"
    elif stem == "ref":
        base = f"{stem}{document.id}"
    else:
        base = stem
    lower_existing = {key.lower() for key in existing_keys}
    if base.lower() not in lower_existing:
        return base
    for ch in "abcdefghijklmnopqrstuvwxyz":
        candidate = f"{base}{ch}"
        if candidate.lower() not in lower_existing:
            return candidate
    suffix = 2
    while f"{base}{suffix}".lower() in lower_existing:
        suffix += 1
    return f"{base}{suffix}"


def format_bib_entry(key: str, document: Document) -> str:
    fields: list[str] = []
    authors = [_escape_bibtex(a) for a in (document.authors or []) if isinstance(a, str) and a.strip()]
    if authors:
        fields.append(f"  author = {{{' and '.join(authors)}}}")
    raw_title = (document.title or "").strip()
    if not raw_title:
        raw_title = re.sub(r"[_-]+", " ", Path(document.filename).stem).strip() or document.filename
    fields.append(f"  title = {{{{{_escape_bibtex(raw_title)}}}}}")
    if document.year:
        fields.append(f"  year = {{{document.year}}}")
    body = ",\n".join(fields)
    return f"@misc{{{key},\n{body}\n}}\n"


def _project_bib_entries(root: Path, essay_file: Path) -> tuple[dict[str, BibEntry], Path]:
    primary_bib, _ = resolve_bib_file(root, essay_file, create_if_missing=False)
    source = _COMMENT.sub("", _inline_includes(root, essay_file))
    candidates = list(_bib_files(root, source, essay_file))
    if primary_bib.is_file():
        candidates.append(primary_bib)
    entries: dict[str, BibEntry] = {}
    seen: set[Path] = set()
    for path in candidates:
        resolved = path.resolve()
        if resolved in seen:
            continue
        seen.add(resolved)
        try:
            entries.update(parse_bib(path.read_text(encoding="utf-8", errors="replace")))
        except OSError:
            continue
    return entries, primary_bib


def _match_existing_bib_key(
    entries: dict[str, BibEntry],
    document: Document,
    preferred_key: str | None = None,
) -> str | None:
    lower_to_key = {key.lower(): key for key in entries}
    if preferred_key and preferred_key.lower() in lower_to_key:
        return lower_to_key[preferred_key.lower()]
    for key, entry in entries.items():
        if match_document(entry, [document]) is not None:
            return key
    stem = Path(document.filename).stem.lower()
    if stem in lower_to_key:
        return lower_to_key[stem]
    return None


def ensure_bib_entry(
    project_path: str,
    document: Document,
    *,
    preferred_key: str | None = None,
) -> tuple[str, str, bool]:
    root = Path(project_path).expanduser().resolve()
    essay_file = find_essay_file(root) if root.is_dir() else None
    if essay_file is None or essay_file.suffix.lower() != ".tex":
        raise CitationError("No LaTeX essay was found in the project folder.", 409)
    primary_bib, created = resolve_bib_file(root, essay_file, create_if_missing=True)
    entries, _ = _project_bib_entries(root, essay_file)
    bib_rel = primary_bib.relative_to(root).as_posix()
    existing_key = _match_existing_bib_key(entries, document, preferred_key)
    if existing_key is not None:
        return existing_key, bib_rel, created
    key = generate_bib_key(document, set(entries.keys()))
    entry_text = format_bib_entry(key, document)
    existing_text = primary_bib.read_text(encoding="utf-8", errors="replace") if primary_bib.is_file() else ""
    if existing_text:
        if existing_text.endswith("\n\n"):
            separator = ""
        elif existing_text.endswith("\n"):
            separator = "\n"
        else:
            separator = "\n\n"
    else:
        separator = ""
    primary_bib.write_text(f"{existing_text}{separator}{entry_text}", encoding="utf-8")
    return key, bib_rel, True


def latex_citations(root: Path, essay_file: Path) -> tuple[list[EssayCite], dict[str, BibEntry]]:
    """A LaTeX essay's \\cite keys and its .bib entries."""
    source = _inline_includes(root, essay_file)
    entries: dict[str, BibEntry] = {}
    for path in _bib_files(root, _COMMENT.sub("", source), essay_file):
        try:
            entries.update(parse_bib(path.read_text(encoding="utf-8", errors="replace")))
        except OSError:
            continue
    return essay_cites(source), entries


# ---------------------------------------------------------------------------- the service


class CitationService:
    def list(self, project_id: int) -> list[dict[str, Any]]:
        rows = (
            Citation.query.filter_by(project_id=project_id)
            .order_by(Citation.number, Citation.created_at, Citation.id)
            .all()
        )
        return [row.to_dict() for row in rows]

    def number_for(self, project_id: int, document_id: int) -> int:
        """The number this source is cited with, or the next free one if it isn't cited yet."""
        existing = (
            db.session.query(Citation.number)
            .filter_by(project_id=project_id, document_id=document_id)
            .first()
        )
        if existing:
            return existing[0]
        return self._next_number(project_id)

    def numbers(self, project_id: int) -> dict[int, int]:
        """Each cited document's number."""
        return dict(
            db.session.query(Citation.document_id, func.min(Citation.number))
            .filter_by(project_id=project_id)
            .group_by(Citation.document_id)
            .all()
        )

    def cite_keys(self, project_id: int) -> dict[int, str]:
        rows = (
            db.session.query(Citation.document_id, Citation.cite_key)
            .filter(Citation.project_id == project_id, Citation.cite_key.isnot(None))
            .order_by(Citation.id)
            .all()
        )
        mapping: dict[int, str] = {}
        for document_id, key in rows:
            if key and document_id not in mapping:
                mapping[document_id] = key
        return mapping

    def lookup_bib_keys(
        self,
        project_path: str | None,
        documents: Sequence[Document],
        existing_keys: dict[int, str] | None = None,
    ) -> dict[int, str]:
        if not project_path:
            return {}
        root = Path(project_path).expanduser().resolve()
        if not root.is_dir():
            return {}
        essay_file = find_essay_file(root)
        if essay_file is None or essay_file.suffix.lower() != ".tex":
            return {}
        entries, _ = _project_bib_entries(root, essay_file)
        if not entries:
            return {}
        result: dict[int, str] = {}
        known = existing_keys or {}
        for document in documents:
            matched = _match_existing_bib_key(entries, document, known.get(document.id))
            if matched is not None:
                result[document.id] = matched
        return result

    @staticmethod
    def _next_number(project_id: int) -> int:
        highest = db.session.query(func.max(Citation.number)).filter_by(project_id=project_id).scalar()
        return (highest or 0) + 1

    def add(
        self,
        project_id: int,
        *,
        document_id: Any,
        claim: Any,
        passage: Any = None,
        chunk_id: Any = None,
        page: Any = None,
        origin: str = "draft",
        cite_key: str | None = None,
        project_path: str | None = None,
        commit: bool = True,
    ) -> Citation:
        if isinstance(document_id, bool) or not isinstance(document_id, int):
            raise CitationError("document_id is required.")
        document = db.session.get(Document, document_id)
        if document is None or document.project_id != project_id:
            raise CitationError("No such source in this project.", 404)
        if not isinstance(claim, str) or not claim.strip():
            raise CitationError("claim is required.")
        if passage is not None and not isinstance(passage, str):
            raise CitationError("passage must be a string or null.")
        if chunk_id is not None:
            if isinstance(chunk_id, bool) or not isinstance(chunk_id, int):
                raise CitationError("chunk_id must be an integer or null.")
            chunk = db.session.get(DocumentChunk, chunk_id)
            # A chunk re-indexed away since the check just drops the link.
            if chunk is None or chunk.document_id != document_id:
                chunk_id = None
        if page is not None and (isinstance(page, bool) or not isinstance(page, int) or page < 1):
            raise CitationError("page must be a positive integer or null.")

        bib_file: str | None = None
        bib_registered = False
        if origin == "draft" and cite_key is None and project_path:
            root = Path(project_path).expanduser().resolve()
            essay_file = find_essay_file(root) if root.is_dir() else None
            if essay_file is not None and essay_file.suffix.lower() == ".tex":
                prior_key = (
                    db.session.query(Citation.cite_key)
                    .filter(
                        Citation.project_id == project_id,
                        Citation.document_id == document_id,
                        Citation.cite_key.isnot(None),
                    )
                    .order_by(Citation.id)
                    .first()
                )
                cite_key, bib_file, bib_registered = ensure_bib_entry(
                    str(root),
                    document,
                    preferred_key=prior_key[0] if prior_key else None,
                )

        citation = Citation(
            project_id=project_id,
            document_id=document_id,
            number=self.number_for(project_id, document_id),
            claim=claim.strip()[:MAX_CLAIM_CHARS],
            passage=passage.strip()[:MAX_PASSAGE_CHARS] if isinstance(passage, str) and passage.strip() else None,
            chunk_id=chunk_id,
            page=page,
            origin=origin,
            cite_key=cite_key,
        )
        if bib_file is not None:
            citation._bib_file = bib_file
            citation._bib_registered = bib_registered
        db.session.add(citation)
        if commit:
            db.session.commit()
        else:
            db.session.flush()
        return citation

    def delete(self, project_id: int, citation_id: int) -> bool:
        citation = db.session.get(Citation, citation_id)
        if citation is None or citation.project_id != project_id:
            return False
        db.session.delete(citation)
        db.session.commit()
        return True

    def import_essay(self, project_id: int, project_path: str | None) -> dict[str, Any]:
        """Add the essay's citations of uploaded sources; report the ones that match none."""
        if not project_path:
            raise CitationError("This project has no folder, so there is no essay to read.", 409)
        root = Path(project_path).expanduser().resolve()
        essay_file = find_essay_file(root) if root.is_dir() else None
        suffix = essay_file.suffix.lower() if essay_file else None
        if suffix == ".tex":
            cites, entries = latex_citations(root, essay_file)
        elif suffix == ".docx":
            from backend.services.docx_citations import docx_citations

            cites, entries = docx_citations(essay_file)
        else:
            raise CitationError("No LaTeX or Word essay was found in the project folder.", 409)

        documents = Document.query.filter_by(project_id=project_id).all()
        known_keys = {
            key for (key,) in db.session.query(Citation.cite_key)
            .filter(Citation.project_id == project_id, Citation.cite_key.isnot(None))
        }
        imported: list[Citation] = []
        unmatched: list[dict[str, Any]] = []
        skipped = 0
        for cite in cites:
            if cite.key in known_keys:
                skipped += 1
                continue
            entry = entries.get(cite.key)
            document = match_document(entry, documents) if entry else None
            if document is None:
                unmatched.append({
                    "key": cite.key,
                    "title": (entry.title or (entry.text or "")[:200] or None) if entry else None,
                    "reason": "not_uploaded" if entry else "not_in_bibliography",
                })
                continue
            imported.append(self.add(
                project_id,
                document_id=document.id,
                claim=cite.sentence or cite.key,
                origin="essay",
                cite_key=cite.key,
                commit=False,
            ))
        db.session.commit()
        return {
            "essay_file": essay_file.relative_to(root).as_posix(),
            "imported": [citation.to_dict() for citation in imported],
            "unmatched": unmatched,
            "already_imported": skipped,
        }
