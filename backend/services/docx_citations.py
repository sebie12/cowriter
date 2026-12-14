"""The citations a Word essay makes, for the Citations tab's "Import from essay".

Two sources, tried in this order:

1. Citation fields: Zotero and Mendeley (`ADDIN … CSL_CITATION {json}`, which carries each
   work's title, authors and year) and Word's own (`CITATION tag`, resolved against the
   bibliography Word keeps in `customXml`).
2. Plain text: numeric citations (`[1]`, `[2, 5]`, `[2–4]`) or author-year ones (`(Smith 2020)`,
   `(Smith et al., 2020; Lee 2019)`, `Smith and Lee (2020)`), matched to the reference list. The
   list is found under a heading (References, Bibliography, Referências, Bibliografia, …) or,
   without one, as the run of reference-like paragraphs that ends the document.

Each cited work becomes an `EssayCite` (its key and the sentence that first cites it) with a
`BibEntry` (title, authors, year, and the full reference text when that's all there is).
"""

import json
import re
import zipfile
from pathlib import Path
from xml.etree import ElementTree

from mcp.server.mcpserver.exceptions import ToolError

from backend.services.citation_service import MAX_CLAIM_CHARS, BibEntry, EssayCite, fold
from backend.tools.files import docx_to_text


W = "{http://schemas.openxmlformats.org/wordprocessingml/2006/main}"
B = "{http://schemas.openxmlformats.org/officeDocument/2006/bibliography}"
MAX_XML_BYTES = 50 * 1024 * 1024

_SENTENCE_END = re.compile(r"(?<=[.!?])\s+(?=[A-ZÀ-Ý(\[“\"])|\n\s*\n")
_YEAR = r"(?:1[5-9]|20)\d{2}[a-z]?"
_REFERENCES_HEADING = re.compile(
    r"^\s*(?:\d+(?:\.\d+)*\.?\s+)?(?:references|reference list|bibliography|works cited|literature cited"
    r"|refer[êe]ncias(?: bibliogr[áa]ficas)?|bibliografia|referencias(?: bibliogr[áa]ficas)?)\s*:?\s*$",
    re.IGNORECASE,
)
_NUMBERED_ENTRY = re.compile(r"^\s*(?:\[(\d{1,3})\]|(\d{1,3})\.)\s+")
_NUMERIC_CITE = re.compile(r"\[(\d{1,3}(?:\s*[-–,]\s*\d{1,3})*)\]")
_PARENTHETICAL = re.compile(r"\(([^()]{2,400})\)")
_AUTHOR_YEAR = re.compile(
    rf"^(?:(?:see|e\.g\.|cf\.|ver|in)\s*,?\s+)?(?P<authors>[^\d;]*?[^\W\d][^\d;]*?),?\s+(?P<year>{_YEAR}|n\.d\.)"
    r"(?:\s*,\s*(?:p|pp|pág|págs)\.?\s*[\d–-]+)?$",
    re.IGNORECASE,
)
_NARRATIVE = re.compile(
    rf"(?P<authors>[A-ZÀ-Ý][\w'’-]+(?:\s+(?:et al\.|and|&|e|y)(?:\s+[A-ZÀ-Ý][\w'’-]+)?)?)\s+\((?P<year>{_YEAR})\)"
)
_QUOTED_TITLE = re.compile(r"[“\"]([^”\"]{8,300})[”\"]")


# ---------------------------------------------------------------------------- citation fields


def _xml(archive: zipfile.ZipFile, name: str) -> ElementTree.Element | None:
    try:
        info = archive.getinfo(name)
    except KeyError:
        return None
    if info.file_size > MAX_XML_BYTES:
        return None
    try:
        return ElementTree.fromstring(archive.read(info))
    except ElementTree.ParseError:
        return None


def _word_sources(archive: zipfile.ZipFile) -> dict[str, BibEntry]:
    """Word's own bibliography (References > Manage Sources), by tag."""
    sources: dict[str, BibEntry] = {}
    for name in archive.namelist():
        if not re.fullmatch(r"customXml/item\d+\.xml", name):
            continue
        root = _xml(archive, name)
        if root is None or root.tag != f"{B}Sources":
            continue
        for source in root.iter(f"{B}Source"):
            tag = (source.findtext(f"{B}Tag") or "").strip()
            if not tag:
                continue
            authors = [
                ", ".join(part for part in (person.findtext(f"{B}Last"), person.findtext(f"{B}First")) if part)
                for person in source.iter(f"{B}Person")
            ]
            authors += [corporate.text.strip() for corporate in source.iter(f"{B}Corporate") if corporate.text]
            year = re.search(r"\d{4}", source.findtext(f"{B}Year") or "")
            sources[tag] = BibEntry(
                key=tag,
                title=(source.findtext(f"{B}Title") or "").strip() or None,
                authors=[author for author in authors if author],
                year=int(year.group(0)) if year else None,
            )
    return sources


def _csl_items(instruction: str) -> list[BibEntry]:
    """The works a Zotero or Mendeley field cites, from its CSL JSON."""
    start, end = instruction.find("{"), instruction.rfind("}")
    try:
        payload = json.loads(instruction[start:end + 1]) if 0 <= start < end else None
    except ValueError:
        return []
    entries = []
    for item in (payload or {}).get("citationItems") or []:
        data = item.get("itemData") or {}
        key = str(item.get("id") or (item.get("uris") or [None])[0] or data.get("id") or "").strip()
        title = data.get("title")
        if not key or not isinstance(title, str):
            continue
        authors = [
            ", ".join(part for part in (author.get("family"), author.get("given")) if part) or author.get("literal", "")
            for author in data.get("author") or []
            if isinstance(author, dict)
        ]
        parts = ((data.get("issued") or {}).get("date-parts") or [[None]])[0] or [None]
        year = parts[0]
        entries.append(BibEntry(
            key=key,
            title=title.strip() or None,
            authors=[author for author in authors if author],
            year=int(year) if isinstance(year, (int, str)) and str(year).isdigit() else None,
        ))
    return entries


def _sentence_at(text: str, offset: int) -> str:
    starts = [match.end() for match in _SENTENCE_END.finditer(text, 0, offset)]
    start = starts[-1] if starts else 0
    end_match = _SENTENCE_END.search(text, offset)
    end = end_match.start() if end_match else len(text)
    return " ".join(text[start:end].split())[:MAX_CLAIM_CHARS]


def field_citations(path: Path) -> tuple[list[EssayCite], dict[str, BibEntry]]:
    """Citations made with Zotero, Mendeley or Word citation fields; empty when there are none."""
    try:
        archive = zipfile.ZipFile(path)
    except (OSError, zipfile.BadZipFile):
        return [], {}
    with archive:
        document = _xml(archive, "word/document.xml")
        if document is None:
            return [], {}
        word_sources: dict[str, BibEntry] | None = None
        cites: dict[str, EssayCite] = {}
        entries: dict[str, BibEntry] = {}
        for paragraph in document.iter(f"{W}p"):
            text = ""
            # (offset in the paragraph's text, field instruction), in order.
            fields: list[tuple[int, str]] = []
            instruction: list[str] | None = None
            for element in paragraph.iter():
                if element.tag == f"{W}fldSimple":
                    fields.append((len(text), element.get(f"{W}instr") or ""))
                elif element.tag == f"{W}fldChar":
                    kind = element.get(f"{W}fldCharType")
                    if kind == "begin":
                        instruction = []
                    elif kind in {"separate", "end"} and instruction is not None:
                        fields.append((len(text), "".join(instruction)))
                        instruction = None
                elif element.tag == f"{W}instrText" and instruction is not None:
                    instruction.append(element.text or "")
                elif element.tag == f"{W}t":
                    text += element.text or ""
            for offset, code in fields:
                code = code.strip()
                if "CSL_CITATION" in code:
                    cited = _csl_items(code)
                elif code.upper().startswith("CITATION"):
                    if word_sources is None:
                        word_sources = _word_sources(archive)
                    tags = re.findall(r"(?:^CITATION|\\m)\s+(\S+)", code, flags=re.IGNORECASE)
                    cited = [word_sources[tag] for tag in tags if tag in word_sources]
                    # A tag Word's bibliography doesn't have is still a citation, to report.
                    cited += [BibEntry(key=tag, title=None, authors=[], year=None) for tag in tags if tag not in word_sources]
                else:
                    continue
                for entry in cited:
                    if entry.key not in cites:
                        cites[entry.key] = EssayCite(key=entry.key, sentence=_sentence_at(text, offset))
                    if entry.title or entry.key not in entries:
                        entries[entry.key] = entry
        return list(cites.values()), {key: entry for key, entry in entries.items() if entry.title}


# ---------------------------------------------------------------------------- plain text


# An unnumbered entry starts with a name and a comma or period ("Boylan, James", "Google.",
# "Sentilant – Consultoria e Inovação.") and dates itself early: "2024." or "(2024)".
_ENTRY_LEAD = re.compile(r"^\(?[A-ZÀ-Ý][^\W\d]*(?:[ '’&–-]+[^\W\d]+){0,8}\)?[,.]")
_ENTRY_YEAR = re.compile(rf"(?:[.,]\s*|\()(?:{_YEAR}|n\.d\.)\)?[.,:]")


def _looks_like_reference(paragraph: str) -> bool:
    paragraph = paragraph.strip()
    if not 20 <= len(paragraph) <= 1500:
        return False
    if _NUMBERED_ENTRY.match(paragraph):
        return True
    return bool(_ENTRY_LEAD.match(paragraph)) and bool(_ENTRY_YEAR.search(paragraph[:300]))


def split_references(text: str) -> tuple[str, list[str]]:
    """The essay's body and its reference list's entries."""
    paragraphs = [p.strip() for p in re.split(r"\n\s*\n", text) if p.strip()]
    heading = max((i for i, p in enumerate(paragraphs) if _REFERENCES_HEADING.match(p)), default=None)
    if heading is not None:
        entries = []
        for paragraph in paragraphs[heading + 1:]:
            if not _looks_like_reference(paragraph):
                if entries:
                    break  # An appendix after the references.
                continue
            entries.append(paragraph)
        return "\n\n".join(paragraphs[:heading]), entries
    start = len(paragraphs)
    while start > 0 and _looks_like_reference(paragraphs[start - 1]):
        start -= 1
    if len(paragraphs) - start < 2:
        return "\n\n".join(paragraphs), []
    return "\n\n".join(paragraphs[:start]), paragraphs[start:]


def _lead(entry: str) -> str:
    """The first author's name as the entry starts with it ("Ben Ahmed", "Google")."""
    entry = _NUMBERED_ENTRY.sub("", entry, count=1)
    match = re.match(r"\s*\(?([^,.()]+)", entry)
    return match.group(1).strip() if match else ""


def _first_word(authors: str) -> str:
    words = fold(authors).split()
    return words[0] if words else ""


def _parse_entry(entry: str, index: int) -> tuple[int | None, BibEntry]:
    numbered = _NUMBERED_ENTRY.match(entry)
    number = int(numbered.group(1) or numbered.group(2)) if numbered else None
    year = re.search(rf"\b({_YEAR})\b", entry)
    lead = _lead(entry)
    if number is not None:
        key = f"[{number}]"
    else:
        key = f"{_first_word(lead) or f'ref{index}'}{year.group(1) if year else ''}"
    title = _QUOTED_TITLE.search(entry)
    return number, BibEntry(
        key=key,
        title=title.group(1).strip(" .,") if title else None,
        authors=[lead] if lead else [],
        year=int(year.group(1)[:4]) if year else None,
        text=" ".join(entry.split()),
    )


def _expand_numbers(group: str) -> list[int]:
    numbers: list[int] = []
    for part in re.split(r"\s*,\s*", group):
        bounds = re.split(r"\s*[-–]\s*", part)
        if len(bounds) == 2 and all(bound.isdigit() for bound in bounds):
            low, high = int(bounds[0]), int(bounds[1])
            if 0 < high - low <= 50:
                numbers.extend(range(low, high + 1))
                continue
        if part.isdigit():
            numbers.append(int(part))
    return numbers


def text_citations(text: str) -> tuple[list[EssayCite], dict[str, BibEntry]]:
    """Numeric or author-year citations in the text, with the reference list they point to."""
    body, raw_entries = split_references(text)
    parsed = [_parse_entry(entry, index) for index, entry in enumerate(raw_entries, start=1)]
    entries = {entry.key: entry for _number, entry in parsed}
    by_number = {number: entry for number, entry in parsed if number is not None}
    if not by_number:
        # An unnumbered list read by position, for "[n]" citations.
        by_number = {position: entry for position, (_n, entry) in enumerate(parsed, start=1)}
    by_author_year: dict[tuple[str, str], BibEntry] = {}
    for _number, entry in parsed:
        if entry.authors and entry.year:
            suffix = re.search(rf"\b{entry.year}([a-z])?\b", entry.text or "")
            letter = suffix.group(1) or "" if suffix else ""
            by_author_year.setdefault((_first_word(entry.authors[0]), f"{entry.year}{letter}"), entry)
            by_author_year.setdefault((_first_word(entry.authors[0]), str(entry.year)), entry)

    found: list[tuple[int, str, BibEntry | None]] = []  # (offset, key, entry)

    def author_year(authors: str, year: str, offset: int) -> None:
        word = _first_word(re.sub(r"\bet al\b.*", "", authors))
        entry = by_author_year.get((word, year)) or by_author_year.get((word, year[:4]))
        found.append((offset, entry.key if entry else f"{authors.strip()} {year}", entry))

    for match in _PARENTHETICAL.finditer(body):
        for part in match.group(1).split(";"):
            cite = _AUTHOR_YEAR.match(part.strip())
            if cite:
                author_year(cite.group("authors"), cite.group("year"), match.start())
    for match in _NARRATIVE.finditer(body):
        author_year(match.group("authors"), match.group("year"), match.start())
    # Brackets are also intervals and indexes ("[0, 1]"): read them as citations only for a
    # numbered list, or when the essay cites no other way, and only when the entry exists.
    numbered = any(number is not None for number, _entry in parsed)
    if raw_entries and (numbered or not found):
        for match in _NUMERIC_CITE.finditer(body):
            for number in _expand_numbers(match.group(1)):
                entry = by_number.get(number)
                if entry is not None:
                    found.append((match.start(), entry.key, entry))

    cites: dict[str, EssayCite] = {}
    for offset, key, entry in sorted(found, key=lambda item: item[0]):
        if key not in cites:
            cites[key] = EssayCite(key=key, sentence=_sentence_at(body, offset))
        if entry is not None:
            entries.setdefault(key, entry)
    return list(cites.values()), entries


def docx_citations(path: Path) -> tuple[list[EssayCite], dict[str, BibEntry]]:
    """The essay's citations: from its citation fields if it has any, else from its text."""
    cites, entries = field_citations(path)
    if cites:
        return cites, entries
    try:
        text = docx_to_text(path)
    except ToolError:
        return [], {}
    return text_citations(text)
