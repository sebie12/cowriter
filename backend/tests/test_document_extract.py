import tempfile
import unittest
from pathlib import Path

from backend.documents.extract import (
    METHOD_LAYOUT,
    METHOD_LAYOUT_OCR,
    METHOD_PANDOC,
    METHOD_RAW,
    METHOD_TEXT_LAYER,
    ExtractionError,
    extract_document,
)
from backend.documents.layout import LayoutBox, LayoutPageError, LayoutUnavailable
from backend.documents.vision import VisionError

PAGE_HEIGHT = 792


def make_pdf(pages):
    """A minimal PDF; `pages` is a list of [(x, y_from_top, text), ...] (empty list = no text)."""
    objects = ["<< /Type /Catalog /Pages 2 0 R >>", None, "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"]
    kids = []
    for lines in pages:
        stream = "".join(
            f"BT /F1 12 Tf {x} {PAGE_HEIGHT - y} Td ({text}) Tj ET\n" for x, y, text in lines
        )
        objects.append(f"<< /Length {len(stream)} >>\nstream\n{stream}endstream")
        content_number = len(objects)
        objects.append(
            f"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 {PAGE_HEIGHT}] "
            f"/Resources << /Font << /F1 3 0 R >> >> /Contents {content_number} 0 R >>"
        )
        kids.append(f"{len(objects)} 0 R")
    objects[1] = f"<< /Type /Pages /Kids [{' '.join(kids)}] /Count {len(kids)} >>"
    output = b"%PDF-1.4\n"
    offsets = []
    for number, body in enumerate(objects, start=1):
        offsets.append(len(output))
        output += f"{number} 0 obj\n{body}\nendobj\n".encode("latin-1")
    xref = len(output)
    output += f"xref\n0 {len(objects) + 1}\n0000000000 65535 f \n".encode()
    output += "".join(f"{offset:010d} 00000 n \n" for offset in offsets).encode()
    output += f"trailer\n<< /Size {len(objects) + 1} /Root 1 0 R >>\nstartxref\n{xref}\n%%EOF\n".encode()
    return output


def box(label, y0, y1):
    return LayoutBox(label, 0.9, 40, y0, 560, y1)


class FakeLayout:
    def __init__(self, pages):
        self.pages = pages
        self.calls = []

    def boxes(self, path, page_index):
        self.calls.append(page_index)
        result = self.pages[page_index]
        if isinstance(result, Exception):
            raise result
        return result


class FakeVision:
    def __init__(self, replies=None, available=True, fail=False):
        self.replies = replies or {}
        self._available = available
        self.fail = fail
        self.calls = []

    def available(self):
        return self._available

    def recognize(self, image, kind):
        self.calls.append((kind, image.size))
        if self.fail:
            raise VisionError("model crashed")
        return self.replies.get(kind, "")


class PdfExtractionTests(unittest.TestCase):
    def setUp(self):
        temp_dir = tempfile.TemporaryDirectory()
        self.addCleanup(temp_dir.cleanup)
        self.directory = Path(temp_dir.name)
        self.pdf = self.directory / "paper.pdf"
        self.pdf.write_bytes(make_pdf([
            [
                (50, 60, "Contract Rolls"),
                (50, 100, "Body text about rolls."),
                (50, 140, "Horizon Share 1 2.7"),
                (50, 180, "J = pi F"),
                (500, 180, "(3)"),
                (300, 770, "7"),
            ],
            [(50, 60, "Second page text.")],
        ]))
        self.layout = FakeLayout([
            [
                box("doc_title", 50, 66),
                box("text", 90, 106),
                box("table", 130, 146),
                LayoutBox("display_formula", 0.9, 40, 170, 400, 186),
                LayoutBox("formula_number", 0.9, 490, 170, 560, 186),
                box("number", 760, 776),
            ],
            [box("text", 50, 66)],
        ])

    def test_layout_text_comes_from_the_pdf_and_tables_formulas_from_the_ocr_model(self):
        vision = FakeVision({"table": "| Horizon | Share |\n| --- | --- |\n| 1 | 2.7 |", "formula": "J=\\pi F"})
        progress = []

        result = extract_document(
            self.pdf, "pdf", layout=self.layout, vision=vision,
            progress=lambda done, total: progress.append((done, total)),
        )

        self.assertEqual(result.method, METHOD_LAYOUT_OCR)
        self.assertEqual(result.text.split("\n\n"), [
            "# Contract Rolls",
            "Body text about rolls.",
            "| Horizon | Share |\n| --- | --- |\n| 1 | 2.7 |",
            "$$ J=\\pi F $$ (3)",
            "Second page text.",
        ])
        self.assertEqual(result.page_starts[0], 0)
        self.assertEqual(result.text[result.page_starts[1]:], "Second page text.")
        self.assertEqual([kind for kind, _size in vision.calls], ["table", "formula"])
        self.assertEqual(progress, [(1, 2), (2, 2)])
        [(start, end, layer)] = result.table_layers
        self.assertEqual(result.text[start:end], "| Horizon | Share |\n| --- | --- |\n| 1 | 2.7 |")
        self.assertEqual(layer, "Horizon Share 1 2.7")

    def test_page_headers_are_kept_once_ignoring_page_numbers(self):
        pdf = self.directory / "journal.pdf"
        pdf.write_bytes(make_pdf([
            [(50, 30, "Analise Social, vol. 40, p. 1"), (50, 100, "First page.")],
            [(50, 30, "Analise Social, vol. 40, p. 2"), (50, 100, "Second page.")],
        ]))
        layout = FakeLayout([
            [box("header", 20, 36), box("text", 90, 106)],
            [box("header", 20, 36), box("text", 90, 106)],
        ])

        result = extract_document(pdf, "pdf", layout=layout, vision=FakeVision(available=False))

        self.assertEqual(result.text.split("\n\n"), [
            "Analise Social, vol. 40, p. 1", "First page.", "Second page.",
        ])

    def test_without_the_ocr_model_tables_and_formulas_use_the_text_layer(self):
        result = extract_document(self.pdf, "pdf", layout=self.layout, vision=FakeVision(available=False))

        self.assertEqual(result.table_layers, [])

        self.assertEqual(result.method, METHOD_LAYOUT)
        self.assertIn("Horizon Share 1 2.7", result.text)
        self.assertIn("J = pi F (3)", result.text)

    def test_a_failed_ocr_call_falls_back_to_the_text_layer(self):
        with self.assertLogs("backend.documents.extract", "WARNING"):
            result = extract_document(self.pdf, "pdf", layout=self.layout, vision=FakeVision(fail=True))

        self.assertIn("Horizon Share 1 2.7", result.text)

    def test_a_stopped_layout_worker_falls_back_to_page_text(self):
        layout = FakeLayout([LayoutUnavailable("The layout worker stopped."), []])

        with self.assertLogs("backend.documents.extract", "WARNING"):
            result = extract_document(self.pdf, "pdf", layout=layout, vision=FakeVision())

        self.assertEqual(result.method, METHOD_TEXT_LAYER)
        self.assertEqual(layout.calls, [0])  # not asked again after it stopped
        self.assertIn("Body text about rolls.", result.text)
        self.assertIn("Second page text.", result.text)

    def test_one_failed_page_uses_its_text_layer_and_keeps_the_layout_for_the_rest(self):
        layout = FakeLayout([LayoutPageError("bad page"), [box("text", 50, 66)]])

        with self.assertLogs("backend.documents.extract", "WARNING"):
            result = extract_document(self.pdf, "pdf", layout=layout, vision=FakeVision())

        self.assertEqual(result.method, METHOD_LAYOUT_OCR)
        self.assertEqual(layout.calls, [0, 1])
        self.assertIn("Body text about rolls.", result.text)

    def test_scanned_pages_are_read_by_the_ocr_model(self):
        scanned = self.directory / "scan.pdf"
        scanned.write_bytes(make_pdf([[]]))
        layout = FakeLayout([[box("text", 90, 106)]])

        result = extract_document(scanned, "pdf", layout=layout, vision=FakeVision({"text": "Scanned words."}))

        self.assertEqual(result.text, "Scanned words.")

    def test_scanned_pdf_without_the_ocr_model_is_an_error(self):
        scanned = self.directory / "scan.pdf"
        scanned.write_bytes(make_pdf([[]]))

        with self.assertRaisesRegex(ExtractionError, "no text layer"):
            extract_document(scanned, "pdf", layout=None, vision=None)

    def test_unreadable_pdf_is_an_error(self):
        broken = self.directory / "broken.pdf"
        broken.write_bytes(b"%PDF-1.4\nnot really a pdf")

        with self.assertRaisesRegex(ExtractionError, "could not be read"):
            extract_document(broken, "pdf")


class OtherFormatTests(unittest.TestCase):
    def setUp(self):
        temp_dir = tempfile.TemporaryDirectory()
        self.addCleanup(temp_dir.cleanup)
        self.directory = Path(temp_dir.name)

    def test_latex_tables_become_markdown_tables(self):
        path = self.directory / "essay.tex"
        path.write_text(
            "\\section{Results}\nSome text.\n\n"
            "\\begin{tabular}{ll}\nA & B \\\\\n1 & 2 \\\\\n\\end{tabular}\n",
            encoding="utf-8",
        )

        result = extract_document(path, "tex")

        self.assertEqual(result.method, METHOD_PANDOC)
        self.assertIn("# Results", result.text)
        self.assertRegex(result.text, r"\|\s*A\s*\|\s*B\s*\|")

    def test_latex_math_reads_as_text_and_links_keep_only_their_text(self):
        path = self.directory / "essay.tex"
        path.write_text(
            "We fit $\\beta = 1.75 \\pm 0.15$ with $\\Delta r_0 = 1.5$ km "
            "using \\href{https://example.com}{Cursor Pro} daily.\n",
            encoding="utf-8",
        )

        text = extract_document(path, "tex").text

        self.assertIn("β\u2004=\u20041.75\u2005±\u20050.15", text)
        self.assertIn("Δr₀", text)
        self.assertIn("using Cursor Pro daily", text)

    def test_markdown_and_text_are_kept_as_is(self):
        path = self.directory / "notes.md"
        path.write_text("# Notes\n\n\n\nA line.\n", encoding="utf-8")

        result = extract_document(path, "md")

        self.assertEqual((result.text, result.method, result.page_count), ("# Notes\n\nA line.", METHOD_RAW, 1))

    def test_empty_document_is_an_error(self):
        path = self.directory / "empty.txt"
        path.write_text("   \n", encoding="utf-8")

        with self.assertRaises(ExtractionError):
            extract_document(path, "txt")


if __name__ == "__main__":
    unittest.main()
