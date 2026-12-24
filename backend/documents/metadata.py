"""A source's bibliographic details (title, authors, year, language), read locally from the file.

Everything here is a guess from the file itself: the PDF's info fields, LaTeX's \\title and
\\author, a Word file's core properties, and the first page of the extracted text. No model is
called. Guesses are stored with ``details_source = "file"`` so the UI can show them as such
until the student confirms or edits them; a value is left empty rather than invented.
"""

import logging
import re
import zipfile
from dataclasses import dataclass, field
from datetime import date
from pathlib import Path
from xml.etree import ElementTree

logger = logging.getLogger(__name__)

MAX_TITLE_CHARS = 300
MAX_AUTHORS = 30
MAX_AUTHOR_CHARS = 120
# How much of the first page is looked at for a title, authors and a year.
FIRST_PAGE_CHARS = 2500

SUPPORTED_LANGUAGES = ("en", "pt", "es")

# Frequent short words that tell the three languages apart (accents folded away).
_STOPWORDS = {
    "en": {
        "the", "and", "of", "to", "in", "is", "that", "for", "with", "as", "are", "this", "on",
        "by", "be", "we", "from", "which", "or", "an", "it", "were", "was", "these", "their",
    },
    "pt": {
        "de", "da", "do", "das", "dos", "em", "que", "os", "as", "uma", "um", "para", "com",
        "nao", "na", "no", "nas", "nos", "pelo", "pela", "ao", "foi", "sao", "mais", "tambem",
    },
    "es": {
        "de", "la", "el", "los", "las", "en", "que", "y", "del", "una", "un", "para", "con",
        "por", "se", "es", "al", "lo", "como", "mas", "su", "sus", "fue", "son", "tambien",
    },
}
_WORD = re.compile(r"[^\W\d_]+", re.UNICODE)
_YEAR = re.compile(r"(?<!\d)(19[5-9]\d|20[0-4]\d)(?!\d)")
_HEADING = re.compile(r"^#\s+(.+?)\s*#*\s*$", re.MULTILINE)
_MARKDOWN_NOISE = re.compile(r"[*_`]|\[\^?\d+\]|<[^>]+>")
_FOOTNOTE_MARKS = re.compile(r"(?<=[^\W\d_])\d{1,2}(?=\s*(?:,|e\b|and\b|y\b|$|\.))", re.UNICODE)
# Producer junk that PDF writers put in the title field.
_JUNK_TITLE = re.compile(
    r"^(untitled|microsoft word\b|document\d*|\S+\.(docx?|pdf|tex|indd|dvi)$|title)\b",
    re.IGNORECASE,
)
_AUTHOR_SPLIT = re.compile(r"\s*(?:;|,|\band\b|\be\b|\by\b|&|\\and\b)\s*", re.IGNORECASE)
_NAME = re.compile(r"^[^\W\d_][\w.'’\- ]*[^\W\d_.]\.?$", re.UNICODE)


@dataclass
class SourceDetails:
    title: str | None = None
    authors: list[str] = field(default_factory=list)
    year: int | None = None
    language: str | None = None


def _fold(text: str) -> str:
    import unicodedata

    decomposed = unicodedata.normalize("NFKD", text.lower())
    return "".join(char for char in decomposed if not unicodedata.combining(char))


def detect_language(text: str) -> str | None:
    """"en", "pt" or "es" from how often each language's common words appear, else None."""
    words = _WORD.findall(_fold(text[:20000]))
    if len(words) < 30:
        return None
    scores = {
        language: sum(1 for word in words if word in stopwords)
        for language, stopwords in _STOPWORDS.items()
    }
    best = max(scores, key=scores.get)
    ranked = sorted(scores.values(), reverse=True)
    # Portuguese and Spanish share many words: ask for a clear lead and a real share of hits.
    if ranked[0] < len(words) * 0.08 or ranked[0] < ranked[1] * 1.15:
        return None
    return best


def clean_title(value: str | None) -> str | None:
    if not isinstance(value, str):
        return None
    title = " ".join(_MARKDOWN_NOISE.sub("", value).split()).strip(" .:;-")
    if len(title) < 4 or _JUNK_TITLE.match(title) or not re.search(r"[^\W\d_]{3}", title):
        return None
    return title[:MAX_TITLE_CHARS]


def clean_authors(values) -> list[str]:
    authors: list[str] = []
    for value in values or []:
        if not isinstance(value, str):
            continue
        name = " ".join(_MARKDOWN_NOISE.sub("", value).split()).strip(" .,;*")
        name = _FOOTNOTE_MARKS.sub("", name).strip()
        if 2 <= len(name) <= MAX_AUTHOR_CHARS and name not in authors:
            authors.append(name)
        if len(authors) >= MAX_AUTHORS:
            break
    return authors


def split_authors(line: str) -> list[str]:
    """A byline ("A. Silva, B. Costa e C. Lima") as names, or [] when it doesn't look like one."""
    line = _FOOTNOTE_MARKS.sub("", _MARKDOWN_NOISE.sub("", line)).strip(" .")
    parts = [part.strip(" .") for part in _AUTHOR_SPLIT.split(line) if part.strip(" .")]
    if not parts or len(parts) > MAX_AUTHORS:
        return []
    for part in parts:
        words = part.split()
        if not (1 <= len(words) <= 6) or not _NAME.match(part):
            return []
        if not all(word[0].isupper() or word.lower() in {"de", "da", "do", "dos", "das", "van", "von", "del", "la"} for word in words):
            return []
    # One bare word is a surname at best; a byline names people.
    if len(parts) == 1 and len(parts[0].split()) < 2:
        return []
    return clean_authors(parts)


def year_from(value) -> int | None:
    if isinstance(value, int):
        return value if 1900 <= value <= date.today().year + 1 else None
    if not isinstance(value, str):
        return None
    match = _YEAR.search(value)
    if not match:
        return None
    year = int(match.group(1))
    return year if year <= date.today().year + 1 else None


def from_first_page(text: str) -> SourceDetails:
    """Title from the page's first heading, authors from the line under it, a year from the top."""
    page = text[:FIRST_PAGE_CHARS]
    details = SourceDetails()
    heading = _HEADING.search(page)
    if heading:
        details.title = clean_title(heading.group(1))
        after = page[heading.end():].lstrip("\n")
        byline = after.split("\n\n", 1)[0].replace("\n", " ")
        if len(byline) <= 600:
            details.authors = split_authors(byline)
    details.year = year_from(page[:800])
    return details


def _pdf_info(path: Path) -> SourceDetails:
    try:
        import pypdfium2

        document = pypdfium2.PdfDocument(str(path))
        try:
            info = document.get_metadata_dict(skip_empty=True)
        finally:
            document.close()
    except Exception:
        logger.debug("No PDF info for %s", path, exc_info=True)
        return SourceDetails()
    authors = split_authors(info.get("Author", "")) if info.get("Author") else []
    return SourceDetails(
        title=clean_title(info.get("Title")),
        authors=authors,
        # CreationDate is "D:20210314…"; it is often the year the paper came out.
        year=year_from((info.get("CreationDate") or "").removeprefix("D:")[:4]),
    )


_TEX_COMMAND = re.compile(r"\\(title|author|date|year)\s*(?:\[[^\]]*\])?\s*\{")


def _tex_argument(source: str, start: int) -> str:
    depth = 1
    index = start
    while index < len(source) and depth:
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
        index += 1
    return source[start:index - 1]


_TEX_ACCENTS = {"'": "\u0301", "`": "\u0300", "^": "\u0302", '"': "\u0308", "~": "\u0303", "c": "\u0327"}
_TEX_ACCENT = re.compile(r"\\([`'^\"~]|c(?=[\s{]))\s*\{?\\?([a-zA-Z])\}?")


def _tex_accents(value: str) -> str:
    import unicodedata

    def combine(match: re.Match) -> str:
        mark = _TEX_ACCENTS[match.group(1).strip()]
        return unicodedata.normalize("NFC", match.group(2) + mark)

    return _TEX_ACCENT.sub(combine, value)


def _tex_plain(value: str) -> str:
    value = _tex_accents(value)
    value = re.sub(r"\\(thanks|footnote|inst|affil|affiliation|email|orcid)\s*\{[^{}]*\}", "", value)
    value = value.replace("\\&", "&")
    value = re.sub(r"\\(and|AND)\b", ", ", value)
    value = re.sub(r"\\\\|\\newline|~", " ", value)
    value = re.sub(r"\\[a-zA-Z]+\*?\s*", " ", value)
    return " ".join(value.replace("{", "").replace("}", "").split())


def _tex(path: Path) -> SourceDetails:
    try:
        source = path.read_text(encoding="utf-8", errors="replace")
    except OSError:
        return SourceDetails()
    source = re.sub(r"(?<!\\)%.*", "", source)
    details = SourceDetails()
    authors: list[str] = []
    for match in _TEX_COMMAND.finditer(source):
        command, value = match.group(1), _tex_plain(_tex_argument(source, match.end()))
        if command == "title" and details.title is None:
            details.title = clean_title(value)
        elif command == "author":
            authors.extend(split_authors(value) or ([value] if 2 <= len(value) <= MAX_AUTHOR_CHARS else []))
        elif details.year is None:
            details.year = year_from(value)
    details.authors = clean_authors(authors)
    return details


_CORE_NS = {
    "dc": "http://purl.org/dc/elements/1.1/",
    "dcterms": "http://purl.org/dc/terms/",
}


def _docx(path: Path) -> SourceDetails:
    try:
        with zipfile.ZipFile(path) as archive:
            root = ElementTree.fromstring(archive.read("docProps/core.xml"))
    except (KeyError, OSError, zipfile.BadZipFile, ElementTree.ParseError):
        return SourceDetails()
    title = root.findtext("dc:title", namespaces=_CORE_NS)
    creator = root.findtext("dc:creator", namespaces=_CORE_NS)
    created = root.findtext("dcterms:created", namespaces=_CORE_NS)
    return SourceDetails(
        title=clean_title(title),
        authors=split_authors(creator) if creator else [],
        year=year_from(created),
    )


def read_details(path: Path, extension: str, text: str) -> SourceDetails:
    """The best local guess at a source's details: the file's own fields, then its first page."""
    extension = extension.lower().lstrip(".")
    if extension == "pdf":
        own = _pdf_info(path)
    elif extension == "tex":
        own = _tex(path)
    elif extension == "docx":
        own = _docx(path)
    else:
        own = SourceDetails()
    page = from_first_page(text)
    if extension == "pdf":
        # The first page names the paper as printed; PDF info fields are often stale or empty.
        title, year = page.title or own.title, page.year or own.year
    else:
        # LaTeX and Word declare their title; their converted text rarely starts with it.
        title, year = own.title or page.title, own.year or page.year
    return SourceDetails(
        title=title,
        authors=own.authors or page.authors,
        year=year,
        language=detect_language(text),
    )
