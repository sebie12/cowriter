import unittest

from flask import Flask

from backend.blueprints.projects import projects_bp
from backend.database import Memory, Project, db


class MemoryRouteTests(unittest.TestCase):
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

    def setUp(self):
        with self.app.app_context():
            db.drop_all()
            db.create_all()
            project = Project(name="Thesis")
            other = Project(name="Other")
            db.session.add_all([project, other])
            db.session.commit()
            self.project_id = project.id
            self.other_id = other.id
        self.client = self.app.test_client()
        self.url = f"/api/projects/{self.project_id}/memories"

    def test_creates_lists_updates_and_deletes_memories(self):
        created = self.client.post(self.url, json={"topic": "essay file", "content": "main.tex"})
        self.assertEqual(created.status_code, 201)
        memory = created.get_json()
        self.assertEqual((memory["topic"], memory["hidden"]), ("essay file", False))

        updated = self.client.put(f"{self.url}/{memory['id']}", json={"hidden": True})
        self.assertEqual(updated.status_code, 200)
        self.assertTrue(updated.get_json()["hidden"])
        self.assertEqual(updated.get_json()["content"], "main.tex")

        listed = self.client.get(self.url).get_json()
        self.assertEqual([item["topic"] for item in listed], ["essay file"])

        deleted = self.client.delete(f"{self.url}/{memory['id']}")
        self.assertEqual(deleted.status_code, 204)
        self.assertEqual(self.client.get(self.url).get_json(), [])

    def test_validation_and_conflicts(self):
        self.assertEqual(self.client.post(self.url, json={"topic": "x"}).status_code, 400)
        self.assertEqual(self.client.post(self.url, data="nope").status_code, 400)
        first = self.client.post(self.url, json={"topic": "essay file", "content": "main.tex"}).get_json()
        second = self.client.post(self.url, json={"topic": "language", "content": "English"}).get_json()

        self.assertEqual(
            self.client.post(self.url, json={"topic": "Essay File", "content": "x"}).status_code, 409
        )
        self.assertEqual(
            self.client.put(f"{self.url}/{second['id']}", json={"topic": "ESSAY FILE"}).status_code, 409
        )
        self.assertEqual(
            self.client.put(f"{self.url}/{first['id']}", json={"hidden": "yes"}).status_code, 400
        )

    def test_checks_project_ownership(self):
        memory_id = self.client.post(self.url, json={"topic": "t", "content": "c"}).get_json()["id"]
        other_url = f"/api/projects/{self.other_id}/memories/{memory_id}"

        self.assertEqual(self.client.put(other_url, json={"content": "x"}).status_code, 404)
        self.assertEqual(self.client.delete(other_url).status_code, 404)
        self.assertEqual(self.client.get("/api/projects/999/memories").status_code, 404)

    def test_clearing_the_chat_keeps_memories_and_deleting_the_project_removes_them(self):
        self.client.post(self.url, json={"topic": "t", "content": "c"})

        self.assertEqual(self.client.delete(f"/api/projects/{self.project_id}/conversation").status_code, 204)
        self.assertEqual(len(self.client.get(self.url).get_json()), 1)

        self.assertEqual(self.client.delete(f"/api/projects/{self.project_id}").status_code, 200)
        with self.app.app_context():
            self.assertEqual(Memory.query.count(), 0)


if __name__ == "__main__":
    unittest.main()
