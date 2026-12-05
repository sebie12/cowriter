import json
import tempfile
import unittest
from pathlib import Path

from backend.evals import datasets as ds
from backend.evals.validator import create_app


PAPER = "The first data set follows 100 users for six months. The radius grows logarithmically."


def proofreading_record(number, draft="Ths draft is short.", quote="Ths"):
    return {
        "id": f"proofreading/p1/{number:02d}",
        "dataset": "proofreading",
        "project": "p1",
        "language": "en",
        "input": {"draft": draft, "essay_project": "p1"},
        "expected": {
            "topic": {"on_topic": True},
            "issues": [{"type": "spelling", "quote": quote, "explanation": "Typo.", "suggestion": "This"}],
        },
        "notes": "test",
    }


def file_qa_record(evidence="follows 100 users for six months"):
    return {
        "id": "file_qa/p1/01",
        "dataset": "file_qa",
        "project": "p1",
        "language": "en",
        "input": {"project": "p1", "question": "How many users?"},
        "expected": {"answer": "100", "evidence": [evidence], "file": "main.tex", "answerable": True},
        "notes": "test",
    }


class DatasetTestCase(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        root = Path(self.tmp.name)
        self.data_dir = root / "data"
        self.text_dir = root / "text"
        (self.data_dir / "generated").mkdir(parents=True)
        self.text_dir.mkdir()
        (self.text_dir / "p1.txt").write_text(PAPER, encoding="utf-8")
        self.write("proofreading", [proofreading_record(1), proofreading_record(2), proofreading_record(3)])
        self.write("file_qa", [file_qa_record()])

    def tearDown(self):
        self.tmp.cleanup()

    def write(self, name, records):
        ds.generated_path(name, self.data_dir).write_text(
            "".join(json.dumps(record) + "\n" for record in records), encoding="utf-8"
        )

    def project_text(self, project):
        path = self.text_dir / f"{project}.txt"
        return path.read_text(encoding="utf-8") if path.exists() else None


class MergeTests(DatasetTestCase):
    def test_unvalidated_examples_are_usable(self):
        examples = ds.load_dataset("proofreading", data_dir=self.data_dir)
        self.assertEqual([e["validation_status"] for e in examples], ["unvalidated"] * 3)

    def test_validated_answer_wins_and_comes_first(self):
        edited = {"topic": {"on_topic": True}, "issues": []}
        ds.set_validation("proofreading", "proofreading/p1/03", status="validated", expected=edited,
                          data_dir=self.data_dir, project_text=self.project_text)
        examples = ds.load_dataset("proofreading", data_dir=self.data_dir)
        self.assertEqual(examples[0]["id"], "proofreading/p1/03")
        self.assertEqual(examples[0]["expected"], edited)
        self.assertEqual(examples[1]["expected"]["issues"][0]["quote"], "Ths")

    def test_rejected_examples_are_excluded(self):
        ds.set_validation("proofreading", "proofreading/p1/02", status="rejected", expected=None,
                          data_dir=self.data_dir, project_text=self.project_text)
        ids = [e["id"] for e in ds.load_dataset("proofreading", data_dir=self.data_dir)]
        self.assertNotIn("proofreading/p1/02", ids)
        everything = ds.load_dataset("proofreading", statuses=("validated", "unvalidated", "rejected"), data_dir=self.data_dir)
        self.assertEqual(len(everything), 3)

    def test_changed_generated_example_marks_review_stale(self):
        ds.set_validation("proofreading", "proofreading/p1/01", status="validated",
                          expected=proofreading_record(1)["expected"], data_dir=self.data_dir, project_text=self.project_text)
        self.write("proofreading", [proofreading_record(1, draft="Ths draft changed."), proofreading_record(2), proofreading_record(3)])
        example = ds.load_dataset("proofreading", data_dir=self.data_dir)[0]
        self.assertTrue(example["stale"])

    def test_clear_validation_restores_generated(self):
        ds.set_validation("proofreading", "proofreading/p1/01", status="rejected", expected=None,
                          data_dir=self.data_dir, project_text=self.project_text)
        ds.clear_validation("proofreading", "proofreading/p1/01", data_dir=self.data_dir)
        self.assertEqual(ds.load_validations("proofreading", self.data_dir), {})

    def test_invalid_answer_is_not_saved(self):
        bad = {"topic": {"on_topic": True}, "issues": [{"type": "spelling", "quote": "missing", "explanation": "x", "suggestion": None}]}
        with self.assertRaisesRegex(ValueError, "verbatim"):
            ds.set_validation("proofreading", "proofreading/p1/01", status="validated", expected=bad,
                              data_dir=self.data_dir, project_text=self.project_text)
        self.assertFalse(ds.validations_path("proofreading", self.data_dir).exists())


class CheckTests(DatasetTestCase):
    def test_valid_records_pass(self):
        self.assertEqual(ds.check_all(self.data_dir, self.project_text), [])

    def test_quote_missing_from_draft(self):
        errors = ds.check_record("proofreading", proofreading_record(1, quote="Thsi"), self.project_text)
        self.assertTrue(any("verbatim" in error for error in errors))

    def test_evidence_matches_ignoring_whitespace_and_case(self):
        record = file_qa_record(evidence="FOLLOWS 100 users\nfor six months")
        self.assertEqual(ds.check_record("file_qa", record, self.project_text), [])

    def test_evidence_missing_from_paper(self):
        errors = ds.check_record("file_qa", file_qa_record(evidence="follows 200 users"), self.project_text)
        self.assertTrue(any("project text" in error for error in errors))

    def test_duplicate_ids(self):
        self.write("proofreading", [proofreading_record(1), proofreading_record(1)])
        self.assertTrue(any("duplicate" in problem for problem in ds.check_all(self.data_dir, self.project_text)))

    def test_settings_values_must_be_allowed(self):
        errors = ds.check_expected("tool_loop", {}, {
            "tool_calls": [{"name": "update_project_settings", "arguments": {"tone": "Angry"}}],
            "no_tool": False,
            "final_state": {},
        })
        self.assertTrue(any("tone" in error for error in errors))

    def test_no_tool_must_match_calls(self):
        errors = ds.check_expected("tool_loop", {}, {"tool_calls": [], "no_tool": False, "final_state": {}})
        self.assertTrue(errors)


class ValidatorRouteTests(DatasetTestCase):
    def setUp(self):
        super().setUp()
        self.client = create_app(self.data_dir, self.text_dir).test_client()

    def test_lists_datasets_with_counts(self):
        body = self.client.get("/api/datasets").get_json()
        proofreading = next(d for d in body if d["name"] == "proofreading")
        self.assertEqual(proofreading["total"], 3)
        self.assertEqual(proofreading["counts"]["unvalidated"], 3)

    def test_validate_then_read_back(self):
        edited = {"topic": {"on_topic": False}, "issues": []}
        response = self.client.put("/api/datasets/proofreading/examples/proofreading/p1/02",
                                   json={"status": "validated", "expected": edited, "notes": "no issues really"})
        self.assertEqual(response.status_code, 200)
        body = self.client.get("/api/datasets/proofreading/examples/proofreading/p1/02").get_json()
        self.assertEqual(body["validation_status"], "validated")
        self.assertEqual(body["expected"], edited)
        self.assertEqual(body["generated_expected"]["issues"][0]["quote"], "Ths")
        listed = self.client.get("/api/datasets/proofreading/examples?status=validated").get_json()
        self.assertEqual([item["id"] for item in listed], ["proofreading/p1/02"])

    def test_rejects_malformed_answer(self):
        response = self.client.put("/api/datasets/proofreading/examples/proofreading/p1/01",
                                   json={"status": "validated", "expected": {"issues": "nope"}})
        self.assertEqual(response.status_code, 400)

    def test_revert(self):
        self.client.put("/api/datasets/proofreading/examples/proofreading/p1/01", json={"status": "rejected"})
        body = self.client.delete("/api/datasets/proofreading/examples/proofreading/p1/01").get_json()
        self.assertEqual(body["validation_status"], "unvalidated")

    def test_unknown_dataset_and_example(self):
        self.assertEqual(self.client.get("/api/datasets/nope/examples").status_code, 404)
        self.assertEqual(self.client.get("/api/datasets/proofreading/examples/proofreading/p1/99").status_code, 404)

    def test_project_text(self):
        self.assertEqual(self.client.get("/api/projects/p1/text").get_json()["text"], PAPER)
        self.assertEqual(self.client.get("/api/projects/missing/text").status_code, 404)


if __name__ == "__main__":
    unittest.main()
