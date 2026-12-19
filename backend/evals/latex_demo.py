import argparse
import shutil
import sys
from pathlib import Path

from backend.evals.docx_demo import EMBED_MODEL, ROOT, SOURCES, Source, _clone, _download

TITLE = "Demo: LaTeX essay"
FOLDER = ROOT / "instance" / "demo-projects" / "relatorio-estagio-latex"


def _copy_repo(repo: Path) -> Path:
    if FOLDER.exists():
        shutil.rmtree(FOLDER)
    FOLDER.parent.mkdir(parents=True, exist_ok=True)
    shutil.copytree(repo, FOLDER, ignore=shutil.ignore_patterns(".git"))
    return FOLDER


def _delete_existing(app, replace: bool) -> None:
    from backend.database import Project, db

    existing = Project.query.filter(
        (Project.name == TITLE) | (Project.path == str(FOLDER))
    ).first()
    if existing is None:
        return
    if not replace:
        raise SystemExit(f"A project named {TITLE!r} (or using its folder) already exists; rerun with --replace.")
    project_id = existing.id
    db.session.delete(existing)
    db.session.commit()
    app.extensions["document_store"].delete_project(project_id)


def _create_project(app, downloads: list[tuple[Source, Path]]) -> int:
    from backend.database import Document, Project, db
    from backend.documents.indexer import DocumentIndexer
    from backend.services.project_settings import DEFAULT_SETTINGS, parse_settings, render_description

    settings = parse_settings({**DEFAULT_SETTINGS, "language": "Portuguese"})
    project = Project(
        name=TITLE, path=str(FOLDER), language="pt", settings=settings, description=render_description(settings),
    )
    db.session.add(project)
    db.session.commit()

    store = app.extensions["document_store"]
    indexer = DocumentIndexer(app, store, layout_factory=lambda: None, vision_factory=lambda: None)
    for source, path in downloads:
        with path.open("rb") as stream:
            stored = store.save(project.id, stream, f"{source.key}.pdf")
        document = Document(
            project_id=project.id, filename=stored.filename, stored_name=stored.stored_name,
            extension=stored.extension, content_type=stored.content_type,
            size_bytes=stored.size_bytes, sha256=stored.sha256,
        )
        db.session.add(document)
        db.session.commit()
        print(f"Indexing {stored.filename}…", flush=True)
        indexer.index_document(document.id)
        db.session.expire_all()
        document = db.session.get(Document, document.id)
        document.title, document.authors, document.year = source.title, list(source.authors), source.year
        document.details_source = "user"
        db.session.commit()
    return project.id


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(prog="python -m backend.evals.latex_demo")
    parser.add_argument("--replace", action="store_true", help="delete an existing demo project first")
    parser.add_argument("--no-embed", action="store_true", help="skip embedding the sources for semantic search")
    args = parser.parse_args(argv)

    from backend.app import app
    from backend.evals.demo_project import _turn_on_embeddings

    _copy_repo(_clone())
    downloads = [(source, path) for source in SOURCES if (path := _download(source))]
    with app.app_context():
        _delete_existing(app, args.replace)
        project_id = _create_project(app, downloads)
        if not args.no_embed and not _turn_on_embeddings(app, project_id):
            print(f"No connection has {EMBED_MODEL}; Check sources will search by keywords.")
    print(f"Created project {project_id}: {TITLE!r} with {len(downloads)} sources at {FOLDER}.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
