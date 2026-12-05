"""Local web page for reviewing the generated eval examples (development only, not part of the app).

    backend/.venv/bin/python -m backend.evals.validator        # http://127.0.0.1:5050

Pick a dataset from the menu, read an example, edit its expected answer, and mark it validated or
rejected. Verdicts go to ``data/validations/<dataset>.json``; the generated files are never edited.
"""

import argparse
import sys
from pathlib import Path

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from flask import Flask, jsonify, request, send_from_directory

from backend.evals import datasets as ds
from backend.evals.prepare_projects import TEXT_DIR
from backend.services.project_settings import SETTING_OPTIONS


STATIC_DIR = Path(__file__).resolve().parent / "static"


def create_app(data_dir: Path = ds.DATA_DIR, text_dir: Path = TEXT_DIR) -> Flask:
    app = Flask(__name__, static_folder=None)

    def project_text(project: str) -> str | None:
        path = text_dir / f"{project}.txt"
        return path.read_text(encoding="utf-8") if path.exists() else None

    def examples(name: str) -> tuple[list[dict], dict[str, dict]]:
        validations = ds.load_validations(name, data_dir)
        records = ds.load_generated(name, data_dir)
        return [ds.merge(record, validations.get(record["id"])) for record in records], validations

    def summary(example: dict) -> dict:
        input_ = example["input"]
        preview = input_.get("draft") or input_.get("question") or input_.get("user_message") or input_.get("brief") or ""
        return {
            "id": example["id"],
            "project": example["project"],
            "language": example["language"],
            "status": example["validation_status"],
            "stale": example["stale"],
            "preview": preview[:120],
        }

    @app.errorhandler(KeyError)
    def not_found(error):
        return jsonify({"error": str(error.args[0] if error.args else error)}), 404

    @app.errorhandler(ValueError)
    def invalid(error):
        return jsonify({"error": str(error)}), 400

    @app.get("/")
    def index():
        return send_from_directory(STATIC_DIR, "validator.html")

    @app.get("/api/meta")
    def meta():
        return jsonify({"setting_options": SETTING_OPTIONS, "issue_types": ds.ISSUE_TYPES, "tools": ds.TOOLS})

    @app.get("/api/datasets")
    def list_datasets():
        result = []
        for name in ds.DATASETS:
            merged, _ = examples(name)
            counts = {status: 0 for status in (ds.VALIDATED, ds.UNVALIDATED, ds.REJECTED)}
            for example in merged:
                counts[example["validation_status"]] = counts.get(example["validation_status"], 0) + 1
            result.append({"name": name, "description": ds.DESCRIPTIONS[name], "total": len(merged), "counts": counts})
        return jsonify(result)

    @app.get("/api/datasets/<name>/examples")
    def list_examples(name):
        merged, _ = examples(ds.check_name(name))
        status = request.args.get("status")
        return jsonify([summary(example) for example in merged if not status or example["validation_status"] == status])

    def detail(name: str, example_id: str) -> dict:
        merged, validations = examples(ds.check_name(name))
        for example in merged:
            if example["id"] == example_id:
                generated = next(r for r in ds.load_generated(name, data_dir) if r["id"] == example_id)
                return {**example, "generated_expected": generated["expected"], "validation": validations.get(example_id)}
        raise KeyError(f"Unknown example: {example_id}")

    @app.get("/api/datasets/<name>/examples/<path:example_id>")
    def get_example(name, example_id):
        return jsonify(detail(name, example_id))

    @app.put("/api/datasets/<name>/examples/<path:example_id>")
    def put_example(name, example_id):
        body = request.get_json(silent=True)
        if not isinstance(body, dict):
            raise ValueError("Send a JSON object with status, expected and notes.")
        ds.set_validation(
            ds.check_name(name),
            example_id,
            status=body.get("status"),
            expected=body.get("expected"),
            notes=body.get("notes") or "",
            data_dir=data_dir,
            project_text=project_text,
        )
        return jsonify(detail(name, example_id))

    @app.delete("/api/datasets/<name>/examples/<path:example_id>")
    def delete_example(name, example_id):
        ds.clear_validation(ds.check_name(name), example_id, data_dir)
        return jsonify(detail(name, example_id))

    @app.get("/api/projects/<project>/text")
    def get_project_text(project):
        text = project_text(project)
        if text is None:
            raise KeyError(f"No prepared text for {project}; run prepare_projects")
        return jsonify({"project": project, "text": text})

    return app


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--port", type=int, default=5050)
    args = parser.parse_args()
    create_app().run(host="127.0.0.1", port=args.port, debug=False)


if __name__ == "__main__":
    main()
