import unittest

from flask import Flask

from backend.database import Memory, Project, db
from backend.services.memory_service import (
    MAX_CONTENT_LENGTH,
    PROMPT_MEMORY_CHARS,
    MemoryConflict,
    MemoryService,
    save_memory_tool,
)


class MemoryServiceTests(unittest.TestCase):
    def setUp(self):
        self.app = Flask(__name__)
        self.app.config.update(
            SQLALCHEMY_DATABASE_URI="sqlite:///:memory:",
            SQLALCHEMY_TRACK_MODIFICATIONS=False,
        )
        db.init_app(self.app)
        self.context = self.app.app_context()
        self.context.push()
        db.create_all()
        self.project = Project(name="Thesis")
        db.session.add(self.project)
        db.session.commit()
        self.service = MemoryService()

    def tearDown(self):
        db.session.remove()
        db.drop_all()
        db.engine.dispose()
        self.context.pop()

    def test_save_creates_then_overwrites_the_same_topic_ignoring_case(self):
        first = self.service.save(self.project.id, " essay  file ", " main.tex ")
        self.assertEqual((first.topic, first.content, first.hidden), ("essay file", "main.tex", False))

        second = self.service.save(self.project.id, "Essay File", "chapters/intro.tex")

        self.assertEqual(second.id, first.id)
        self.assertEqual(second.topic, "Essay File")
        self.assertEqual(Memory.query.count(), 1)

    def test_save_keeps_a_hidden_memory_hidden(self):
        memory = self.service.create(self.project.id, "essay file", "main.tex", hidden=True)

        self.service.save(self.project.id, "essay file", "thesis.docx")

        self.assertTrue(db.session.get(Memory, memory.id).hidden)

    def test_rejects_invalid_values(self):
        for topic, content in (("", "x"), ("x", "  "), ("t" * 101, "x"), ("x", "c" * (MAX_CONTENT_LENGTH + 1))):
            with self.assertRaises(ValueError):
                self.service.save(self.project.id, topic, content)
        with self.assertRaises(ValueError):
            self.service.save(999, "topic", "content")
        self.assertEqual(Memory.query.count(), 0)

    def test_create_and_update_reject_a_used_topic(self):
        self.service.create(self.project.id, "essay file", "main.tex")
        other = self.service.create(self.project.id, "language", "English")

        with self.assertRaises(MemoryConflict):
            self.service.create(self.project.id, "ESSAY FILE", "x")
        with self.assertRaises(MemoryConflict):
            self.service.update(other, {"topic": "Essay file"})

    def test_update_changes_only_given_fields_and_validates_first(self):
        memory = self.service.create(self.project.id, "essay file", "main.tex")

        self.service.update(memory, {"hidden": True})
        self.assertEqual((memory.content, memory.hidden), ("main.tex", True))

        with self.assertRaises(ValueError):
            self.service.update(memory, {"content": "new", "hidden": "yes"})
        with self.assertRaises(ValueError):
            self.service.update(memory, {"color": "red"})
        db.session.expire_all()
        self.assertEqual(db.session.get(Memory, memory.id).content, "main.tex")

    def test_prompt_memories_skip_hidden_and_keep_the_newest_within_budget(self):
        self.service.create(self.project.id, "hidden fact", "secret", hidden=True)
        for index in range(10):
            self.service.create(self.project.id, f"fact {index}", "c" * 900)

        memories = self.service.prompt_memories(self.project.id)

        topics = [memory["topic"] for memory in memories]
        self.assertNotIn("hidden fact", topics)
        self.assertLessEqual(sum(len(m["topic"]) + len(m["content"]) for m in memories), PROMPT_MEMORY_CHARS)
        self.assertIn("fact 9", topics)
        self.assertNotIn("fact 0", topics)

    def test_memories_are_deleted_with_their_project(self):
        self.service.create(self.project.id, "essay file", "main.tex")

        db.session.delete(self.project)
        db.session.commit()

        self.assertEqual(Memory.query.count(), 0)

    def test_tool_saves_and_reports_bad_arguments(self):
        tool = save_memory_tool()
        self.assertEqual(tool.definition.name, "save_memory")
        self.assertEqual(tool.definition.input_schema["required"], ["topic", "content"])

        result = tool.run(self.project.id, {"topic": "essay file", "content": "main.tex"})

        self.assertEqual(result["topic"], "essay file")
        self.assertEqual(result["content"], "main.tex")
        with self.assertRaises(ValueError):
            tool.run(self.project.id, {"topic": "essay file"})
        with self.assertRaises(ValueError):
            tool.run(self.project.id, {"topic": "a", "content": "b", "hidden": True})


if __name__ == "__main__":
    unittest.main()
