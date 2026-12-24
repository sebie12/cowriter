import tempfile
import unittest
from pathlib import Path

from backend.evals import retrieval
from backend.evals.retrieval import Corpus, Extracted, Passage, Source, contains


def extracted(text):
    return Extracted(text=text, page_starts=[0], method="raw", seconds=0.0, pages=1)


def example(project, question, evidence, *, tags=None, language="en"):
    return {
        "id": f"file_qa/{project}/01",
        "project": project,
        "language": language,
        "tags": tags or [],
        "input": {"project": project, "question": question},
        "expected": {"evidence": evidence, "answerable": True},
    }


class EvidenceMatchTests(unittest.TestCase):
    def test_matches_despite_case_accents_punctuation_and_table_pipes(self):
        passage = Passage.of("| Horizon | Share |\n| --- | --- |\n| 22 | 11,222 | 6,047 | 53.9 | 10,072 |")

        self.assertTrue(contains(passage, "22 11,222 6,047 53.9 10,072"))
        self.assertTrue(contains(Passage.of("La EDUCACIÓN primária."), "la educacion primaria"))

    def test_short_evidence_must_appear_as_a_whole_phrase(self):
        passage = Passage.of("Email 65.2 and Forums 23.1")

        self.assertTrue(contains(passage, "Email 65.2"))
        self.assertFalse(contains(passage, "Email 23.1"))

    def test_long_evidence_split_across_chunks_needs_most_of_it(self):
        evidence = " ".join(f"word{i}" for i in range(20))
        most = " ".join(f"word{i}" for i in range(16))
        half = " ".join(f"word{i}" for i in range(8))

        self.assertTrue(contains(Passage.of(most), evidence))
        self.assertFalse(contains(Passage.of(half), evidence))

    def test_empty_evidence_never_matches(self):
        self.assertFalse(contains(Passage.of("anything"), " ?! "))


class EvaluateTests(unittest.TestCase):
    def setUp(self):
        self.sources = [
            Source("alpha", Path("alpha.pdf"), "en"),
            Source("beta", Path("beta.tex"), "en"),
        ]
        self.corpus = Corpus.build(self.sources, [
            extracted("Intro about rivers.\n\nThe gauge recorded a flow of 412 cubic metres per second."),
            extracted("Notes on rivers and flow in general.\n\nAnother rivers flow note, flow flow."),
        ])

    def test_rank_is_the_first_chunk_of_the_right_document_holding_the_evidence(self):
        item = example("alpha", "What flow did the gauge record?", ["a flow of 412 cubic metres per second"])

        result = retrieval.evaluate(self.corpus, item, "project", "bm25")

        self.assertEqual((result["rank"], result["in_text"], result["source"]), (1, True, "pdf"))

    def test_pooled_scope_searches_every_document(self):
        item = example("alpha", "rivers flow flow", ["a flow of 412 cubic metres per second"])

        pooled = retrieval.evaluate(self.corpus, item, "pooled", "bm25")
        project = retrieval.evaluate(self.corpus, item, "project", "bm25")

        self.assertEqual(pooled["top"]["project"], "beta")
        self.assertGreater(pooled["rank"], project["rank"])

    def test_evidence_lost_in_extraction_is_reported(self):
        item = example("alpha", "What flow?", ["a reading that extraction dropped entirely here"])

        result = retrieval.evaluate(self.corpus, item, "project", "bm25")

        self.assertEqual((result["rank"], result["in_text"]), (None, False))


class MetricsTests(unittest.TestCase):
    def test_recall_mrr_and_groups(self):
        results = [
            {"rank": 1, "in_text": True, "language": "en", "source": "pdf", "tags": ["table"]},
            {"rank": 4, "in_text": True, "language": "pt", "source": "pdf", "tags": []},
            {"rank": None, "in_text": False, "language": "pt", "source": "tex", "tags": []},
        ]

        summary = retrieval.metrics(results)

        self.assertEqual(summary["n"], 3)
        self.assertAlmostEqual(summary["recall@1"], 1 / 3)
        self.assertAlmostEqual(summary["recall@5"], 2 / 3)
        self.assertAlmostEqual(summary["mrr@10"], (1 + 1 / 4) / 3)
        self.assertAlmostEqual(summary["in_text"], 2 / 3)
        grouped = retrieval.groups(results)
        self.assertEqual(len(grouped["tag:table"]), 1)
        self.assertEqual(len(grouped["lang:pt"]), 2)
        self.assertEqual(len(grouped["source:tex"]), 1)

    def test_report_lists_each_config_and_group(self):
        summary = {
            "configs": [{
                "extraction": "text-layer", "scope": "pooled", "ranker": "bm25",
                "groups": {"all": retrieval.metrics([{"rank": 2, "in_text": True}])},
            }],
            "extraction_stats": {"text-layer": {"pdf_pages": 10, "pdf_seconds": 5.0}},
        }

        report = retrieval.format_report(summary)

        self.assertIn("text-layer  pooled  bm25    all", report)
        self.assertIn("0.5 s/page", report)


class ExtractionCacheTests(unittest.TestCase):
    def test_extracts_once_and_redoes_it_when_the_file_changes(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            path = root / "notes.md"
            path.write_text("First version.", encoding="utf-8")
            source = Source("notes", path, "en")
            log = []
            cache = root / "cache"

            def extract():
                return retrieval.extract_cached(
                    source, "text-layer", cache_dir=cache, tools=lambda: self.fail("no OCR for .md"),
                    log=log.append,
                )

            self.assertEqual(extract().text, "First version.")
            self.assertEqual(extract().text, "First version.")
            self.assertEqual(len(log), 1)

            path.write_text("Second version.", encoding="utf-8")
            self.assertEqual(extract().text, "Second version.")
            self.assertEqual(len(log), 2)


if __name__ == "__main__":
    unittest.main()
