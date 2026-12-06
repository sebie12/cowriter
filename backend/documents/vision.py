"""Read page regions with PaddleOCR-VL served by the user's local Ollama.

Only regions the PDF's text layer can't represent well go here: tables (returned as OTSL and
converted to Markdown), display formulas (LaTeX) and text regions without a text layer
(scanned pages).
"""

import io
import os
import re
from typing import Any, Callable

import ollama

from backend.auth.providers.Ollama import normalize_ollama_server_url
from backend.documents.otsl import otsl_to_markdown

DEFAULT_OCR_MODEL = "hf.co/PaddlePaddle/PaddleOCR-VL-1.5-GGUF"
DEFAULT_OLLAMA_URL = "http://127.0.0.1:11434"
PROMPTS = {
    "table": "Table Recognition:",
    "formula": "Formula Recognition:",
    "text": "OCR:",
}
# Enough room for a full-page table's image tokens plus its OTSL output.
OPTIONS = {"temperature": 0, "num_ctx": 8192, "num_predict": 4096}
_DISPLAY_MATH = re.compile(r"^\s*(?:\\\[|\$\$)\s*(.*?)\s*(?:\\\]|\$\$)\s*$", re.DOTALL)
_ARRAY_WRAPPER = re.compile(r"^\\begin\{array\}\{[a-z]*\}\{(.*)\}\\end\{array\}$", re.DOTALL)
_UPRIGHT_TEXT = re.compile(r"(\\(?:mathrm|text|operatorname|mathit|mathbf))\{([^{}]*)\}")


class VisionError(RuntimeError):
    """The OCR model could not read a region."""


def ocr_model() -> str:
    return os.environ.get("COWRITER_OCR_MODEL", "").strip() or DEFAULT_OCR_MODEL


def clean_formula(latex: str) -> str:
    """Strip the display-math and single-cell array wrappers the model adds."""
    latex = latex.strip()
    match = _DISPLAY_MATH.match(latex)
    if match:
        latex = match.group(1).strip()
    match = _ARRAY_WRAPPER.match(latex)
    if match:
        latex = match.group(1).strip()
    # The model spaces out the letters of upright text ("\mathrm{f i x e d}"); "~" marks
    # real spaces there.
    return _UPRIGHT_TEXT.sub(lambda m: m.group(1) + "{" + m.group(2).replace(" ", "") + "}", latex)


class VisionRecognizer:
    def __init__(
        self,
        server_url: str,
        model: str | None = None,
        client_factory: Callable[..., Any] = ollama.Client,
        timeout: float = 300,
    ):
        self.server_url = normalize_ollama_server_url(server_url)
        self.model = model or ocr_model()
        self._client = client_factory(host=self.server_url, timeout=timeout)
        self._available: bool | None = None

    def available(self) -> bool:
        """Whether Ollama answers and has the OCR model; checked once."""
        if self._available is None:
            try:
                self._client.show(self.model)
                self._available = True
            except Exception:
                self._available = False
        return self._available

    def recognize(self, image: Any, kind: str) -> str:
        """Read a PIL image of one region; `kind` is table, formula or text."""
        buffer = io.BytesIO()
        image.save(buffer, format="PNG")
        try:
            reply = self._client.chat(
                model=self.model,
                messages=[{
                    "role": "user",
                    "content": PROMPTS[kind],
                    "images": [buffer.getvalue()],
                }],
                options=OPTIONS,
            )
        except Exception as error:
            raise VisionError(f"The OCR model could not read a {kind} region: {error}") from error
        content = (reply["message"]["content"] or "").strip()
        if kind == "table":
            return otsl_to_markdown(content)
        if kind == "formula":
            return clean_formula(content)
        return content
