"""Split a document's Markdown text into search chunks.

Text is cut into windows of about `TARGET_CHARS` (≈400 tokens at 4 characters a token) that
end on a paragraph, sentence or word boundary and overlap their neighbour. A Markdown table
is never cut mid-row: it becomes its own chunk together with its caption, and a table too big
for one chunk is split by rows with the header repeated in every part.
"""

import bisect
import re
from dataclasses import dataclass

TARGET_CHARS = 1600
OVERLAP_CHARS = 240
MAX_TABLE_CHARS = 3200
MAX_CAPTION_CHARS = 600

KIND_TEXT = "text"
KIND_TABLE = "table"

_BLOCK_SEPARATOR = re.compile(r"\n[ \t]*\n+")
_CAPTION = re.compile(r"^(?:#{1,6}\s+)?(?:\*\*)?(?:Table|Tab\.|Tabla|Tabela|Quadro|Tableau)\s*[\w.:-]", re.IGNORECASE)
_SENTENCE_END = re.compile(r"[.!?…][\"'”’)\]]*\s")


@dataclass(frozen=True)
class Chunk:
    ordinal: int
    kind: str
    text: str
    char_start: int
    char_end: int
    page_start: int  # 1-based
    page_end: int
    # Indexed for keyword search, never shown: the PDF text layer of an OCR'd table.
    search_text: str | None = None


@dataclass(frozen=True)
class _Block:
    start: int
    end: int
    is_table: bool


def _blocks(text: str) -> list[_Block]:
    blocks: list[_Block] = []
    position = 0
    for match in [*_BLOCK_SEPARATOR.finditer(text), None]:
        end = match.start() if match else len(text)
        segment = text[position:end]
        if segment.strip():
            lines = [line for line in segment.strip().splitlines() if line.strip()]
            is_table = len(lines) >= 2 and all(line.lstrip().startswith("|") for line in lines)
            blocks.append(_Block(position, end, is_table))
        if match:
            position = match.end()
    return blocks


def _cut_point(text: str, start: int, limit: int) -> int:
    """The best end for a window starting at `start` that must end by `limit`."""
    if limit >= len(text):
        return len(text)
    floor = start + (limit - start) // 2
    paragraph = text.rfind("\n\n", floor, limit)
    if paragraph > floor:
        return paragraph
    sentences = [match.end() for match in _SENTENCE_END.finditer(text, floor, limit)]
    if sentences:
        return sentences[-1]
    space = max(text.rfind(" ", floor, limit), text.rfind("\n", floor, limit))
    return space if space > floor else limit


_DISPLAY_MATH = re.compile(r"\$\$.+?\$\$", re.DOTALL)


def _text_windows(text: str, start: int, end: int) -> list[tuple[int, int]]:
    # Display formulas are never cut: half a `$$ … $$` can't be shown or read as math.
    formulas = [(match.start(), match.end()) for match in _DISPLAY_MATH.finditer(text, start, end)]

    def formula_at(offset: int) -> tuple[int, int] | None:
        return next((span for span in formulas if span[0] < offset < span[1]), None)

    windows: list[tuple[int, int]] = []
    position = start
    while position < end:
        while position < end and text[position].isspace():
            position += 1
        if position >= end:
            break
        stop = end if end - position <= TARGET_CHARS else _cut_point(text, position, position + TARGET_CHARS)
        stop = min(stop, end)
        if (formula := formula_at(stop)) is not None:
            # Take the whole formula when it fits a window and a half, else stop before it.
            fits = formula[1] - position <= TARGET_CHARS * 3 // 2 or formula[0] <= position
            stop = formula[1] if fits else formula[0]
        windows.append((position, stop))
        if stop >= end:
            break
        # Overlap: restart a little before the cut, at a word boundary.
        restart = text.find(" ", stop - OVERLAP_CHARS, stop)
        next_position = restart + 1 if restart > position else stop
        if (formula := formula_at(next_position)) is not None:
            next_position = formula[0] if formula[0] > position else formula[1]
        position = next_position
    return windows


def _table_parts(text: str, block: _Block, caption: str) -> list[tuple[str, int, int]]:
    """(chunk text, start, end) parts of one table."""
    body = text[block.start:block.end].strip("\n")
    prefix = f"{caption}\n\n" if caption else ""
    if len(prefix) + len(body) <= MAX_TABLE_CHARS:
        return [(prefix + body, block.start, block.end)]
    lines = body.splitlines(keepends=True)
    header = "".join(lines[:2])
    parts: list[tuple[str, int, int]] = []
    rows: list[str] = []
    offset = block.start + len(header)
    part_start = offset
    for line in lines[2:]:
        if rows and len(prefix) + len(header) + sum(map(len, rows)) + len(line) > MAX_TABLE_CHARS:
            parts.append((prefix + header + "".join(rows).rstrip("\n"), part_start, offset))
            rows, part_start = [], offset
        rows.append(line)
        offset += len(line)
    if rows:
        parts.append((prefix + header + "".join(rows).rstrip("\n"), part_start, offset))
    return parts


def chunk_markdown(
    text: str,
    page_starts: list[int] | None = None,
    table_layers: list[tuple[int, int, str]] | None = None,
) -> list[Chunk]:
    """Chunks of `text`; `table_layers` are (start, end, text) from `Extraction.table_layers`.

    Each part of a row-split table carries the whole table's text layer: it can't be split by
    rows, and keyword search then finds every part of the table by any of its words.
    """
    page_starts = page_starts or [0]
    table_layers = table_layers or []

    def layer_of(block: _Block) -> str | None:
        found = [layer for start, end, layer in table_layers if start < block.end and end > block.start]
        return "\n".join(found) or None

    def page_of(offset: int) -> int:
        return max(1, bisect.bisect_right(page_starts, offset))

    blocks = _blocks(text)
    # A short block right before a table that reads like "Table 2: ..." is its caption. APA style
    # puts the label and the title on separate lines ("Tabela 2", then "Alternativas mais ..."),
    # so a label two blocks up takes the title between them too. Maps table -> first caption block.
    def short(block: _Block) -> bool:
        return not block.is_table and len(text[block.start:block.end].strip()) <= MAX_CAPTION_CHARS

    def is_label(block: _Block) -> bool:
        return short(block) and bool(_CAPTION.match(text[block.start:block.end].strip()))

    captions: dict[int, int] = {}
    for index, block in enumerate(blocks):
        if not block.is_table or index == 0:
            continue
        if is_label(blocks[index - 1]):
            captions[index] = index - 1
        elif index > 1 and is_label(blocks[index - 2]) and short(blocks[index - 1]):
            captions[index] = index - 2

    caption_blocks = {
        caption_index for index, first in captions.items() for caption_index in range(first, index)
    }
    pieces: list[tuple[str, str, int, int, str | None]] = []  # kind, text, start, end, search text
    run_start: int | None = None
    run_end = 0

    def flush_run():
        nonlocal run_start
        if run_start is not None:
            for start, end in _text_windows(text, run_start, run_end):
                pieces.append((KIND_TEXT, text[start:end].strip(), start, end, None))
        run_start = None

    for index, block in enumerate(blocks):
        if block.is_table:
            flush_run()
            caption_index = captions.get(index)
            caption = (
                text[blocks[caption_index].start:blocks[index - 1].end].strip()
                if caption_index is not None
                else ""
            )
            for part_text, start, end in _table_parts(text, block, caption):
                if caption_index is not None and start == block.start:
                    start = blocks[caption_index].start
                pieces.append((KIND_TABLE, part_text, start, end, layer_of(block)))
        elif index in caption_blocks:
            flush_run()
        else:
            if run_start is None:
                run_start = block.start
            run_end = block.end
    flush_run()

    return [
        Chunk(
            ordinal=ordinal,
            kind=kind,
            text=chunk_text,
            char_start=start,
            char_end=end,
            page_start=page_of(start),
            page_end=page_of(max(start, end - 1)),
            search_text=search_text,
        )
        for ordinal, (kind, chunk_text, start, end, search_text) in enumerate(pieces)
        if chunk_text
    ]
