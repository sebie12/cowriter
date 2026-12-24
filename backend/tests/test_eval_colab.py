import json
import threading
import unittest
import unittest.mock
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

from backend.evals.colab import runtime, tunnel


class FakeOllama(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.0"
    seen: list[dict] = []

    def do_GET(self):
        FakeOllama.seen.append({"method": "GET", "path": self.path})
        if self.path == "/api/version":
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.end_headers()
            self.wfile.write(json.dumps({"version": runtime.OLLAMA_VERSION}).encode())
            return
        self.send_response(404)
        self.end_headers()

    def do_POST(self):
        body = self.rfile.read(int(self.headers.get("Content-Length") or 0))
        FakeOllama.seen.append({"method": "POST", "path": self.path, "body": json.loads(body)})
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.end_headers()
        self.wfile.write(b'{"done": true}')

    def log_message(self, *args):
        pass


class ColabCliTests(unittest.TestCase):
    def test_prefers_colab_on_path(self):
        with unittest.mock.patch("shutil.which", side_effect=lambda name: "/usr/local/bin/colab" if name == "colab" else None):
            self.assertEqual(runtime.colab_cli(), ["/usr/local/bin/colab"])

    def test_falls_back_to_uvx_when_colab_missing(self):
        with unittest.mock.patch("shutil.which", side_effect=lambda name: "/usr/bin/uvx" if name == "uvx" else None):
            self.assertEqual(runtime.colab_cli(), ["/usr/bin/uvx", "--from", "google-colab-cli", "colab"])


class ColabConfigTests(unittest.TestCase):
    def test_defaults_and_drive_cache_toggle(self):
        with unittest.mock.patch.dict("os.environ", {}, clear=True):
            cfg = runtime.colab_config({})
            self.assertEqual(cfg["session"], "cowriter-ollama")
            self.assertEqual(cfg["gpu"], "L4")
            self.assertFalse(cfg["high_mem"])
            self.assertFalse(cfg["drive_cache"])
            self.assertEqual(cfg["models_dir"], runtime.EPHEMERAL_MODELS_DIR)
            self.assertEqual(cfg["context"], "4096")

            cached = runtime.colab_config({"COWRITER_COLAB_DRIVE_CACHE": "1", "COWRITER_COLAB_GPU": "A100"})
            self.assertTrue(cached["drive_cache"])
            self.assertEqual(cached["gpu"], "A100")
            self.assertEqual(cached["models_dir"], runtime.DRIVE_MODELS_DIR)

    def test_shell_env_wins_over_env_file_and_models_dir_override(self):
        with unittest.mock.patch.dict(
            "os.environ",
            {"COWRITER_COLAB_GPU": "H100", "COWRITER_COLAB_MODELS_DIR": "/custom/models"},
            clear=True,
        ):
            cfg = runtime.colab_config({"COWRITER_COLAB_GPU": "T4", "COWRITER_COLAB_DRIVE_CACHE": "1"})
            self.assertEqual(cfg["gpu"], "H100")
            self.assertEqual(cfg["models_dir"], "/custom/models")


class ScriptBuilderTests(unittest.TestCase):
    def test_bootstrap_and_pull_scripts_are_valid_python(self):
        boot = runtime.bootstrap_script(models_dir="/content/drive/MyDrive/models", context="8192")
        compile(boot, "<bootstrap>", "exec")
        self.assertIn(runtime.OLLAMA_VERSION, boot)
        self.assertIn("/content/drive/MyDrive/models", boot)
        self.assertIn('"8192"', boot)

        pull = runtime.pull_script(["gemma4:12b", "qwen3.5:9b"])
        compile(pull, "<pull>", "exec")
        self.assertIn("gemma4:12b", pull)
        self.assertIn("qwen3.5:9b", pull)

    def test_parse_models_arg_splits_and_deduplicates(self):
        self.assertEqual(
            runtime.parse_models_arg(["gemma4:12b, qwen3.5:9b", "gemma4:12b", "  "]),
            ["gemma4:12b", "qwen3.5:9b"],
        )


class RuntimeCommandTests(unittest.TestCase):
    def test_start_provisions_session_mounts_drive_and_bootstraps(self):
        calls = []

        def fake_run(cmd, **kwargs):
            calls.append((cmd, kwargs))
            result = unittest.mock.MagicMock()
            result.returncode = 1 if cmd[1] == "status" else 0
            return result

        with unittest.mock.patch("subprocess.run", side_effect=fake_run):
            runtime.start_runtime(
                session="eval-box", gpu="A100", high_mem=True, drive_cache=True, cli=["colab"],
            )

        self.assertEqual(calls[0][0], ["colab", "status", "-s", "eval-box"])
        self.assertEqual(calls[1][0], ["colab", "new", "-s", "eval-box", "--gpu", "A100", "--high-mem"])
        self.assertEqual(calls[2][0], ["colab", "drivemount", "-s", "eval-box"])
        self.assertEqual(calls[3][0], ["colab", "exec", "-s", "eval-box", "--timeout", "0"])
        self.assertIn(runtime.DRIVE_MODELS_DIR, calls[3][1]["input"])

    def test_start_reuses_active_session_without_recreating(self):
        calls = []

        def fake_run(cmd, **kwargs):
            calls.append((cmd, kwargs))
            result = unittest.mock.MagicMock()
            result.returncode = 0
            return result

        with unittest.mock.patch("subprocess.run", side_effect=fake_run):
            runtime.start_runtime(session="eval-box", gpu="L4", drive_cache=False, cli=["colab"])

        self.assertEqual([cmd for cmd, _ in calls], [
            ["colab", "status", "-s", "eval-box"],
            ["colab", "exec", "-s", "eval-box", "--timeout", "0"],
        ])
        self.assertIn(runtime.EPHEMERAL_MODELS_DIR, calls[1][1]["input"])

    def test_pull_and_stop_invoke_expected_commands(self):
        calls = []

        def fake_run(cmd, **kwargs):
            calls.append((cmd, kwargs))
            return unittest.mock.MagicMock(returncode=0)

        with unittest.mock.patch("subprocess.run", side_effect=fake_run):
            runtime.pull_models(["gemma4:12b"], session="s1", cli=["colab"])
            runtime.stop_runtime(session="s1", cli=["colab"])

        self.assertEqual(calls[0][0], ["colab", "exec", "-s", "s1", "--timeout", "0"])
        self.assertIn("gemma4:12b", calls[0][1]["input"])
        self.assertEqual(calls[1][0], ["colab", "stop", "-s", "s1"])


class TunnelTests(unittest.TestCase):
    def test_builds_ssh_command_with_proxy_mode_and_port_forward(self):
        with unittest.mock.patch("shutil.which", return_value="/usr/bin/ssh"):
            cmd = tunnel.build_ssh_command(
                "cowriter-ollama",
                local_port=11436,
                remote_port=11434,
                ssh_key="~/.ssh/id_ed25519",
                cli=["/usr/bin/uvx", "--from", "google-colab-cli", "colab"],
            )
        expanded = str(Path("~/.ssh/id_ed25519").expanduser())
        self.assertEqual(cmd[0], "/usr/bin/ssh")
        self.assertIn("-L", cmd)
        self.assertIn("127.0.0.1:11436:127.0.0.1:11434", cmd)
        self.assertIn("root@colab", cmd)
        self.assertIn("-i", cmd)
        self.assertIn(expanded, cmd)
        proxy_opt = next(arg for arg in cmd if arg.startswith("ProxyCommand="))
        self.assertIn("/usr/bin/uvx --from google-colab-cli colab ssh --proxy-mode --force -s cowriter-ollama", proxy_opt)
        self.assertIn(f"-i {expanded}", proxy_opt)

    def test_wait_for_ollama_and_warm(self):
        FakeOllama.seen = []
        server = ThreadingHTTPServer(("127.0.0.1", 0), FakeOllama)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        port = server.server_address[1]

        proc = unittest.mock.MagicMock()
        proc.poll.return_value = None
        version = tunnel.wait_for_ollama(port, proc, timeout=5.0)
        self.assertEqual(version, runtime.OLLAMA_VERSION)

        tunnel.warm(port, "gemma4:12b", timeout=5.0)
        self.assertEqual(FakeOllama.seen[-1]["path"], "/api/generate")
        self.assertEqual(FakeOllama.seen[-1]["body"], {"model": "gemma4:12b", "keep_alive": "30m"})

    def test_wait_for_ollama_fails_fast_when_ssh_exits(self):
        proc = unittest.mock.MagicMock()
        proc.poll.return_value = 255
        with self.assertRaises(RuntimeError) as caught:
            tunnel.wait_for_ollama(11436, proc, timeout=2.0)
        self.assertIn("exited with code 255", str(caught.exception))


if __name__ == "__main__":
    unittest.main()
