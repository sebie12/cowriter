import tempfile
from pathlib import Path

from backend.database import Citation, Document, db
from backend.services.citation_service import (
    BibEntry,
    CitationError,
    CitationService,
    ensure_bib_entry,
    essay_cites,
    match_document,
    parse_bib,
    resolve_bib_file,
)
from backend.tests.test_document_index import IndexTestCase


BIB = r"""
@article{flores2021,
  author = {Flores, Maria and Gago, Ana},
  title = {{Remote Teaching} during the Pandemic},
  year = 2021,
}
@comment{ignored}
@book{levy2008, title="L\'evy flights of bank notes", author="Brockmann, Dirk", year={2008}}
@misc{missing, title = {A paper nobody uploaded}, year = {2020}}
"""

ESSAY = r"""\documentclass{article}
\begin{document}
Teachers adapted quickly to distance learning \cite{flores2021}. Bank notes travel
in L\'evy flights~\citep[p.~3]{levy2008,missing}.

Unknown work is cited too \citet{ghost}. And again \cite{flores2021}.
\bibliography{refs}
\end{document}
"""


class BibParsingTests(IndexTestCase):
    def test_parses_entries_with_braces_quotes_and_bare_years(self):
        entries = parse_bib(BIB)
        self.assertEqual(set(entries), {"flores2021", "levy2008", "missing"})
        self.assertEqual(entries["flores2021"].title, "Remote Teaching during the Pandemic")
        self.assertEqual(entries["flores2021"].authors, ["Flores, Maria", "Gago, Ana"])
        self.assertEqual(entries["flores2021"].year, 2021)
        self.assertEqual(entries["levy2008"].year, 2008)

    def test_essay_cites_in_order_with_their_sentence(self):
        cites = essay_cites(ESSAY)
        self.assertEqual([cite.key for cite in cites], ["flores2021", "levy2008", "missing", "ghost"])
        self.assertEqual(cites[0].sentence, "Teachers adapted quickly to distance learning.")
        self.assertIn("Bank notes travel", cites[1].sentence)

    def test_matches_documents_by_title_with_author_and_year(self):
        document = Document(
            project_id=self.project.id, filename="paper.pdf", stored_name="x", extension="pdf",
            content_type="application/pdf", size_bytes=1, sha256="a",
            title="Remote teaching during the pandemic", authors=["Maria Flores"], year=2021,
        )
        entry = BibEntry(key="k", title="Remote Teaching during the Pandemic", authors=["Flores, M."], year=2021)
        self.assertIs(match_document(entry, [document]), document)
        other = BibEntry(key="k", title="Something else entirely", authors=[], year=None)
        self.assertIsNone(match_document(other, [document]))


class CitationServiceTests(IndexTestCase):
    def setUp(self):
        super().setUp()
        self.service = CitationService()
        self.first = self.index(self.add_document(self.project, "first", "Rivers carry sediment."))
        self.second = self.index(self.add_document(self.project, "second", "Markets roll contracts."))

    def test_numbers_sources_in_order_of_first_citation_and_reuses_them(self):
        a = self.service.add(self.project.id, document_id=self.second.id, claim="Markets roll.")
        b = self.service.add(self.project.id, document_id=self.first.id, claim="Rivers carry.")
        c = self.service.add(self.project.id, document_id=self.second.id, claim="Contracts roll.")
        self.assertEqual((a.number, b.number, c.number), (1, 2, 1))
        self.assertEqual(self.service.numbers(self.project.id), {self.second.id: 1, self.first.id: 2})
        self.assertEqual(self.service.number_for(self.other_project.id, self.first.id), 1)

    def test_deleting_does_not_renumber(self):
        a = self.service.add(self.project.id, document_id=self.first.id, claim="Rivers carry.")
        self.service.add(self.project.id, document_id=self.second.id, claim="Markets roll.")
        self.assertTrue(self.service.delete(self.project.id, a.id))
        self.assertEqual([row["number"] for row in self.service.list(self.project.id)], [2])
        # A third source still takes the next number, not the freed one.
        third = self.index(self.add_document(self.project, "third", "Glaciers melt."))
        self.assertEqual(self.service.add(self.project.id, document_id=third.id, claim="Ice.").number, 3)

    def test_rejects_other_projects_sources_and_bad_input(self):
        elsewhere = self.index(self.add_document(self.other_project, "elsewhere", "Elsewhere."))
        with self.assertRaises(CitationError) as caught:
            self.service.add(self.project.id, document_id=elsewhere.id, claim="x")
        self.assertEqual(caught.exception.status_code, 404)
        with self.assertRaises(CitationError):
            self.service.add(self.project.id, document_id=self.first.id, claim="  ")
        self.assertFalse(self.service.delete(self.other_project.id, 999))

    def test_a_stale_chunk_id_is_dropped(self):
        citation = self.service.add(self.project.id, document_id=self.first.id, claim="x", chunk_id=123456)
        self.assertIsNone(citation.chunk_id)

    def test_citations_go_with_their_source(self):
        self.service.add(self.project.id, document_id=self.first.id, claim="Rivers carry.")
        db.session.execute(db.text("PRAGMA foreign_keys=ON"))
        db.session.delete(db.session.get(Document, self.first.id))
        db.session.commit()
        self.assertEqual(Citation.query.count(), 0)


class ImportEssayTests(IndexTestCase):
    def setUp(self):
        super().setUp()
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        (self.root / "main.tex").write_text(ESSAY, encoding="utf-8")
        (self.root / "refs.bib").write_text(BIB, encoding="utf-8")
        self.service = CitationService()
        self.flores = self.add_document(self.project, "flores", "Remote teaching.")
        self.flores.title = "Remote teaching during the pandemic"
        self.levy = self.add_document(self.project, "levy", "Bank notes.")
        self.levy.title = "Lévy flights of bank notes"
        db.session.commit()

    def test_imports_matched_keys_in_order_and_reports_the_rest(self):
        result = self.service.import_essay(self.project.id, str(self.root))
        self.assertEqual(result["essay_file"], "main.tex")
        imported = [(row["cite_key"], row["number"], row["origin"]) for row in result["imported"]]
        self.assertEqual(imported, [("flores2021", 1, "essay"), ("levy2008", 2, "essay")])
        self.assertEqual(
            result["unmatched"],
            [
                {"key": "missing", "title": "A paper nobody uploaded", "reason": "not_uploaded"},
                {"key": "ghost", "title": None, "reason": "not_in_bibliography"},
            ],
        )
        again = self.service.import_essay(self.project.id, str(self.root))
        self.assertEqual(again["imported"], [])
        self.assertEqual(again["already_imported"], 2)

    def test_needs_a_folder_with_latex(self):
        with self.assertRaises(CitationError) as caught:
            self.service.import_essay(self.project.id, None)
        self.assertEqual(caught.exception.status_code, 409)
        (self.root / "main.tex").unlink()
        with self.assertRaises(CitationError):
            self.service.import_essay(self.project.id, str(self.root))


class LatexAutoBibTests(IndexTestCase):
    def setUp(self):
        super().setUp()
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.service = CitationService()

    def test_resolve_bib_file_prefers_declared_then_existing_then_creates_references_bib(self):
        main = self.root / "main.tex"
        main.write_text("\\begin{document}\n\\bibliography{bibliografia}\n\\end{document}\n", encoding="utf-8")
        (self.root / "bibliografia.bib").write_text("", encoding="utf-8")
        (self.root / "other.bib").write_text("", encoding="utf-8")
        path, created = resolve_bib_file(self.root, main, create_if_missing=True)
        self.assertEqual(path.resolve(), (self.root / "bibliografia.bib").resolve())
        self.assertFalse(created)

        (self.root / "bibliografia.bib").unlink()
        main.write_text("\\begin{document}\nNo bibliography command.\n\\end{document}\n", encoding="utf-8")
        path, created = resolve_bib_file(self.root, main, create_if_missing=True)
        self.assertEqual(path.resolve(), (self.root / "other.bib").resolve())
        self.assertFalse(created)

        (self.root / "other.bib").unlink()
        path, created = resolve_bib_file(self.root, main, create_if_missing=True)
        self.assertEqual(path.resolve(), (self.root / "references.bib").resolve())
        self.assertTrue(created)
        self.assertTrue((self.root / "references.bib").is_file())

    def test_ensure_bib_entry_fetches_existing_without_duplicating(self):
        (self.root / "main.tex").write_text(ESSAY, encoding="utf-8")
        (self.root / "refs.bib").write_text(BIB, encoding="utf-8")
        flores = self.add_document(self.project, "flores", "Remote teaching.")
        flores.title = "Remote teaching during the pandemic"
        flores.authors = ["Maria Flores"]
        flores.year = 2021
        db.session.commit()

        key, bib_rel, registered = ensure_bib_entry(str(self.root), flores)
        self.assertEqual((key, bib_rel, registered), ("flores2021", "refs.bib", False))
        self.assertEqual((self.root / "refs.bib").read_text(encoding="utf-8"), BIB)

        key2, bib_rel2, registered2 = ensure_bib_entry(str(self.root), flores, preferred_key="FLORES2021")
        self.assertEqual((key2, bib_rel2, registered2), ("flores2021", "refs.bib", False))

    def test_ensure_bib_entry_registers_escaped_entry_and_handles_collisions(self):
        (self.root / "main.tex").write_text("\\begin{document}\nHi\n\\end{document}\n", encoding="utf-8")
        doc1 = self.add_document(self.project, "doc1", "Body one.")
        doc1.title = "Cost & Energy_Use: 100% #1 $test"
        doc1.authors = ["John Smith"]
        doc1.year = 2020
        doc2 = self.add_document(self.project, "doc2", "Body two.")
        doc2.title = "Second Paper on Another Topic"
        doc2.authors = ["Jane Smith"]
        doc2.year = 2020
        doc3 = self.add_document(self.project, "doc3", "Body three.")
        doc3.title = "Third Distinct Study"
        doc3.authors = ["Alex Smith"]
        doc3.year = 2020
        db.session.commit()

        k1, rel1, reg1 = ensure_bib_entry(str(self.root), doc1)
        k2, rel2, reg2 = ensure_bib_entry(str(self.root), doc2)
        k3, rel3, reg3 = ensure_bib_entry(str(self.root), doc3)
        self.assertEqual((k1, k2, k3), ("smith2020", "smith2020a", "smith2020b"))
        self.assertEqual((rel1, rel2, rel3), ("references.bib", "references.bib", "references.bib"))
        self.assertEqual((reg1, reg2, reg3), (True, True, True))
        content = (self.root / "references.bib").read_text(encoding="utf-8")
        self.assertIn(r"title = {{Cost \& Energy\_Use: 100\% \#1 \$test}}", content)
        parsed = parse_bib(content)
        self.assertEqual(set(parsed), {"smith2020", "smith2020a", "smith2020b"})

    def test_add_registers_bib_entry_and_reuses_key_on_second_citation(self):
        (self.root / "main.tex").write_text("\\begin{document}\nHi\n\\end{document}\n", encoding="utf-8")
        doc = self.add_document(self.project, "paper", "Rivers carry sediment.")
        doc.title = "Sediment Transport Analysis"
        doc.authors = ["Ada Lovelace"]
        doc.year = 2024
        db.session.commit()

        first = self.service.add(
            self.project.id,
            document_id=doc.id,
            claim="Rivers carry sediment.",
            project_path=str(self.root),
        )
        self.assertEqual(first.cite_key, "lovelace2024")
        self.assertEqual(first._bib_file, "references.bib")
        self.assertTrue(first._bib_registered)

        second = self.service.add(
            self.project.id,
            document_id=doc.id,
            claim="Sediment moves downstream.",
            project_path=str(self.root),
        )
        self.assertEqual(second.cite_key, "lovelace2024")
        self.assertEqual(second._bib_file, "references.bib")
        self.assertFalse(second._bib_registered)
        content = (self.root / "references.bib").read_text(encoding="utf-8")
        self.assertEqual(content.count("@misc{lovelace2024,"), 1)
