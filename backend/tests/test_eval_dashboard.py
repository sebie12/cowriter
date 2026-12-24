import csv
import io
import unittest.mock
import urllib.error
import json
import tempfile
import unittest
from pathlib import Path

from backend.evals import dashboard


def result(example_id, dataset, passed, language="en"):
    score = {"tool_loop": {"passed": passed, "no_tool_expected": False, "no_tool_ok": True, "missing_calls": [] if passed else ["read_file"],
                           "unexpected_calls": [], "state_errors": [], "failed_calls": 0, "calls_made": 1, "model_error": None},
             "autofill": {"passed": passed, "fields": {"tone": passed}, "fields_correct": int(passed), "fields_scored": 1,
                          "title_present": True, "title_similarity": 0.5}}[dataset]
    return {"id": example_id, "dataset": dataset, "language": language, "validation_status": "unvalidated",
            "error": None, "seconds": 2.0, "score": score,
            "usage": {"calls": 1, "prompt_tokens": 100, "completion_tokens": 20, "llm_seconds": 2.0, "output_tokens_per_second": 10.0}}


class FakeQueue:
    def __init__(self):
        self.jobs = []

    def add(self, job):
        self.jobs.append(job)
        return job

    def get(self, job_id):
        return next((j for j in self.jobs if j.id == job_id), None)

    def active_runs(self):
        return set()


class FakeBackends:
    def modal_url(self):
        return None

    def modal_token_set(self):
        return False

    def local_models(self):
        return ["qwen3.5:4b"]

    def modal_models(self, refresh=False):
        return []

    def proxy_running(self):
        return False

    def colab_config(self):
        return {"session": "cowriter-ollama", "gpu": "L4", "drive_cache": False}

    def colab_tunnel_running(self):
        return False

    def colab_models(self):
        return ["gemma4:12b"]


class DashboardTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.runs = Path(directory.name)
        for name, model, url, results in (
            ("a-local", "qwen3.5:4b", "http://127.0.0.1:11434", [result("tool_loop/x/01", "tool_loop", True), result("autofill/x/01", "autofill", False)]),
            ("bench/gemma", "gemma4:31b", "http://127.0.0.1:11435", [result("tool_loop/x/01", "tool_loop", False)]),
            ("c-colab", "gemma4:12b", "http://127.0.0.1:11436", [result("tool_loop/x/01", "tool_loop", True)]),
        ):
            run_dir = self.runs / name
            run_dir.mkdir(parents=True)
            (run_dir / "meta.json").write_text(json.dumps({"model": model, "provider": "ollama", "ollama_url": url,
                                                           "started_at": "2026-12-05T10:00:00+00:00"}))
            (run_dir / "results.jsonl").write_text("".join(json.dumps(r) + "\n" for r in results))
        self.queue = FakeQueue()
        self.client = dashboard.create_app(self.runs, queue=self.queue, backends=FakeBackends()).test_client()

    def test_lists_runs_including_bench_folders_with_headlines(self):
        runs = {run["name"]: run for run in self.client.get("/api/runs").get_json()}
        self.assertEqual(set(runs), {"a-local", "bench/gemma", "c-colab"})
        self.assertEqual((runs["a-local"]["target"], runs["bench/gemma"]["target"], runs["c-colab"]["target"]),
                         ("local", "modal", "colab"))
        self.assertEqual(runs["a-local"]["headline"]["tool_loop"]["value"], 1.0)
        self.assertEqual(runs["a-local"]["headline"]["autofill"]["value"], 0.0)
        self.assertEqual((runs["a-local"]["examples"], runs["a-local"]["passed"]), (2, 1))

    def test_run_results_and_exports(self):
        body = self.client.get("/api/runs/a-local/results").get_json()
        self.assertEqual([row["result"] for row in body["rows"]], ["pass", "fail"])
        self.assertEqual(body["rows"][1]["detail"], "wrong: tone")

        response = self.client.get("/api/runs/a-local/export?format=csv")
        self.assertIn("attachment", response.headers["Content-Disposition"])
        rows = list(csv.DictReader(io.StringIO(response.get_data(as_text=True))))
        self.assertEqual(rows[0]["id"], "tool_loop/x/01")

        exported = json.loads(self.client.get("/api/runs/a-local/export?format=json").get_data(as_text=True))
        self.assertEqual(len(exported["results"]), 2)

        comparison = self.client.get("/api/export?format=csv&runs=a-local,bench/gemma").get_data(as_text=True)
        table = list(csv.DictReader(io.StringIO(comparison)))
        all_rows = {(r["model"], r["dataset"]) for r in table if r["group"] == "all"}
        self.assertEqual(all_rows, {("qwen3.5:4b", "tool_loop"), ("qwen3.5:4b", "autofill"), ("gemma4:31b", "tool_loop")})
        self.assertIn("field_accuracy.tone", table[0].keys())

    def test_unknown_or_escaping_run_names_404(self):
        self.assertEqual(self.client.get("/api/runs/nope/results").status_code, 404)
        self.assertEqual(self.client.get("/api/runs/..%2F..%2Fetc/results").status_code, 404)

    def test_run_request_queues_one_job_per_model_with_runner_options(self):
        response = self.client.post("/api/jobs", json={
            "kind": "run", "target": "modal", "models": ["gemma4:12b", "granite4.2:8b"],
            "datasets": ["autofill"], "language": "pt", "limit": 3, "validated_only": True,
        })
        self.assertEqual(response.status_code, 201)
        self.assertEqual([job.label for job in self.queue.jobs], ["gemma4:12b on modal", "granite4.2:8b on modal"])
        self.assertEqual(len(self.queue.jobs[0].steps), 3)  # ensure model, warm, run
        self.assertTrue(self.queue.jobs[0].run_dir.name.endswith("gemma4-12b-modal"))

    def test_colab_status_models_and_jobs(self):
        with unittest.mock.patch.object(dashboard, "reachable", return_value=False):
            status = self.client.get("/api/status").get_json()
        self.assertEqual(status["colab"]["session"], "cowriter-ollama")
        self.assertEqual(status["colab"]["gpu"], "L4")
        self.assertFalse(status["colab"]["tunnel"])
        self.assertEqual(status["colab"]["tunnel_url"], dashboard.COLAB_URL)

        models = self.client.get("/api/models?target=colab").get_json()
        self.assertEqual(models, {"installed": ["gemma4:12b"]})

        run_resp = self.client.post("/api/jobs", json={"kind": "run", "target": "colab", "models": ["gemma4:12b"]})
        self.assertEqual(run_resp.status_code, 201)
        self.assertEqual(self.queue.jobs[-1].label, "gemma4:12b on colab")
        self.assertEqual(len(self.queue.jobs[-1].steps), 3)  # ensure model, warm_colab, run
        self.assertTrue(self.queue.jobs[-1].run_dir.name.endswith("gemma4-12b-colab"))

        start_resp = self.client.post("/api/jobs", json={"kind": "start_colab"})
        self.assertEqual(start_resp.status_code, 201)
        self.assertEqual(self.queue.jobs[-1].target, "colab")

        pull_resp = self.client.post("/api/jobs", json={"kind": "pull", "target": "colab", "models": ["qwen3.5:9b"]})
        self.assertEqual(pull_resp.status_code, 201)
        self.assertEqual(self.queue.jobs[-1].target, "colab")
        self.assertEqual(self.queue.jobs[-1].label, "Pull to Colab: qwen3.5:9b")

        modal_pull = self.client.post("/api/jobs", json={"kind": "pull", "models": ["gemma4:31b"]})
        self.assertEqual(modal_pull.status_code, 201)
        self.assertEqual(self.queue.jobs[-1].target, "modal")

        stop_resp = self.client.post("/api/jobs", json={"kind": "stop_colab"})
        self.assertEqual(stop_resp.status_code, 201)
        self.assertEqual(self.queue.jobs[-1].target, "colab")

    def test_invalid_run_requests_return_json_errors(self):
        for body in ({"kind": "run", "target": "local", "models": []}, {"kind": "run", "target": "mars", "models": ["m"]}, {"kind": "x"}):
            response = self.client.post("/api/jobs", json=body)
            self.assertEqual(response.status_code, 400)
            self.assertIn("error", response.get_json())


class TokenCheckTests(unittest.TestCase):
    def check(self, error):
        backends = dashboard.Backends()
        job = dashboard.Job("run", "modal", "x", [])
        with unittest.mock.patch.object(dashboard, "http_json", side_effect=error):
            backends.check_token(job)

    def test_rejected_token_gives_a_clear_error(self):
        error = urllib.error.HTTPError("u", 401, "Unauthorized", {}, io.BytesIO(b"modal-http: invalid credentials"))
        with self.assertRaises(RuntimeError) as caught:
            self.check(error)
        self.assertIn("rejected COWRITER_MODAL_TOKEN", str(caught.exception))

    def test_a_timeout_means_the_container_is_starting(self):
        self.check(urllib.error.URLError(TimeoutError("timed out")))
        self.check(TimeoutError("timed out"))

    def test_proxy_running_checks_the_local_port_only(self):
        import socket
        with socket.socket() as server:
            server.bind(("127.0.0.1", 0))
            server.listen()
            with unittest.mock.patch.object(dashboard, "PROXY_PORT", server.getsockname()[1]):
                self.assertTrue(dashboard.Backends().proxy_running())
            with unittest.mock.patch.object(dashboard, "COLAB_PORT", server.getsockname()[1]):
                self.assertTrue(dashboard.Backends().colab_tunnel_running())


class HelperTests(unittest.TestCase):
    def test_job_progress_from_runner_lines(self):
        job = dashboard.Job("run", "local", "x", [])
        job.write("[3/40] tool_loop/x/01   pass (2.0s)")
        self.assertEqual(job.progress, (3, 40))

    def test_save_env_value_replaces_or_appends(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory, ".env")
            path.write_text("# c\nMODAL_OLLAMA_URL=\nOTHER=1\n")
            dashboard.save_env_value("MODAL_OLLAMA_URL", "https://x.modal.run", path)
            dashboard.save_env_value("NEW", "2", path)
            self.assertEqual(path.read_text(), "# c\nMODAL_OLLAMA_URL=https://x.modal.run\nOTHER=1\nNEW=2\n")

    def test_model_key_treats_latest_as_default(self):
        self.assertEqual(dashboard.model_key("gemma4"), dashboard.model_key("gemma4:latest"))


if __name__ == "__main__":
    unittest.main()
