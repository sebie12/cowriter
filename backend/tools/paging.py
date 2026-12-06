def page_text(text: str, offset: int, max_chars: int | None) -> tuple[str, int | None]:
    """Slice text from offset, ending on whitespace so words aren't split.

    Returns the slice and the offset to continue from, or None when the text is finished.
    """
    if max_chars is None or offset + max_chars >= len(text):
        return text[offset:], None
    end = offset + max_chars
    boundary = text.rfind(" ", offset, end)
    newline = text.rfind("\n", offset, end)
    boundary = max(boundary, newline)
    if boundary > offset:
        end = boundary + 1
    return text[offset:end], end
