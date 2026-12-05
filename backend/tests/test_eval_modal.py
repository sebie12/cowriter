import argparse
import json
import threading
import unittest
import unittest.mock
import urllib.error
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

from backend.evals import runner
from backend.evals.modal.proxy import Upstream, load_env, make_handler, setting


class FakeModal(BaseHTTPRequestHandler):
    """Answers like Ollama behind Modal's proxy auth: 401 without the token headers."""
    protocol_version = "HTTP/1.0"
    seen: list[dict] = []

    def do_POST(self):
        body = self.rfile.read(int(self.headers.get("Content-Length") or 0))
        FakeModal.seen.append({"path": self.path, "headers": dict(self.headers), "body": body})
        if self.headers.get("Modal-Key") != "k" or self.headers.get("Modal-Secret") != "s":
            self.send_response(401)
            self.end_headers()
            return
        self.send_response(200)
        self.send_header("Content-Type", "application/x-ndjson")
        self.end_headers()
        for word in ("Hi", " there"):
            self.wfile.write(json.dumps({"message": {"content": word}}).encode() + b"\n")
            self.wfile.flush()

    def log_message(self, *args):
        pass


def serve(handler) -> ThreadingHTTPServer:
    server = ThreadingHTTPServer(("127.0.0.1", 0), handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server


class ProxyTests(unittest.TestCase):
    def setUp(self):
        FakeModal.seen = []
        self.modal = serve(FakeModal)
        self.addCleanup(self.modal.server_close)
        self.addCleanup(self.modal.shutdown)

    def proxy(self, key="k"):
        upstream = Upstream(f"http://127.0.0.1:{self.modal.server_address[1]}", key, "s")
        proxy = serve(make_handler(upstream))
        self.addCleanup(proxy.server_close)
        self.addCleanup(proxy.shutdown)
        return f"http://127.0.0.1:{proxy.server_address[1]}"

    def test_adds_the_token_and_streams_the_body_back(self):
        request = urllib.request.Request(self.proxy() + "/api/chat", data=b'{"model": "m"}',
                                         headers={"Content-Type": "application/json"})
        with urllib.request.urlopen(request, timeout=5) as response:
            lines = [json.loads(line) for line in response.read().splitlines()]
        self.assertEqual([line["message"]["content"] for line in lines], ["Hi", " there"])
        [seen] = FakeModal.seen
        self.assertEqual((seen["path"], seen["body"]), ("/api/chat", b'{"model": "m"}'))
        self.assertEqual(seen["headers"]["Content-Type"], "application/json")

    def test_passes_upstream_errors_through(self):
        request = urllib.request.Request(self.proxy(key="wrong") + "/api/chat", data=b"{}")
        with self.assertRaises(urllib.error.HTTPError) as caught:
            urllib.request.urlopen(request, timeout=5)
        self.assertEqual(caught.exception.code, 401)


class TokenReloadTests(unittest.TestCase):
    def test_reloads_the_token_from_env_only_when_asked(self):
        env = {"MODAL_PROXY_KEY": "wk-new", "MODAL_PROXY_SECRET": "ws-new"}
        with unittest.mock.patch("backend.evals.modal.proxy.load_env", return_value=env), \
             unittest.mock.patch.dict("os.environ", {}, clear=True):
            fixed = Upstream("https://x.modal.run", "wk-old", "ws-old")
            fixed.refresh()
            self.assertEqual(fixed.headers["Modal-Key"], "wk-old")
            live = Upstream("https://x.modal.run", "wk-old", "ws-old", reload_env=True)
            live.refresh()
            self.assertEqual(live.headers, {"Modal-Key": "wk-new", "Modal-Secret": "ws-new"})


class EnvFileTests(unittest.TestCase):
    def test_reads_values_skipping_comments_and_quotes(self):
        import tempfile
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory, ".env")
            path.write_text('# token\nMODAL_PROXY_KEY="wk-1"\nexport MODAL_PROXY_SECRET=ws-2\nMODAL_OLLAMA_URL=\n\n', encoding="utf-8")
            values = load_env(path)
        self.assertEqual(values, {"MODAL_PROXY_KEY": "wk-1", "MODAL_PROXY_SECRET": "ws-2", "MODAL_OLLAMA_URL": ""})
        self.assertIsNone(setting("MODAL_OLLAMA_URL", values))
        self.assertEqual(load_env(Path("/nonexistent/.env")), {})

    def test_shell_environment_wins(self):
        with unittest.mock.patch.dict("os.environ", {"MODAL_PROXY_KEY": "from-shell"}):
            self.assertEqual(setting("MODAL_PROXY_KEY", {"MODAL_PROXY_KEY": "from-file"}), "from-shell")


class BenchArgsTests(unittest.TestCase):
    def test_forwards_every_run_option_per_model(self):
        args = argparse.Namespace(
            connection=None, ollama_url="http://127.0.0.1:11435", dataset=["autofill"], id=None,
            language="pt", limit=5, judge_connection=1, judge_model="qwen3.5:4b", validated_only=True,
        )
        argv = runner.bench_run_args(args, "gemma4:31b", Path("/runs/b/gemma4-31b"))
        self.assertEqual(argv, [
            "run", "--model", "gemma4:31b", "--run-dir", "/runs/b/gemma4-31b",
            "--ollama-url", "http://127.0.0.1:11435", "--dataset", "autofill",
            "--language", "pt", "--limit", "5", "--judge-connection", "1", "--judge-model", "qwen3.5:4b",
            "--validated-only",
        ])

    def test_parser_needs_exactly_one_target(self):
        parser = runner.build_parser()
        with self.assertRaises(SystemExit), unittest.mock.patch("sys.stderr"):
            parser.parse_args(["run", "--model", "m"])
        args = parser.parse_args(["bench", "--ollama-url", "http://127.0.0.1:11435", "--model", "a", "--model", "b"])
        self.assertEqual(args.model, ["a", "b"])


if __name__ == "__main__":
    unittest.main()
