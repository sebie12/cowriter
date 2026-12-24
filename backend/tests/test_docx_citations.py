import json
import tempfile
import unittest
import zipfile
from pathlib import Path
from xml.sax.saxutils import escape

from backend.database import db
from backend.services.citation_service import BibEntry, CitationService, match_document
from backend.services.docx_citations import field_citations, split_references, text_citations
from backend.tests.test_document_index import IndexTestCase


CONTENT_TYPES = (
    '<?xml version="1.0" encoding="UTF-8"?>'
    '<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">'
    '<Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>'
    '<Default Extension="xml" ContentType="application/xml"/>'
    '<Override PartName="/word/document.xml" '
    'ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml"/>'
    "</Types>"
)
RELS = (
    '<?xml version="1.0" encoding="UTF-8"?>'
    '<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">'
    '<Relationship Id="rId1" '
    'Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" '
    'Target="word/document.xml"/></Relationships>'
)
W_NS = "http://schemas.openxmlformats.org/wordprocessingml/2006/main"


def run(text: str) -> str:
    return f'<w:r><w:t xml:space="preserve">{escape(text)}</w:t></w:r>'


def field(instruction: str, shown: str) -> str:
    """A complex field split over several runs, as Word and Zotero write them."""
    half = len(instruction) // 2
    return (
        '<w:r><w:fldChar w:fldCharType="begin"/></w:r>'
        f'<w:r><w:instrText xml:space="preserve">{escape(instruction[:half])}</w:instrText></w:r>'
        f'<w:r><w:instrText xml:space="preserve">{escape(instruction[half:])}</w:instrText></w:r>'
        '<w:r><w:fldChar w:fldCharType="separate"/></w:r>'
        + run(shown)
        + '<w:r><w:fldChar w:fldCharType="end"/></w:r>'
    )


def write_docx(path: Path, paragraphs: list[str], extra: dict[str, str] | None = None) -> Path:
    body = "".join(f"<w:p>{paragraph}</w:p>" for paragraph in paragraphs)
    document = f'<?xml version="1.0" encoding="UTF-8"?><w:document xmlns:w="{W_NS}"><w:body>{body}</w:body></w:document>'
    with zipfile.ZipFile(path, "w") as archive:
        archive.writestr("[Content_Types].xml", CONTENT_TYPES)
        archive.writestr("_rels/.rels", RELS)
        archive.writestr("word/document.xml", document)
        for name, content in (extra or {}).items():
            archive.writestr(name, content)
    return path


AUTHOR_YEAR = """Introduction

Distraction causes many crashes (Islam and Shirani 2025). Telematics helps (Boylan et al., 2024; Shi et al. 2016, p. 4). As Hochreiter and Schmidhuber (1997) showed, LSTMs remember. A value in [0, 1] is no citation. Unknown work (Ghost 2001).

Referências

Boylan, James, Denny Meyer, and Won Sun Chen. 2024. “A Systematic Review of the Use of In-Vehicle Telematics in Monitoring Driving Behaviours.” Accident Analysis & Prevention 199.

Hochreiter, Sepp, and Jürgen Schmidhuber. 1997. “Long Short-Term Memory.” Neural Computation 9 (8): 1735–80.

Islam, Mouyid, and Niloufar Shirani. 2025. “Investigating the Factors Behind Cellphone-Distracted Crashes.” Journal of Safety Research.

Shi, Weisong, Jie Cao, Quan Zhang, Youhuizi Li, and Lanyu Xu. 2016. “Edge Computing: Vision and Challenges.” IEEE Internet of Things Journal 3 (5).

Anexo A

Raw sensor tables follow."""

NUMERIC = """Distraction causes crashes [2]. Edge computing keeps data local [1, 3]. Models compress well [3–4].

[1] W. Shi et al., "Edge computing: Vision and challenges," IEEE IoT Journal, 2016.

[2] M. Islam and N. Shirani, "Investigating the factors behind cellphone-distracted crashes," 2025.

[3] M. Satyanarayanan, "The emergence of edge computing," Computer, 2017.

[4] Google, "Model optimization," 2024."""


class TextCitationTests(unittest.TestCase):
    def test_author_year_citations_resolve_to_the_reference_list(self):
        cites, entries = text_citations(AUTHOR_YEAR)
        keys = [cite.key for cite in cites]
        self.assertEqual(keys, ["islam2025", "boylan2024", "shi2016", "hochreiter1997", "Ghost 2001"])
        self.assertNotIn("Ghost 2001", entries)
        self.assertEqual(cites[0].sentence, "Distraction causes many crashes (Islam and Shirani 2025).")
        self.assertEqual(entries["hochreiter1997"].title, "Long Short-Term Memory")
        self.assertEqual(entries["boylan2024"].year, 2024)

    def test_the_list_stops_at_an_appendix_and_is_found_without_a_heading(self):
        _body, entries = split_references(AUTHOR_YEAR)
        self.assertEqual(len(entries), 4)
        body, entries = split_references(AUTHOR_YEAR.replace("Referências\n\n", "").split("\n\nAnexo A")[0])
        self.assertEqual(len(entries), 4)
        self.assertTrue(body.startswith("Introduction"))

    def test_numeric_citations_with_lists_and_ranges(self):
        cites, entries = text_citations(NUMERIC)
        self.assertEqual([cite.key for cite in cites], ["[2]", "[1]", "[3]", "[4]"])
        self.assertEqual(entries["[3]"].title, "The emergence of edge computing")
        self.assertEqual(cites[1].sentence, "Edge computing keeps data local [1, 3].")


class FieldCitationTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)

    def test_zotero_fields_carry_titles_authors_and_years(self):
        payload = {"citationItems": [{
            "id": 42,
            "itemData": {
                "title": "Long Short-Term Memory",
                "author": [{"family": "Hochreiter", "given": "Sepp"}],
                "issued": {"date-parts": [[1997, 11]]},
            },
        }]}
        path = write_docx(self.folder / "essay.docx", [
            run("LSTMs keep long contexts ")
            + field("ADDIN ZOTERO_ITEM CSL_CITATION " + json.dumps(payload), "(Hochreiter 1997)")
            + run(". Another sentence."),
        ])
        cites, entries = field_citations(path)
        self.assertEqual([(c.key, c.sentence) for c in cites], [("42", "LSTMs keep long contexts (Hochreiter 1997).")])
        self.assertEqual(entries["42"], BibEntry(key="42", title="Long Short-Term Memory", authors=["Hochreiter, Sepp"], year=1997))

    def test_word_citations_resolve_against_its_bibliography(self):
        sources = (
            '<b:Sources xmlns:b="http://schemas.openxmlformats.org/officeDocument/2006/bibliography">'
            "<b:Source><b:Tag>Sat17</b:Tag><b:Title>The Emergence of Edge Computing</b:Title><b:Year>2017</b:Year>"
            "<b:Author><b:Author><b:NameList><b:Person><b:Last>Satyanarayanan</b:Last><b:First>Mahadev</b:First>"
            "</b:Person></b:NameList></b:Author></b:Author></b:Source></b:Sources>"
        )
        path = write_docx(
            self.folder / "essay.docx",
            [run("Edge keeps data close ") + field(" CITATION Sat17 \\l 2070 \\m Gho99", "(Satyanarayanan, 2017)")],
            {"customXml/item1.xml": sources},
        )
        cites, entries = field_citations(path)
        self.assertEqual([c.key for c in cites], ["Sat17", "Gho99"])
        self.assertEqual(entries["Sat17"].authors, ["Satyanarayanan, Mahadev"])
        self.assertNotIn("Gho99", entries)

    def test_no_fields_means_nothing_here(self):
        path = write_docx(self.folder / "essay.docx", [run("Plain (Smith 2020).")])
        self.assertEqual(field_citations(path), ([], {}))


class DocxImportTests(IndexTestCase):
    def setUp(self):
        super().setUp()
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        write_docx(self.root / "relatorio.docx", [run(line) for line in AUTHOR_YEAR.split("\n\n")])
        self.lstm = self.add_document(self.project, "lstm", "LSTM paper.")
        self.lstm.title = "Long short-term memory"
        self.edge = self.add_document(self.project, "edge-computing-vision-and-challenges", "Edge paper.")
        db.session.commit()

    def test_imports_a_word_essays_citations(self):
        result = CitationService().import_essay(self.project.id, str(self.root))
        self.assertEqual(result["essay_file"], "relatorio.docx")
        imported = [(row["cite_key"], row["number"], row["document_id"]) for row in result["imported"]]
        # The edge paper has no title: its filename is matched against the whole reference.
        self.assertEqual(imported, [("shi2016", 1, self.edge.id), ("hochreiter1997", 2, self.lstm.id)])
        unmatched = {row["key"]: row["reason"] for row in result["unmatched"]}
        self.assertEqual(
            unmatched, {"islam2025": "not_uploaded", "boylan2024": "not_uploaded", "Ghost 2001": "not_in_bibliography"}
        )
        self.assertIn("Investigating the Factors", next(r["title"] for r in result["unmatched"] if r["key"] == "islam2025"))


class MatchingTests(unittest.TestCase):
    def test_a_short_filename_never_matches_a_reference(self):
        from backend.database import Document

        paper = Document(filename="paper.pdf", title=None, authors=None, year=None)
        entry = BibEntry(key="k", title=None, authors=[], year=2020, text="Smith. 2020. A paper about things.")
        self.assertIsNone(match_document(entry, [paper]))
