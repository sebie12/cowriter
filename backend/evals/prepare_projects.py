"""Extract the sample arXiv LaTeX sources into fixture projects for the evals.

    python -m backend.evals.prepare_projects

Each ``eval-sample-projects/Latex/arXiv-<id>v<n>.tar.gz`` becomes the project folder
``eval-sample-projects/projects/<id>/`` (only the source, exactly what the app would see), and
the plain-text essay plus a manifest go to ``eval-sample-projects/text/`` so they never show up
in the project's own file listing. Rerunning picks up new tarballs and skips extracted ones.
"""

import json
import re
import sys
import tarfile
from pathlib import Path

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from backend.services.essay_context import load_essay


REPO_ROOT = Path(__file__).resolve().parents[2]
SAMPLES_ROOT = REPO_ROOT / "eval-sample-projects"
ARCHIVES_DIR = SAMPLES_ROOT / "Latex"
PROJECTS_DIR = SAMPLES_ROOT / "projects"
TEXT_DIR = SAMPLES_ROOT / "text"
FULL_TEXT_CHARS = 10_000_000

_ARCHIVE_NAME = re.compile(r"^arXiv-(?P<id>.+?)(?:v\d+)?\.tar\.gz$")
_STOPWORDS = {
    "en": {"the", "and", "of", "is", "that", "with", "for", "are", "this", "we"},
    "es": {"el", "los", "las", "del", "que", "una", "por", "para", "con", "como", "se", "es"},
    "pt": {"não", "uma", "do", "da", "dos", "das", "que", "para", "com", "como", "são", "é"},
}


def project_id(archive: Path) -> str | None:
    match = _ARCHIVE_NAME.match(archive.name)
    return match.group("id") if match else None


def detect_language(text: str) -> str:
    """Best-effort en/es/pt guess from common function words."""
    words = re.findall(r"[a-záéíóúâêôãõçñ]+", text.lower()[:20_000])
    scores = {lang: sum(word in stop for word in words) for lang, stop in _STOPWORDS.items()}
    # "que"/"para"/"com" overlap between es and pt; Portuguese-only markers break the tie.
    if scores["pt"] and any(marker in text for marker in ("ção", "ções", "não", "ã")):
        scores["pt"] += scores["es"] // 2
    return max(scores, key=scores.get)


def _safe_members(archive: tarfile.TarFile, destination: Path):
    for member in archive.getmembers():
        name = Path(member.name)
        if name.is_absolute() or ".." in name.parts:
            continue
        if any(part.startswith("._") for part in name.parts):
            continue
        if not (member.isfile() or member.isdir()):
            continue
        if not (destination / name).resolve().is_relative_to(destination.resolve()):
            continue
        yield member


def extract(archive: Path, destination: Path) -> None:
    destination.mkdir(parents=True, exist_ok=True)
    with tarfile.open(archive, "r:gz") as tar:
        tar.extractall(destination, members=list(_safe_members(tar, destination)), filter="data")


def prepare(archive: Path) -> dict | None:
    pid = project_id(archive)
    if pid is None:
        print(f"skip {archive.name}: not an arXiv-<id>.tar.gz name", file=sys.stderr)
        return None
    project_dir = PROJECTS_DIR / pid
    if not project_dir.exists():
        extract(archive, project_dir)

    essay = load_essay(str(project_dir), max_chars=FULL_TEXT_CHARS)
    if essay is None:
        print(f"skip {pid}: no readable LaTeX essay", file=sys.stderr)
        return None

    TEXT_DIR.mkdir(parents=True, exist_ok=True)
    (TEXT_DIR / f"{pid}.txt").write_text(essay.text, encoding="utf-8")
    manifest = {
        "project": pid,
        "archive": archive.name,
        "path": project_dir.relative_to(REPO_ROOT).as_posix(),
        "essay_file": essay.relative_path,
        "language": detect_language(essay.text),
        "chars": len(essay.text),
        "words": len(essay.text.split()),
    }
    (TEXT_DIR / f"{pid}.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    return manifest


def main() -> int:
    archives = sorted(ARCHIVES_DIR.glob("*.tar.gz"))
    if not archives:
        print(f"No archives in {ARCHIVES_DIR}", file=sys.stderr)
        return 1
    for archive in archives:
        manifest = prepare(archive)
        if manifest:
            print(f"{manifest['project']:>12}  {manifest['language']}  {manifest['words']:>6} words  "
                  f"{manifest['essay_file']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
