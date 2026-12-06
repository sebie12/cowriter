"""Turn an uploaded document into Markdown text for indexing.

PDFs: the layout model finds each page's regions in reading order; text regions take their
words from the PDF's own text layer, and only tables, display formulas and regions without a
text layer are read by the OCR model. Without the layout worker the page's whole text layer is
used; without the OCR model tables and formulas fall back to their text-layer words.
Word and LaTeX files go through pandoc to Markdown, so their tables stay tables.
"""

import logging
import re
from dataclasses import dataclass, field
from pathlib import Path
from typing import Callable

import pypandoc

from backend.documents.layout import LayoutBox, LayoutClient, LayoutPageError, LayoutUnavailable
from backend.documents.vision import VisionError, VisionRecognizer

logger = logging.getLogger(__name__)

# How the text was obtained, from best to plainest.
METHOD_LAYOUT_OCR = "layout-ocr"  # layout + OCR model for tables, formulas and scans
METHOD_LAYOUT = "layout"  # layout, but the OCR model was unavailable
METHOD_TEXT_LAYER = "text-layer"  # the PDF's text layer page by page
METHOD_PANDOC = "pandoc"
METHOD_RAW = "raw"

CROP_SCALE = 2
CROP_PADDING = 2  # points around a region, so edge glyphs aren't clipped
HEADING_PREFIX = {"doc_title": "# ", "paragraph_title": "## "}
# Page furniture, pictures and inline formulas (already inside their text region).
SKIPPED_LABELS = {"chart", "footer_image", "header_image", "image", "inline_formula", "number", "seal"}
# Running heads and margin notes: kept the first time each appears (page numbers aside), since
# that is often the only place a paper names its journal, volume, year or affiliation.
FURNITURE_LABELS = {"aside_text", "footer", "header"}
_DIGITS = re.compile(r"\d+")
# Markdown tables, but math as Unicode text ("β = 1.75 ± 0.15", "Δr₀") rather than TeX, so
# searches for symbols and numbers match it.
LATEX_MARKDOWN = "gfm-tex_math_dollars-tex_math_gfm-raw_html"
# Pandoc italicises single math symbols ("*Δ**r*₀"); unwrap them so words stay whole.
_SINGLE_EMPHASIS = re.compile(r"\*(\w)\*")
_IMAGE_LINK = re.compile(r"!\[[^\]]*\]\([^)]*\)(\{[^}]*\})?")
# "[text](url)" keeps only its text: URLs in the middle of a sentence break phrase searches.
_LINK = re.compile(r"\[([^\]]+)\]\((?:[^()\s]|\([^()\s]*\))+\)")
PANDOC_ARGS = ["--wrap=none", "--quiet"]
_BLANK_LINES = re.compile(r"\n{3,}")


class ExtractionError(ValueError):
    """The document has no readable text; the message is safe to show to the user."""


@dataclass
class Extraction:
    text: str
    # Character offset where each page starts; one entry for formats without pages.
    page_starts: list[int] = field(default_factory=lambda: [0])
    method: str = METHOD_RAW
    # (start, end, text) per table read by the OCR model: the PDF text layer of the table's
    # region, indexed alongside the table in case the model glued or misread words.
    table_layers: list[tuple[int, int, str]] = field(default_factory=list)

    @property
    def page_count(self) -> int:
        return len(self.page_starts)


Progress = Callable[[int, int], None]


def extract_document(
    path: str | Path,
    extension: str,
    *,
    layout: LayoutClient | None = None,
    vision: VisionRecognizer | None = None,
    progress: Progress | None = None,
) -> Extraction:
    path = Path(path)
    extension = extension.lower().lstrip(".")
    if extension == "pdf":
        return extract_pdf(path, layout=layout, vision=vision, progress=progress)
    if extension == "docx":
        return _finish(_pandoc_file(path, "docx"), METHOD_PANDOC)
    if extension == "tex":
        source = path.read_text(encoding="utf-8", errors="replace")
        try:
            text = pypandoc.convert_text(source, LATEX_MARKDOWN, format="latex", extra_args=PANDOC_ARGS)
            return _finish(_SINGLE_EMPHASIS.sub(r"\1", text), METHOD_PANDOC)
        except (RuntimeError, OSError):
            # Malformed LaTeX still beats no content at all.
            return _finish(source, METHOD_RAW)
    if extension in {"md", "txt"}:
        return _finish(path.read_text(encoding="utf-8", errors="replace"), METHOD_RAW)
    raise ExtractionError(f"Unsupported document type: .{extension}.")


def _pandoc_file(path: Path, source_format: str) -> str:
    try:
        return pypandoc.convert_file(str(path), "gfm", format=source_format, extra_args=PANDOC_ARGS)
    except (RuntimeError, OSError) as error:
        raise ExtractionError("The document could not be read.") from error


def _finish(text: str, method: str) -> Extraction:
    text = _LINK.sub(r"\1", _IMAGE_LINK.sub("", text))
    text = _BLANK_LINES.sub("\n\n", text).strip()
    if not text:
        raise ExtractionError("The document has no text.")
    return Extraction(text=text, method=method)


def extract_pdf(
    path: Path,
    *,
    layout: LayoutClient | None = None,
    vision: VisionRecognizer | None = None,
    progress: Progress | None = None,
) -> Extraction:
    import pypdfium2

    try:
        document = pypdfium2.PdfDocument(str(path))
    except pypdfium2.PdfiumError as error:
        message = str(error).lower()
        if "password" in message:
            raise ExtractionError("The PDF is password-protected and could not be read.") from error
        raise ExtractionError("The PDF could not be read.") from error

    use_vision = vision is not None and vision.available()
    method = METHOD_LAYOUT_OCR if use_vision else METHOD_LAYOUT
    if layout is None:
        method = METHOD_TEXT_LAYER
    pages: list[tuple[str, list[tuple[int, int, str]]]] = []
    seen_furniture: set[str] = set()
    try:
        total = len(document)
        for index in range(total):
            page = document[index]
            boxes = None
            if layout is not None and page.get_rotation() == 0:
                try:
                    boxes = layout.boxes(path, index)
                except LayoutPageError as error:
                    logger.warning("Layout detection failed on %s page %d: %s", path.name, index + 1, error)
                except LayoutUnavailable as error:
                    logger.warning("Layout worker unavailable, using the text layer: %s", error)
                    layout = None
                    method = METHOD_TEXT_LAYER
            if boxes is None:
                pages.append((_page_text_layer(page, vision if use_vision else None), []))
            else:
                pages.append(_page_from_layout(page, boxes, vision if use_vision else None, seen_furniture))
            if progress is not None:
                progress(index + 1, total)
    finally:
        document.close()

    if not any(page.strip() for page, _layers in pages):
        if use_vision:
            raise ExtractionError("The PDF has no readable text.")
        raise ExtractionError(
            "The PDF has no text layer (it may be a scanned image), and the OCR model isn't "
            "available in Ollama."
        )
    page_starts: list[int] = []
    parts: list[str] = []
    table_layers: list[tuple[int, int, str]] = []
    position = 0
    for page_text, layers in pages:
        page_starts.append(position)
        parts.append(page_text)
        table_layers.extend((position + start, position + end, layer) for start, end, layer in layers)
        position += len(page_text) + 2
    return Extraction(
        text="\n\n".join(parts), page_starts=page_starts, method=method, table_layers=table_layers
    )


def _clean(text: str) -> str:
    """Join a region's lines into one paragraph, mending words hyphenated across lines."""
    text = text.replace("\r", "\n").replace("￾", "").replace("\x02", "")
    text = re.sub(r"(\w)-\n(\w)", r"\1\2", text)
    return " ".join(text.split())


def _page_text_layer(page, vision: VisionRecognizer | None) -> str:
    text = page.get_textpage().get_text_range()
    if text.strip():
        return _BLANK_LINES.sub("\n\n", text.replace("\r\n", "\n")).strip()
    if vision is None:
        return ""
    image = page.render(scale=CROP_SCALE).to_pil()
    try:
        return vision.recognize(image, "text")
    except VisionError as error:
        logger.warning("OCR failed on a scanned page: %s", error)
        return ""


def _page_from_layout(
    page,
    boxes: list[LayoutBox],
    vision: VisionRecognizer | None,
    seen_furniture: set[str] | None = None,
) -> tuple[str, list[tuple[int, int, str]]]:
    """The page's markdown, and each OCR'd table's (start, end, text layer) within it."""
    textpage = page.get_textpage()
    left, bottom, right, top = page.get_cropbox()
    rendered = None
    blocks: list[str] = []
    layers: dict[int, str] = {}  # block index -> text layer of an OCR'd table
    previous_label = None

    def bounded_text(box: LayoutBox) -> str:
        return textpage.get_text_bounded(
            left=left + box.x0 - CROP_PADDING,
            bottom=top - box.y1 - CROP_PADDING,
            right=left + box.x1 + CROP_PADDING,
            top=top - box.y0 + CROP_PADDING,
        )

    def crop(box: LayoutBox):
        nonlocal rendered
        if rendered is None:
            rendered = page.render(scale=CROP_SCALE).to_pil()
        return rendered.crop((
            max(0, int((box.x0 - CROP_PADDING) * CROP_SCALE)),
            max(0, int((box.y0 - CROP_PADDING) * CROP_SCALE)),
            min(rendered.width, int((box.x1 + CROP_PADDING) * CROP_SCALE)),
            min(rendered.height, int((box.y1 + CROP_PADDING) * CROP_SCALE)),
        ))

    def read(box: LayoutBox, kind: str) -> str | None:
        if vision is None:
            return None
        try:
            return vision.recognize(crop(box), kind)
        except VisionError as error:
            logger.warning("OCR failed on a %s region: %s", kind, error)
            return None

    for box in boxes:
        label = box.label
        if label in SKIPPED_LABELS:
            continue
        if label in FURNITURE_LABELS:
            text = _clean(bounded_text(box))
            key = " ".join(_DIGITS.sub("#", text).casefold().split())
            if text and seen_furniture is not None and key not in seen_furniture:
                seen_furniture.add(key)
                blocks.append(text)
            continue
        if label == "table":
            table = read(box, "table")
            layer = _clean(bounded_text(box))
            if table and layer:
                layers[len(blocks)] = layer
            blocks.append(table if table else layer)
        elif label == "display_formula":
            latex = read(box, "formula")
            blocks.append(f"$$ {latex} $$" if latex else _clean(bounded_text(box)))
        elif label == "formula_number":
            number = _clean(bounded_text(box))
            if number and blocks and previous_label == "display_formula":
                blocks[-1] = f"{blocks[-1]} {number}"
        else:
            text = _clean(bounded_text(box))
            if not text:
                text = _clean(read(box, "text") or "")
            if text:
                blocks.append(HEADING_PREFIX.get(label, "") + text)
        previous_label = label

    parts: list[str] = []
    spans: list[tuple[int, int, str]] = []
    position = 0
    for index, block in enumerate(blocks):
        if not block.strip():
            continue
        if parts:
            position += 2
        if index in layers:
            spans.append((position, position + len(block), layers[index]))
        parts.append(block)
        position += len(block)
    return "\n\n".join(parts), spans
