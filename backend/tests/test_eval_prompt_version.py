import json
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from backend.evals import dashboard, prompt_version, runner


class FingerprintTests(unittest.TestCase):
    def test_renders_every_component_from_the_real_templates(self):
        texts = prompt_version.prompt_texts()
        self.assertEqual(set(texts), set(prompt_version.COMPONENTS))
        self.assertIn("meticulous proofreader", texts["proofreading"])
        self.assertIn('"name": "read_file"', texts["chat"])
        self.assertIn('"name": "save_memory"', texts["chat"])

    def test_a_wording_change_changes_only_that_component(self):
        texts = {"proofreading": "a", "autofill": "b", "chat": "c"}
        before = prompt_version.fingerprint(texts)
        after = prompt_version.fingerprint({**texts, "autofill": "b!"})
        self.assertNotEqual(before["id"], after["id"])
        changed = [c for c in prompt_version.COMPONENTS if before["components"][c] != after["components"][c]]
        self.assertEqual(changed, ["autofill"])
        self.assertEqual(prompt_version.fingerprint(texts), before)


class ResumeGuardTests(unittest.TestCase):
    VERSION = {"id": "new", "components": {"proofreading": "p2", "autofill": "a1", "chat": "c1"}}

    def test_refuses_to_resume_when_a_used_prompt_changed(self):
        meta = {"prompt_version": {"id": "old", "components": {"proofreading": "p1", "autofill": "a1", "chat": "c1"}}}
        with self.assertRaises(SystemExit) as caught:
            runner.check_prompt_version(meta, self.VERSION, ["proofreading", "tool_loop"])
        self.assertIn("proofreading prompt changed", str(caught.exception))
        runner.check_prompt_version(meta, self.VERSION, ["autofill", "file_qa"])  # unaffected datasets resume

    def test_runs_from_before_versions_resume(self):
        runner.check_prompt_version({}, self.VERSION, ["proofreading"])


def overview(name, version, started, model="m", value=0.5, source="recorded"):
    return {"name": name, "model": model, "target": "local", "started_at": started, "examples": 4, "errors": 0,
            "headline": {"tool_loop": {"metric": "pass_rate", "value": value, "examples": 4, "errors": 0}},
            "prompt_version": {**version, "source": source} if version else None}


V1 = {"id": "v1", "components": {"proofreading": "p1", "autofill": "a1", "chat": "c1"}}
V2 = {"id": "v2", "components": {"proofreading": "p1", "autofill": "a1", "chat": "c2"}}


class HistoryTests(unittest.TestCase):
    def test_groups_by_version_in_order_with_what_changed(self):
        runs = [overview("b", V2, "2026-12-06T10:00"), overview("a", V1, "2026-12-05T10:00", source="inferred"),
                overview("c", V1, "2026-12-05T12:00"), overview("old", None, "2026-12-01T00:00")]
        result = dashboard.history(runs, {"v2": "shorter chat prompt"}, V2)
        self.assertEqual([v["id"] for v in result["versions"]], ["v1", "v2"])
        v1, v2 = result["versions"]
        self.assertEqual([r["name"] for r in v1["runs"]], ["c", "a"])
        self.assertFalse(v1["inferred"])  # one of its runs recorded the version
        self.assertEqual((v2["previous"], v2["changed"], v2["label"], v2["current"]), ("v1", ["chat"], "shorter chat prompt", True))
        self.assertEqual([r["name"] for r in result["unknown"]], ["old"])

    def test_diff_per_component(self):
        diffs = dashboard.prompt_diff({"proofreading": "same", "autofill": "x", "chat": "old line"},
                                      {"proofreading": "same", "autofill": "x", "chat": "new line"})
        self.assertEqual(diffs["proofreading"], "")
        self.assertIn("-old line", diffs["chat"])
        self.assertIn("+new line", diffs["chat"])
        self.assertEqual(dashboard.prompt_diff(None, {})["chat"], None)


class PromptVersionsTests(unittest.TestCase):
    def test_labels_and_inference_from_commit(self):
        with tempfile.TemporaryDirectory() as directory:
            versions = dashboard.PromptVersions(Path(directory))
            versions.set_label("v1", "  baseline ")
            self.assertEqual(versions.labels(), {"v1": "baseline"})
            versions.set_label("v1", "")
            self.assertEqual(versions.labels(), {})

            current = (V2, {"proofreading": "", "autofill": "", "chat": ""})
            with mock.patch.object(versions, "current", return_value=current), \
                 mock.patch.object(versions, "_unchanged", side_effect=lambda commit: commit == "same"):
                self.assertEqual(versions.version_of({"git_commit": "same"})["source"], "inferred")
                self.assertIsNone(versions.version_of({"git_commit": "edited"}))
                self.assertEqual(versions.version_of({"prompt_version": V1})["source"], "recorded")

    def test_texts_come_from_the_run_that_recorded_the_version(self):
        with tempfile.TemporaryDirectory() as directory:
            run_dir = Path(directory, "r")
            run_dir.mkdir()
            (run_dir / "meta.json").write_text(json.dumps({"prompt_version": V1}))
            (run_dir / "prompts.json").write_text(json.dumps({"chat": "hello"}))
            versions = dashboard.PromptVersions(Path(directory))
            with mock.patch.object(versions, "current", return_value=(V2, {"chat": "now"})):
                self.assertEqual(versions.texts_of("v1", [run_dir]), {"chat": "hello"})
                self.assertEqual(versions.texts_of("v2", [run_dir]), {"chat": "now"})
                self.assertIsNone(versions.texts_of("v9", [run_dir]))


if __name__ == "__main__":
    unittest.main()
