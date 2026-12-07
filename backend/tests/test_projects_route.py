import unittest
from datetime import datetime

from flask import Flask

from backend.blueprints.projects import projects_bp
from backend.database import Conversation, Message, Project, db


class ProjectRouteTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.app = Flask(__name__)
        cls.app.config.update(
            SQLALCHEMY_DATABASE_URI="sqlite:///:memory:",
            SQLALCHEMY_TRACK_MODIFICATIONS=False,
            TESTING=True,
        )
        db.init_app(cls.app)
        cls.app.register_blueprint(projects_bp)

    @classmethod
    def tearDownClass(cls):
        with cls.app.app_context():
            db.session.remove()
            db.drop_all()

    def setUp(self):
        with self.app.app_context():
            db.drop_all()
            db.create_all()

    def test_creates_project_conversations_and_messages_atomically(self):
        response = self.app.test_client().post(
            "/api/projects",
            json={
                "name": "  Research project  ",
                "description": {
                    "tone": "Academic",
                    "writing_style": "Formal",
                    "academic_level": "Graduate",
                    "language": "English",
                    "essay_type": "Argumentative",
                    "additional_instructions": "  cite recent sources  ",
                },
                "path": "  /tmp/research-project  ",
                "conversations": [
                    {
                        "messages": [
                            {"role": "user", "content": "  Start here  "},
                            {"role": "assistant", "content": "A response"},
                        ]
                    },
                    {"messages": []},
                ],
            },
        )

        self.assertEqual(response.status_code, 201)
        payload = response.get_json()
        self.assertEqual(response.headers["Location"], f"/api/projects/{payload['id']}")
        self.assertEqual(payload["name"], "Research project")
        self.assertEqual(
            payload["description"],
            "Use an academic tone.\n"
            "Use a formal writing style.\n"
            "Write in English.\n"
            "Write for a graduate academic level.\n"
            "Write an argumentative essay.\n"
            "Also: cite recent sources",
        )
        self.assertEqual(payload["settings"], {
            "tone": "Academic",
            "writing_style": "Formal",
            "academic_level": "Graduate",
            "language": "English",
            "essay_type": "Argumentative",
            "additional_instructions": "cite recent sources",
        })
        self.assertEqual(payload["path"], "/tmp/research-project")
        self.assertEqual(len(payload["conversations"]), 2)
        self.assertEqual(
            payload["conversations"][0]["messages"][0]["content"],
            "Start here",
        )

        with self.app.app_context():
            self.assertEqual(Project.query.count(), 1)
            self.assertEqual(Conversation.query.count(), 2)
            self.assertEqual(Message.query.count(), 2)

    def test_get_projects_uses_nested_model_serializers(self):
        client = self.app.test_client()
        created = client.post(
            "/api/projects",
            json={
                "name": "Serialized project",
                "path": "/tmp/serialized-project",
            },
        ).get_json()

        response = client.get("/api/projects/")

        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.get_json(), [created])

    def test_rejects_invalid_nested_message_without_writing_records(self):
        response = self.app.test_client().post(
            "/api/projects",
            json={
                "name": "Invalid project",
                "path": "/tmp/invalid-project",
                "conversations": [
                    {"messages": [{"role": "invalid", "content": "Message"}]}
                ],
            },
        )

        self.assertEqual(response.status_code, 400)
        self.assertEqual(
            response.get_json(),
            {"error": "message.role must be system, user, or assistant."},
        )
        with self.app.app_context():
            self.assertEqual(Project.query.count(), 0)

    def test_rejects_duplicate_project_name(self):
        client = self.app.test_client()
        payload = {
            "name": "Unique project",
            "path": "/tmp/unique-project",
        }
        self.assertEqual(client.post("/api/projects", json=payload).status_code, 201)

        response = client.post(
            "/api/projects",
            json={**payload, "path": "/tmp/another-project"},
        )

        self.assertEqual(response.status_code, 409)
        self.assertEqual(
            response.get_json(),
            {"error": "A project with this name or path already exists."},
        )
        with self.app.app_context():
            self.assertEqual(Project.query.count(), 1)

    def test_open_updates_project_opened_at(self):
        with self.app.app_context():
            project = Project(
                name="Opened project",
                opened_at=datetime(2000, 1, 1),
            )
            db.session.add(project)
            db.session.commit()
            project_id = project.id

        response = self.app.test_client().post(f"/api/projects/{project_id}/open")

        self.assertEqual(response.status_code, 200)
        self.assertGreater(
            datetime.fromisoformat(response.get_json()["opened_at"]),
            datetime(2000, 1, 1),
        )

    def test_open_rejects_unknown_project(self):
        response = self.app.test_client().post("/api/projects/999/open")

        self.assertEqual(response.status_code, 404)
        self.assertEqual(response.get_json(), {"error": "Project not found."})

    def make_project(self):
        with self.app.app_context():
            db.session.add(Project(name="Taken"))
            project = Project(name="Thesis")
            db.session.add(project)
            db.session.commit()
            return project.id

    def test_update_changes_name_settings_and_prompt_overrides(self):
        from backend.prompts.System import CHAT_PROMPT_DEFAULTS

        project_id = self.make_project()
        response = self.app.test_client().put(f"/api/projects/{project_id}", json={
            "name": " New title ",
            "description": {
                "tone": "Persuasive",
                "writing_style": "Clear",
                "academic_level": "Undergraduate",
                "language": "Portuguese",
                "essay_type": "Expository",
                "additional_instructions": "APA",
            },
            "prompt_overrides": {
                "assistant": "  Be brief.  ",
                "rules": CHAT_PROMPT_DEFAULTS["rules"],
                "settings": "   ",
            },
        })

        self.assertEqual(response.status_code, 200)
        body = response.get_json()
        self.assertEqual(body["name"], "New title")
        self.assertEqual(body["settings"]["tone"], "Persuasive")
        self.assertIn("Write in Portuguese.", body["description"])
        # Blank and unchanged sections fall back to the default.
        self.assertEqual(body["prompt_overrides"], {"assistant": "Be brief."})

        cleared = self.app.test_client().put(
            f"/api/projects/{project_id}", json={"prompt_overrides": None}
        )
        self.assertEqual(cleared.get_json()["prompt_overrides"], {})
        self.assertEqual(cleared.get_json()["name"], "New title")

    def test_update_rejects_bad_values_without_changing_anything(self):
        project_id = self.make_project()
        client = self.app.test_client()

        for payload, status in (
            ({"name": "Ok", "prompt_overrides": {"unknown": "x"}}, 400),
            ({"name": "Ok", "prompt_overrides": {"assistant": "x" * 8001}}, 400),
            ({"name": "Ok", "description": {"tone": "Loud"}}, 400),
            ({"color": "red"}, 400),
            ({"name": "Taken"}, 409),
        ):
            self.assertEqual(client.put(f"/api/projects/{project_id}", json=payload).status_code, status)

        self.assertEqual(client.get(f"/api/projects/{project_id}").get_json()["name"], "Thesis")
        self.assertEqual(client.put("/api/projects/999", json={"name": "x"}).status_code, 404)

    def test_update_accepts_long_titles_and_instructions_up_to_their_limits(self):
        project_id = self.make_project()
        client = self.app.test_client()
        settings = {
            "tone": "Academic", "writing_style": "Formal", "academic_level": "Graduate",
            "language": "English", "essay_type": "Argumentative",
        }
        long_title = "A" * 200
        response = client.put(f"/api/projects/{project_id}", json={
            "name": long_title,
            "description": {**settings, "additional_instructions": "x" * 1000},
        })
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.get_json()["name"], long_title)
        self.assertEqual(response.get_json()["settings"]["additional_instructions"], "x" * 1000)

        for payload in (
            {"name": "A" * 201},
            {"description": {**settings, "additional_instructions": "x" * 1001}},
        ):
            self.assertEqual(client.put(f"/api/projects/{project_id}", json=payload).status_code, 400)

    def test_update_moves_the_project_folder_and_reports_a_missing_one(self):
        import tempfile

        project_id = self.make_project()
        client = self.app.test_client()
        with tempfile.TemporaryDirectory() as folder, tempfile.TemporaryDirectory() as other:
            moved = client.put(f"/api/projects/{project_id}", json={"path": folder})
            self.assertEqual(moved.status_code, 200)
            self.assertEqual(moved.get_json()["path"], folder)
            self.assertFalse(moved.get_json()["path_missing"])

            with self.app.app_context():
                db.session.add(Project(name="Other", path=other))
                db.session.commit()
            for payload in ({"path": other}, {"path": f"{folder}/nowhere"}, {"path": "  "}, {"path": None}):
                self.assertEqual(client.put(f"/api/projects/{project_id}", json=payload).status_code, 400)

        # The folder is gone now that the temporary directory was removed.
        self.assertTrue(client.get(f"/api/projects/{project_id}").get_json()["path_missing"])

    def test_project_resource_does_not_accept_bodyless_patch(self):
        response = self.app.test_client().patch("/api/projects/999")

        self.assertEqual(response.status_code, 405)


if __name__ == "__main__":
    unittest.main()
