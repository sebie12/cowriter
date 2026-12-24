"""Convert PaddleOCR-VL's OTSL table output to a Markdown table.

OTSL writes a table as a cell stream: `<fcel>` starts a cell with text, `<ecel>` is an empty
cell, `<lcel>`/`<ucel>`/`<xcel>` continue the cell to the left/above/up-left (merged cells),
and `<nl>` ends a row. Merged cells repeat their value here, so every row still reads on its
own when a long table is split by rows.
"""

import re

_TOKEN = re.compile(r"(<fcel>|<ecel>|<lcel>|<ucel>|<xcel>|<nl>)")
_CELL_TOKENS = {"<fcel>", "<ecel>", "<lcel>", "<ucel>", "<xcel>"}


def is_otsl(text: str) -> bool:
    return "<fcel>" in text or "<ecel>" in text


def _parse(text: str) -> list[list[tuple[str, str]]]:
    """Rows of (token, text) cells."""
    rows: list[list[tuple[str, str]]] = []
    row: list[tuple[str, str]] = []
    token = None
    for part in _TOKEN.split(text):
        if part == "<nl>":
            if token is not None:
                row.append((token, ""))
                token = None
            if row:
                rows.append(row)
            row = []
        elif part in _CELL_TOKENS:
            if token is not None:
                row.append((token, ""))
            token = part
        elif token is not None:
            row.append((token, part))
            token = None
    if token is not None:
        row.append((token, ""))
    if row:
        rows.append(row)
    return rows


def _resolve(rows: list[list[tuple[str, str]]]) -> list[list[str]]:
    width = max(len(row) for row in rows)
    grid: list[list[str]] = []
    for row_index, row in enumerate(rows):
        values: list[str] = []
        for column, (token, text) in enumerate(row + [("<ecel>", "")] * (width - len(row))):
            above = grid[row_index - 1][column] if row_index > 0 else ""
            left = values[column - 1] if column > 0 else ""
            if token == "<fcel>":
                values.append(" ".join(text.split()))
            elif token == "<lcel>":
                values.append(left)
            elif token == "<ucel>":
                values.append(above)
            elif token == "<xcel>":
                values.append(grid[row_index - 1][column - 1] if row_index > 0 and column > 0 else "")
            else:
                values.append("")
        grid.append(values)
    return grid


def _escape(cell: str) -> str:
    return cell.replace("\\", "\\\\").replace("|", "\\|")


def otsl_to_markdown(text: str) -> str:
    """The table as Markdown; text without OTSL cells comes back stripped."""
    if not is_otsl(text):
        return text.strip()
    rows = _parse(text)
    if not rows:
        return ""
    grid = _resolve(rows)
    header, *body = grid
    lines = [
        "| " + " | ".join(_escape(cell) for cell in header) + " |",
        "|" + "|".join(" --- " for _ in header) + "|",
    ]
    lines.extend("| " + " | ".join(_escape(cell) for cell in row) + " |" for row in body)
    return "\n".join(lines)
