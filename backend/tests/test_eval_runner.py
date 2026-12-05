import json
import sqlite3
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from backend.evals import runner
from backend.evals.scoring import score_autofill, score_file_qa, score_proofreading, score_tool_loop


DRAFT = "Ths draft has an error. The sky is green."


def proof_example(issues, on_topic=True):
    return {
        "dataset": "proofreading",
        "input": {"draft": DRAFT, "essay_project": "p"},
        "expected": {"topic": {"on_topic": on_topic}, "issues": issues},
    }


def located(issue_type, quote):
    start = DRAFT.index(quote)
    return {"type": issue_type, "start": start, "end": start + len(quote), "quote": quote}


class ProofreadingScoreTests(unittest.TestCase):
    def test_overlapping_spans_match_and_type_is_scored_separately(self):
        example = proof_example([
            {"type": "spelling", "quote": "Ths", "explanation": "", "suggestion": "This"},
            {"type": "claim", "quote": "The sky is green.", "explanation": "", "suggestion": None},
        ])
        output = {"issues": [located("spelling", "Ths draft"), located("style", "sky is green")], "topic": {"on_topic": True}}
        score = score_proofreading(example, output)
        self.assertEqual((score["true_positives"], score["false_positives"], score["false_negatives"]), (2, 0, 0))
        self.assertEqual(score["type_correct"], 1)
        self.assertTrue(score["passed"])

    def test_false_positive_on_clean_draft_and_wrong_topic(self):
        score = score_proofreading(proof_example([], on_topic=False),
                                   {"issues": [located("style", "an error")], "topic": {"on_topic": True}})
        self.assertEqual(score["false_positives"], 1)
        self.assertTrue(score["clean_draft"])
        self.assertFalse(score["topic_correct"])
        self.assertFalse(score["passed"])

    def test_missed_issue(self):
        example = proof_example([{"type": "spelling", "quote": "Ths", "explanation": "", "suggestion": None}])
        score = score_proofreading(example, {"issues": [], "topic": None})
        self.assertEqual(score["false_negatives"], 1)
        self.assertEqual(score["by_type"], {"spelling": {"expected": 1, "found": 0}})


class AutofillScoreTests(unittest.TestCase):
    EXAMPLE = {"expected": {
        "title": "Human Mobility Patterns", "tone": "Academic", "writing_style": "Formal",
        "academic_level": "Graduate", "language": None, "essay_type": "Analytical",
        "acceptable": {"essay_type": ["Expository"]},
    }}

    def test_acceptable_values_count_and_null_fields_are_skipped(self):
        output = {"title": "Patterns of Human Mobility", "tone": "Academic", "writing_style": "Formal",
                  "academic_level": "Graduate", "language": "English", "essay_type": "Expository"}
        score = score_autofill(self.EXAMPLE, output)
        self.assertTrue(score["passed"])
        self.assertNotIn("language", score["fields"])
        self.assertGreater(score["title_similarity"], 0.5)

    def test_wrong_field_fails(self):
        output = {"title": "X", "tone": "Persuasive", "writing_style": "Formal",
                  "academic_level": "Graduate", "language": None, "essay_type": "Analytical"}
        score = score_autofill(self.EXAMPLE, output)
        self.assertFalse(score["fields"]["tone"])
        self.assertFalse(score["passed"])


def tool_example(calls, no_tool=False, final_state=None, memories=()):
    return {"input": {"memories": list(memories)},
            "expected": {"tool_calls": calls, "no_tool": no_tool, "final_state": final_state or {}}}


class ToolLoopScoreTests(unittest.TestCase):
    def test_required_call_with_argument_subset_and_optional_skipped(self):
        example = tool_example([
            {"name": "list_files", "arguments": {}, "optional": True},
            {"name": "read_file", "arguments": {"path": "main.tex"}},
        ])
        output = {"tool_calls": [{"name": "read_file", "arguments": {"path": "./main.tex", "offset": 0}},
                                 {"name": "read_file", "arguments": {"path": "main.tex", "offset": 900}}]}
        score = score_tool_loop(example, output)
        self.assertTrue(score["passed"], score)

    def test_no_tool_case_fails_when_a_tool_is_called(self):
        score = score_tool_loop(tool_example([], no_tool=True), {"tool_calls": [{"name": "list_files", "arguments": {}}]})
        self.assertFalse(score["no_tool_ok"])
        self.assertFalse(score["passed"])

    def test_unrelated_tool_and_missing_call(self):
        example = tool_example([{"name": "update_project_settings", "arguments": {"tone": "Academic"}}])
        score = score_tool_loop(example, {"tool_calls": [{"name": "save_memory", "arguments": {"topic": "x"}}]})
        self.assertEqual(score["missing_calls"], ["update_project_settings"])
        self.assertEqual(score["unexpected_calls"], ["save_memory"])

    def test_running_out_of_tool_rounds_fails(self):
        example = tool_example([{"name": "read_file", "arguments": {"path": "a"}}])
        output = {"tool_calls": [{"name": "read_file", "arguments": {"path": "a"}}], "error": "Maximum tool-call rounds exceeded."}
        self.assertFalse(score_tool_loop(example, output)["passed"])

    def test_final_state_settings_and_memory_update_not_duplicate(self):
        example = tool_example(
            [{"name": "save_memory", "arguments": {"topic": "essay file"}}],
            final_state={"settings": {"tone": "Academic"},
                         "memories": [{"topic": "Essay file", "content": "cks4.tex"}]},
            memories=[{"topic": "essay file", "content": "main.tex"}],
        )
        good = {"tool_calls": [{"name": "save_memory", "arguments": {"topic": "Essay File", "content": "cks4.tex"}}],
                "final_state": {"settings": {"tone": "Academic"}, "memories": [{"topic": "essay file", "content": "cks4.tex"}]}}
        self.assertTrue(score_tool_loop(example, good)["passed"])
        duplicated = {**good, "final_state": {"settings": {"tone": "Academic"}, "memories": [{"topic": "a"}, {"topic": "b"}]}}
        self.assertEqual(score_tool_loop(example, duplicated)["state_errors"], ["2 memories, expected 1"])


class FileQaScoreTests(unittest.TestCase):
    EXAMPLE = {"expected": {"answer": "It rose by 19%.", "evidence": [], "answerable": True}}

    def test_unjudged_has_no_pass(self):
        score = score_file_qa(self.EXAMPLE, {"answer": "An increase of 19%", "tool_calls": []})
        self.assertIsNone(score["passed"])
        self.assertEqual(score["numbers_found"], 1)

    def test_judge_verdict_decides(self):
        score = score_file_qa(self.EXAMPLE, {"answer": "19%"}, {"verdict": "correct", "reason": "ok"})
        self.assertTrue(score["passed"])


class ChatStreamTests(unittest.TestCase):
    def test_collects_answer_segments_and_final_tool_states(self):
        record = {"id": 7, "tool_name": "read_file", "input_data": {"path": "a.tex"}}
        lines = [
            {"type": "tool_call", "tool_call": {**record, "status": "pending"}},
            {"type": "tool_call", "tool_call": {**record, "status": "completed"}},
            {"type": "assistant_start", "id": "a"},
            {"type": "assistant_delta", "id": "a", "content": "Hello "},
            {"type": "assistant_delta", "id": "a", "content": "there"},
            {"type": "assistant_end", "id": "a"},
            {"type": "done"},
        ]
        parsed = runner.parse_chat_stream("\n".join(json.dumps(line) for line in lines))
        self.assertEqual(parsed["answer"], "Hello there")
        self.assertEqual(parsed["tool_calls"], [{"name": "read_file", "arguments": {"path": "a.tex"}, "status": "completed", "error": None}])
        self.assertIsNone(parsed["error"])

    def test_reports_stream_errors(self):
        parsed = runner.parse_chat_stream(json.dumps({"type": "error", "error": "Maximum tool-call rounds exceeded."}))
        self.assertEqual(parsed["error"], "Maximum tool-call rounds exceeded.")


class UsageSummaryTests(unittest.TestCase):
    def test_uses_server_timings_for_input_and_output_speed(self):
        from backend.llm.usage import Usage
        calls = [
            Usage(provider="ollama", model="m", kind="complete", seconds=3.0, prompt_tokens=1000, completion_tokens=100,
                  prompt_seconds=0.5, generation_seconds=2.0, load_seconds=1.0),
            Usage(provider="ollama", model="m", kind="stream", seconds=2.0, first_token_seconds=0.4, prompt_tokens=500,
                  completion_tokens=50, prompt_seconds=0.5, generation_seconds=1.0, load_seconds=0.0),
        ]
        usage = runner.summarize_usage(calls)
        self.assertEqual((usage["prompt_tokens"], usage["completion_tokens"]), (1500, 150))
        self.assertEqual(usage["input_seconds"], 1.0)
        self.assertEqual(usage["input_tokens_per_second"], 1500.0)
        self.assertEqual(usage["output_tokens_per_second"], 50.0)
        self.assertEqual(usage["first_token_seconds"], 0.4)
        self.assertFalse(usage["output_speed_estimated"])

    def test_without_server_timings_output_speed_is_estimated_and_input_time_unknown(self):
        from backend.llm.usage import Usage
        usage = runner.summarize_usage([Usage(provider="openai", model="m", kind="complete", seconds=2.0,
                                              prompt_tokens=300, completion_tokens=40)])
        self.assertIsNone(usage["input_seconds"])
        self.assertEqual(usage["output_tokens_per_second"], 20.0)
        self.assertTrue(usage["output_speed_estimated"])
        self.assertIsNone(runner.summarize_usage([]))


class StorageAndReportTests(unittest.TestCase):
    def test_retried_example_replaces_its_error(self):
        with tempfile.TemporaryDirectory() as directory:
            run_dir = Path(directory)
            (run_dir / "results.jsonl").write_text(
                json.dumps({"id": "a", "error": "boom"}) + "\n" + json.dumps({"id": "a", "error": None}) + "\n",
                encoding="utf-8",
            )
            self.assertEqual(runner.load_results(run_dir), [{"id": "a", "error": None}])

    def test_database_copy_drops_projects_but_keeps_connections(self):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory, "app.db")
            with sqlite3.connect(source) as connection:
                connection.execute("CREATE TABLE projects (id INTEGER)")
                connection.execute("CREATE TABLE provider_connections (id INTEGER)")
                connection.execute("INSERT INTO projects VALUES (1)")
                connection.execute("INSERT INTO provider_connections VALUES (1)")
            with mock.patch.object(runner, "source_database", return_value=source):
                copy = runner.prepare_database(Path(directory, "run"))
            with sqlite3.connect(copy) as connection:
                self.assertEqual(connection.execute("SELECT COUNT(*) FROM projects").fetchone(), (0,))
                self.assertEqual(connection.execute("SELECT COUNT(*) FROM provider_connections").fetchone(), (1,))
            with sqlite3.connect(source) as connection:
                self.assertEqual(connection.execute("SELECT COUNT(*) FROM projects").fetchone(), (1,))

    def test_summary_splits_by_language_and_status(self):
        def result(language, status, passed):
            return {"id": f"{language}{status}{passed}", "dataset": "tool_loop", "language": language,
                    "validation_status": status, "error": None, "seconds": 1.0,
                    "score": {"passed": passed, "no_tool_expected": False, "no_tool_ok": True,
                              "missing_calls": [] if passed else ["read_file"], "unexpected_calls": [],
                              "state_errors": [], "failed_calls": 0, "calls_made": 1}}
        results = [result("en", "validated", True), result("pt", "unvalidated", False)]
        summary = runner.summarize(results + [{**result("en", "unvalidated", True), "id": "err", "score": None, "error": "x"}])
        self.assertEqual(summary["tool_loop"]["all"]["pass_rate"], 0.5)
        self.assertEqual(summary["tool_loop"]["all"]["errors"], 1)
        self.assertEqual(summary["tool_loop"]["lang=pt"]["pass_rate"], 0.0)
        self.assertEqual(summary["tool_loop"]["status=validated"]["pass_rate"], 1.0)
        self.assertIn("required_calls_made", runner.format_report([("run", summary)]))


if __name__ == "__main__":
    unittest.main()
