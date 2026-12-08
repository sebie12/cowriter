"""Rename academic levels to Undergraduate, Masters, Doctoral and Other.

Graduate becomes Masters; middle and high school become Other, which leaves the level out
of the prompt. Each project's stored description (the prose rendered from its settings,
which the chat and proofreader read) is rewritten to match. Downgrading maps Masters and
Doctoral back to Graduate, Other to Undergraduate, and Spanish to English.

Revision ID: 4b8e2c7a91d3
Revises: d15eed25d98c
Create Date: 2026-12-08 10:00:00.000000

"""
import json

from alembic import op
import sqlalchemy as sa


revision = "4b8e2c7a91d3"
down_revision = "d15eed25d98c"
branch_labels = None
depends_on = None

# Frozen copies of the rendered level lines, so this doesn't change with the app's prompts.
UPGRADE_LEVELS = {
    "Graduate": "Masters",
    "HighSchool": "Other",
    "MiddleSchool": "Other",
}
UPGRADE_LINES = {
    "Write for a graduate academic level.": "Write at a master's level.",
    "Write for an undergraduate academic level.": "Write at an undergraduate (bachelor's) level.",
    "Write for a high school academic level.": None,
    "Write for a middle school academic level.": None,
}
DOWNGRADE_LEVELS = {"Masters": "Graduate", "Doctoral": "Graduate", "Other": "Undergraduate"}
DOWNGRADE_LINES = {
    "Write at a master's level.": "Write for a graduate academic level.",
    "Write at a doctoral (PhD) level.": "Write for a graduate academic level.",
    "Write at an undergraduate (bachelor's) level.": "Write for an undergraduate academic level.",
}

projects = sa.table(
    "projects",
    sa.column("id", sa.Integer),
    sa.column("settings", sa.JSON),
    sa.column("description", sa.Text),
)


def _rewrite(levels, lines, languages, add_other_line):
    connection = op.get_bind()
    rows = connection.execute(sa.select(projects.c.id, projects.c.settings, projects.c.description)).all()
    for project_id, settings, description in rows:
        if isinstance(settings, str):
            settings = json.loads(settings)
        new_settings = settings
        if isinstance(settings, dict):
            new_settings = dict(settings)
            level = settings.get("academic_level")
            new_settings["academic_level"] = levels.get(level, level)
            language = settings.get("language")
            new_settings["language"] = languages.get(language, language)
        new_description = description
        if description:
            out = []
            for line in description.split("\n"):
                if line in lines:
                    if lines[line] is not None:
                        out.append(lines[line])
                elif line.startswith("Write in ") and line[len("Write in "):-1] in languages:
                    out.append(f"Write in {languages[line[len('Write in '):-1]]}.")
                else:
                    out.append(line)
            if add_other_line and isinstance(settings, dict) and settings.get("academic_level") == "Other":
                index = next((i for i, line in enumerate(out) if line.startswith("Write in ")), len(out) - 1)
                out.insert(index + 1, "Write for an undergraduate academic level.")
            new_description = "\n".join(out)
        if new_settings != settings or new_description != description:
            connection.execute(
                projects.update()
                .where(projects.c.id == project_id)
                .values(settings=new_settings, description=new_description)
            )


def upgrade():
    _rewrite(UPGRADE_LEVELS, UPGRADE_LINES, {}, add_other_line=False)


def downgrade():
    _rewrite(DOWNGRADE_LEVELS, DOWNGRADE_LINES, {"Spanish": "English"}, add_other_line=True)
