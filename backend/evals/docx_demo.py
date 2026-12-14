"""Seed a demo project whose essay is a Word document that cites its sources.

    backend/.venv/bin/python -m backend.evals.docx_demo [--replace] [--no-embed]

Clones the internship report (LaTeX, `REPO`) and converts it to .docx with pandoc's citeproc:
author-year citations ("(Boylan et al. 2024)") and a "Referências" list, as in a Word essay
written by hand. The .docx is the only file in the project folder
(`instance/demo-projects/relatorio-estagio/`), so the app takes it as the project's essay.

The cited works that are openly available (arXiv, JMLR, the ESRA and EU road-safety reports)
are downloaded as the project's sources, with their details set from the bibliography, and
indexed from their PDF text layer. The citations are left for the Citations tab's "Import
from essay"; the paywalled references, books and web pages show there as not uploaded.
Downloads and the clone are cached in `backend/evals/runs/docx-demo/` (gitignored).
"""

import argparse
import subprocess
import sys
import urllib.request
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TITLE = "Demo: Word essay citations"
REPO = "https://github.com/sebie12/relatorio_estagio"
CACHE = ROOT / "backend" / "evals" / "runs" / "docx-demo"
FOLDER = ROOT / "instance" / "demo-projects" / "relatorio-estagio"
ESSAY_NAME = "relatorio-estagio.docx"
EMBED_MODEL = "qwen3-embedding:0.6b"
USER_AGENT = "cowriter-demo"


@dataclass(frozen=True)
class Source:
    key: str
    url: str
    title: str
    authors: tuple[str, ...]
    year: int


# Details as the report's bibliografia.bib gives them, so the import matches them like a user's
# own edited details would.
SOURCES = (
    Source("abadi2015", "https://export.arxiv.org/pdf/1603.04467",
           "TensorFlow: Large-Scale Machine Learning on Heterogeneous Systems", ("Martín Abadi",), 2015),
    Source("areal2024", "https://www.esranet.eu/storage/minisites/esra2023thematicreportno3distractionandfatigue.pdf",
           "Distraction (mobile phone use) & fatigue",
           ("A. Areal", "C. Pires", "R. Pita", "P. Marques", "J. Trigoso"), 2024),
    Source("boets2022", "https://road-safety.transport.ec.europa.eu/system/files/2022-04/"
           "Road_Safety_Thematic_Report_Driver_Distraction_2022.pdf",
           "Road Safety Thematic Report: Driver Distraction", ("Sofie Boets",), 2022),
    Source("harris2020", "https://export.arxiv.org/pdf/2006.10256",
           "Array Programming with NumPy", ("Charles R. Harris", "K. Jarrod Millman"), 2020),
    Source("ioffe2015", "https://export.arxiv.org/pdf/1502.03167",
           "Batch Normalization: Accelerating Deep Network Training by Reducing Internal Covariate Shift",
           ("Sergey Ioffe", "Christian Szegedy"), 2015),
    Source("pedregosa2011", "https://jmlr.org/papers/volume12/pedregosa11a/pedregosa11a.pdf",
           "Scikit-learn: Machine Learning in Python", ("Fabian Pedregosa", "Gaël Varoquaux"), 2011),
    Source("perez2018", "https://export.arxiv.org/pdf/1709.07871",
           "FiLM: Visual Reasoning with a General Conditioning Approach",
           ("Ethan Perez", "Florian Strub", "Harm de Vries"), 2018),
    Source("shi2020", "https://export.arxiv.org/pdf/2002.09668",
           "Communication-Efficient Edge AI: Algorithms and Systems",
           ("Yuanming Shi", "Kai Yang", "Tao Jiang"), 2020),
    Source("vaswani2017", "https://export.arxiv.org/pdf/1706.03762",
           "Attention Is All You Need", ("Ashish Vaswani", "Noam Shazeer", "Niki Parmar"), 2017),
)


def _clone() -> Path:
    repo = CACHE / "repo"
    if not (repo / "main.tex").is_file():
        CACHE.mkdir(parents=True, exist_ok=True)
        print(f"Cloning {REPO}…", flush=True)
        subprocess.run(["git", "clone", "--depth", "1", "--quiet", REPO, str(repo)], check=True)
    return repo


def _build_essay(repo: Path) -> Path:
    import pypandoc

    FOLDER.mkdir(parents=True, exist_ok=True)
    essay = FOLDER / ESSAY_NAME
    print(f"Converting the report to {essay.name}…", flush=True)
    pypandoc.convert_file(
        str(repo / "main.tex"), "docx", outputfile=str(essay),
        extra_args=[
            "--citeproc", f"--bibliography={repo / 'bibliografia.bib'}",
            f"--resource-path={repo}:{repo / 'Figuras'}", "-M", "reference-section-title=Referências",
        ],
        cworkdir=str(repo),
    )
    return essay


def _download(source: Source) -> Path | None:
    path = CACHE / "sources" / f"{source.key}.pdf"
    if path.is_file():
        return path
    path.parent.mkdir(parents=True, exist_ok=True)
    print(f"Downloading {source.key}…", flush=True)
    request = urllib.request.Request(source.url, headers={"User-Agent": USER_AGENT})
    try:
        with urllib.request.urlopen(request, timeout=120) as response:
            data = response.read()
    except OSError as error:
        print(f"  skipped {source.key}: {error}", flush=True)
        return None
    if not data.startswith(b"%PDF-"):
        print(f"  skipped {source.key}: not a PDF", flush=True)
        return None
    path.write_bytes(data)
    return path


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
    # The PDFs here are born digital: their text layer is enough, without layout or OCR models.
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
    parser = argparse.ArgumentParser(prog="python -m backend.evals.docx_demo", description=__doc__.splitlines()[0])
    parser.add_argument("--replace", action="store_true", help="delete an existing demo project first")
    parser.add_argument("--no-embed", action="store_true", help="skip embedding the sources for semantic search")
    args = parser.parse_args(argv)

    from backend.app import app
    from backend.evals.demo_project import _turn_on_embeddings

    essay = _build_essay(_clone())
    downloads = [(source, path) for source in SOURCES if (path := _download(source))]
    with app.app_context():
        _delete_existing(app, args.replace)
        project_id = _create_project(app, downloads)
        if not args.no_embed and not _turn_on_embeddings(app, project_id):
            print(f"No connection has {EMBED_MODEL}; Check sources will search by keywords.")
    print(
        f"Created project {project_id}: {TITLE!r} with {len(downloads)} sources and the essay {essay.name}. "
        "Open it in Cowriter and use Import from essay in the Citations tab."
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
