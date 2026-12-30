#!/usr/bin/env python3
"""Build the BamboUI documentation & API retrieval registry.

Reads a local checkout of https://github.com/Scrakk-Team/bamboui.git and emits:
  - corpus.jsonl   (git-tracked chunk corpus for deterministic zero-setup rebuilds)
  - manifest.json  (pinned commit SHA and per-category counts)
  - index.db       (local SQLite FTS5 BM25 index; gitignored, auto-rebuilt by query.py)

Uses only the Python 3 standard library.
"""

from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import re
import sqlite3
import subprocess
from collections import Counter
from pathlib import Path

REPO_URL = "https://github.com/Scrakk-Team/bamboui.git"
CODE_CHUNK_LINES = 180
CODE_CHUNK_OVERLAP = 20
MD_MAX_CHUNK_LINES = 220

SYMBOL_RE = re.compile(
    r"^\s*(?:inline\s+|static\s+|constexpr\s+|template\s*<[^>]*>\s*)?"
    r"(?:(namespace|class|struct|enum(?:\s+class)?)\s+([A-Za-z_][A-Za-z0-9_:]*)"
    r"|(?:[A-Za-z_][A-Za-z0-9_:<>&*\s]{0,60})\s+([A-Za-z_][A-Za-z0-9_]*)\s*\()",
)

SKIP_KEYWORDS = {
    "if", "else", "for", "while", "switch", "return", "catch", "sizeof",
    "alignof", "decltype", "static_assert", "using", "typedef", "include",
    "define", "elif", "ifdef", "ifndef",
}

EXCLUDED_DIRS = {
    ".git",
    "node_modules",
    "third_party",
    "build",
    "build-win-msvc",
    "__pycache__",
    "gpui_text",
}

TEXT_EXTENSIONS = {".md", ".hpp", ".h", ".cpp", ".json", ".cmake", ".txt", ".sh"}


def detect_default_source(out_dir: Path) -> Path:
    """Locate vendor/bamboui relative to the worktree or main git repo root."""
    candidates = [
        out_dir.parent.parent / "vendor" / "bamboui",
    ]
    try:
        common = subprocess.check_output(
            ["git", "-C", str(out_dir), "rev-parse", "--git-common-dir"],
            stderr=subprocess.DEVNULL,
            text=True,
        ).strip()
        common_path = Path(common)
        if not common_path.is_absolute():
            common_path = (out_dir / common_path).resolve()
        if common_path.name == ".git":
            candidates.append(common_path.parent / "vendor" / "bamboui")
    except Exception:
        pass

    for candidate in candidates:
        if candidate.is_dir():
            return candidate
    return candidates[0]


def get_commit_sha(source: Path) -> str:
    try:
        return subprocess.check_output(
            ["git", "-C", str(source), "rev-parse", "HEAD"],
            stderr=subprocess.DEVNULL,
            text=True,
        ).strip()
    except Exception:
        return "unknown"


def should_skip(rel: Path) -> bool:
    return any(part in EXCLUDED_DIRS for part in rel.parts)


def collect_files(source: Path) -> list[tuple[str, Path]]:
    """Return sorted (category, relative_path) tuples for indexable files."""
    items: list[tuple[str, Path]] = []

    # Top-level docs & build files
    for name, cat in [
        ("README.md", "docs"),
        ("CMakeLists.txt", "build"),
        ("build.sh", "build"),
    ]:
        p = source / name
        if p.is_file():
            items.append((cat, Path(name)))

    # English documentation (skip docs/es duplicate and raw benchmark tables if noisy? keep all en docs)
    docs_en = source / "docs" / "en"
    if docs_en.is_dir():
        for p in sorted(docs_en.rglob("*.md")):
            rel = p.relative_to(source)
            if not should_skip(rel):
                items.append(("docs", rel))

    # Public C/C++ headers
    include_dir = source / "include" / "bamboo"
    if include_dir.is_dir():
        for p in sorted(include_dir.rglob("*")):
            if p.is_file() and p.suffix in {".hpp", ".h"}:
                rel = p.relative_to(source)
                if not should_skip(rel):
                    items.append(("headers", rel))

    # Component manifests & UI headers
    comp_dir = source / "components"
    if comp_dir.is_dir():
        for p in sorted(comp_dir.rglob("component.json")):
            rel = p.relative_to(source)
            if not should_skip(rel):
                items.append(("components", rel))
        for p in sorted(comp_dir.glob("*/ui/*.hpp")):
            rel = p.relative_to(source)
            if not should_skip(rel):
                items.append(("components", rel))

    # Representative example sources & READMEs
    examples_dir = source / "examples"
    if examples_dir.is_dir():
        for p in sorted(examples_dir.rglob("*")):
            if p.is_file() and p.suffix in {".cpp", ".hpp", ".md"}:
                rel = p.relative_to(source)
                if not should_skip(rel):
                    items.append(("examples", rel))

    # CMake modules
    cmake_dir = source / "cmake"
    if cmake_dir.is_dir():
        for p in sorted(cmake_dir.glob("*.cmake")):
            rel = p.relative_to(source)
            if not should_skip(rel):
                items.append(("build", rel))

    return items


def strip_frontmatter(lines: list[str]) -> tuple[str | None, list[str], int]:
    """Extract optional YAML frontmatter title and return (title, body_lines, line_offset)."""
    if len(lines) >= 3 and lines[0].strip() == "---":
        title = None
        for i in range(1, min(len(lines), 40)):
            if lines[i].strip() == "---":
                return title, lines[i + 1 :], i + 1
            m = re.match(r'^title:\s*["\']?(.*?)["\']?\s*$', lines[i].strip())
            if m:
                title = m.group(1)
    return None, lines, 0


def extract_symbols(text: str, ext: str) -> str:
    if ext not in {".hpp", ".h", ".cpp"}:
        return ""
    found: list[str] = []
    seen: set[str] = set()
    for line in text.splitlines():
        if line.lstrip().startswith(("//", "/*", "*", "#")):
            continue
        m = SYMBOL_RE.match(line)
        if not m:
            continue
        sym = m.group(2) or m.group(3)
        if not sym or sym in SKIP_KEYWORDS or len(sym) < 2:
            continue
        if sym not in seen:
            seen.add(sym)
            found.append(sym)
        if len(found) >= 40:
            break
    return " ".join(found)


def make_chunk_id(category: str, rel_path: str, start_line: int, idx: int) -> str:
    digest = hashlib.sha1(f"{category}:{rel_path}:{start_line}:{idx}".encode()).hexdigest()[:10]
    return f"{category[:3]}-{digest}"


def split_large_block(
    category: str,
    rel_str: str,
    title: str,
    lines: list[str],
    base_line: int,
    ext: str,
    max_lines: int,
    overlap: int,
    start_idx: int,
) -> list[dict]:
    chunks: list[dict] = []
    total = len(lines)
    if total == 0:
        return chunks
    pos = 0
    part = 0
    while pos < total:
        end = min(pos + max_lines, total)
        segment = lines[pos:end]
        content = "\n".join(segment).strip("\n")
        if content.strip():
            s_line = base_line + pos
            e_line = base_line + end - 1
            part_title = title if (pos == 0 and end == total) else f"{title} (part {part + 1})"
            chunks.append(
                {
                    "id": make_chunk_id(category, rel_str, s_line, start_idx + part),
                    "category": category,
                    "path": rel_str,
                    "title": part_title,
                    "start_line": s_line,
                    "end_line": e_line,
                    "symbols": extract_symbols(content, ext),
                    "content": content,
                }
            )
            part += 1
        if end >= total:
            break
        pos = max(pos + 1, end - overlap)
    return chunks


def chunk_markdown(category: str, rel: Path, text: str) -> list[dict]:
    rel_str = rel.as_posix()
    raw_lines = text.splitlines()
    fm_title, lines, offset = strip_frontmatter(raw_lines)
    # Remove HTML license comment at top if present
    start_trim = 0
    joined_head = "\n".join(lines[:30])
    if "<!--" in joined_head and "-->" in joined_head:
        in_comment = False
        for i, line in enumerate(lines[:40]):
            if "<!--" in line:
                in_comment = True
            if in_comment and "-->" in line:
                start_trim = i + 1
                break
        while start_trim < len(lines) and not lines[start_trim].strip():
            start_trim += 1
        lines = lines[start_trim:]
        offset += start_trim

    h1 = fm_title or rel.stem
    h2 = None
    h3 = None
    in_fence = False
    sections: list[tuple[str, int, list[str]]] = []
    cur_title = h1
    cur_start = offset + 1
    cur_lines: list[str] = []

    def flush() -> None:
        if any(l.strip() for l in cur_lines):
            sections.append((cur_title, cur_start, list(cur_lines)))

    for idx, line in enumerate(lines):
        stripped = line.strip()
        if stripped.startswith("```") or stripped.startswith("~~~"):
            in_fence = not in_fence
            cur_lines.append(line)
            continue

        if not in_fence:
            m = re.match(r"^(#{1,3})\s+(.+?)\s*$", line)
            if m:
                flush()
                level = len(m.group(1))
                heading = m.group(2).strip()
                if level == 1:
                    h1, h2, h3 = heading, None, None
                elif level == 2:
                    h2, h3 = heading, None
                else:
                    h3 = heading
                parts = [p for p in (h1, h2, h3) if p]
                cur_title = " > ".join(parts)
                cur_start = offset + idx + 1
                cur_lines = [line]
                continue

        cur_lines.append(line)
    flush()

    chunks: list[dict] = []
    for s_idx, (title, s_line, s_lines) in enumerate(sections):
        chunks.extend(
            split_large_block(
                category, rel_str, title, s_lines, s_line, ".md", MD_MAX_CHUNK_LINES, 10, s_idx * 100
            )
        )
    return chunks


def chunk_code_or_json(category: str, rel: Path, text: str) -> list[dict]:
    rel_str = rel.as_posix()
    lines = text.splitlines()
    if not lines:
        return []
    title = rel_str
    if rel.name == "component.json":
        try:
            data = json.loads(text)
            comp_id = data.get("id") or rel.parent.parent.name
            comp_name = data.get("name") or comp_id
            title = f"Component manifest: {comp_name} ({comp_id})"
        except Exception:
            pass
    return split_large_block(
        category, rel_str, title, lines, 1, rel.suffix, CODE_CHUNK_LINES, CODE_CHUNK_OVERLAP, 0
    )


def build_sqlite_index(corpus_path: Path, db_path: Path) -> None:
    tmp_path = db_path.with_suffix(".db.tmp")
    if tmp_path.exists():
        tmp_path.unlink()

    conn = sqlite3.connect(tmp_path)
    try:
        conn.execute(
            """
            CREATE TABLE chunks (
                id TEXT PRIMARY KEY,
                category TEXT NOT NULL,
                path TEXT NOT NULL,
                title TEXT NOT NULL,
                start_line INTEGER NOT NULL,
                end_line INTEGER NOT NULL,
                symbols TEXT NOT NULL,
                content TEXT NOT NULL
            )
            """
        )
        conn.execute(
            """
            CREATE VIRTUAL TABLE chunks_fts USING fts5(
                id UNINDEXED,
                category UNINDEXED,
                path,
                title,
                symbols,
                content,
                tokenize = 'porter unicode61'
            )
            """
        )
        with corpus_path.open("r", encoding="utf-8") as fh:
            rows = [json.loads(line) for line in fh if line.strip()]
        conn.executemany(
            """
            INSERT INTO chunks (id, category, path, title, start_line, end_line, symbols, content)
            VALUES (:id, :category, :path, :title, :start_line, :end_line, :symbols, :content)
            """,
            rows,
        )
        conn.executemany(
            """
            INSERT INTO chunks_fts (id, category, path, title, symbols, content)
            VALUES (:id, :category, :path, :title, :symbols, :content)
            """,
            rows,
        )
        conn.commit()
    finally:
        conn.close()

    tmp_path.replace(db_path)


def main() -> int:
    parser = argparse.ArgumentParser(description="Index a local BamboUI repo into docs/bamboui/")
    parser.add_argument("--source", type=Path, help="Path to local Scrakk-Team/bamboui clone")
    parser.add_argument(
        "--out",
        type=Path,
        default=Path(__file__).resolve().parent,
        help="Output directory (defaults to docs/bamboui/)",
    )
    args = parser.parse_args()

    out_dir: Path = args.out.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    source: Path = (args.source or detect_default_source(out_dir)).resolve()

    if not source.is_dir():
        raise SystemExit(f"ERROR: BamboUI source checkout not found at {source}")

    files = collect_files(source)
    all_chunks: list[dict] = []
    cat_files: Counter[str] = Counter()
    cat_chunks: Counter[str] = Counter()

    for category, rel in files:
        abs_path = source / rel
        if abs_path.suffix not in TEXT_EXTENSIONS:
            continue
        try:
            text = abs_path.read_text(encoding="utf-8")
        except (UnicodeDecodeError, OSError):
            continue

        if rel.suffix == ".md":
            chunks = chunk_markdown(category, rel, text)
        else:
            chunks = chunk_code_or_json(category, rel, text)

        if chunks:
            cat_files[category] += 1
            cat_chunks[category] += len(chunks)
            all_chunks.extend(chunks)

    corpus_path = out_dir / "corpus.jsonl"
    with corpus_path.open("w", encoding="utf-8") as fh:
        for chunk in all_chunks:
            fh.write(json.dumps(chunk, ensure_ascii=False) + "\n")

    commit_sha = get_commit_sha(source)
    manifest = {
        "repo_url": REPO_URL,
        "commit_sha": commit_sha,
        "indexed_at": dt.datetime.now(dt.timezone.utc).replace(microsecond=0).isoformat(),
        "total_files": sum(cat_files.values()),
        "total_chunks": len(all_chunks),
        "categories": {
            cat: {"files": cat_files[cat], "chunks": cat_chunks[cat]}
            for cat in sorted(set(cat_files) | set(cat_chunks))
        },
    }
    manifest_path = out_dir / "manifest.json"
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")

    db_path = out_dir / "index.db"
    build_sqlite_index(corpus_path, db_path)

    print(
        f"Indexed {manifest['total_files']} files -> {manifest['total_chunks']} chunks "
        f"(commit {commit_sha[:12]})"
    )
    print(f"Wrote {corpus_path}, {manifest_path}, {db_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
