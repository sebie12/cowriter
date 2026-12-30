#!/usr/bin/env python3
"""BM25 retrieval CLI for the BamboUI documentation & API registry.

Usage:
  python3 docs/bamboui/query.py search "<query>" [--category docs|headers|components|examples|build] [--top 8] [--full]
  python3 docs/bamboui/query.py get <chunk_id_or_path>
  python3 docs/bamboui/query.py list [--category <cat>]
  python3 docs/bamboui/query.py stats

Automatically builds docs/bamboui/index.db from corpus.jsonl if missing or stale.
Uses only the Python 3 standard library.
"""

from __future__ import annotations

import argparse
import json
import re
import sqlite3
from collections import defaultdict
from pathlib import Path

BASE_DIR = Path(__file__).resolve().parent
CORPUS_PATH = BASE_DIR / "corpus.jsonl"
MANIFEST_PATH = BASE_DIR / "manifest.json"
DB_PATH = BASE_DIR / "index.db"

TOKEN_RE = re.compile(r"[A-Za-z0-9_]+")
FTS_KEYWORDS = {"AND", "OR", "NOT", "NEAR"}


def rebuild_db() -> None:
    if not CORPUS_PATH.is_file():
        raise SystemExit(
            f"ERROR: {CORPUS_PATH} not found. Run docs/bamboui/sync.sh to populate it."
        )
    tmp_path = DB_PATH.with_suffix(".db.tmp")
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
        with CORPUS_PATH.open("r", encoding="utf-8") as fh:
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
    tmp_path.replace(DB_PATH)


def open_db() -> sqlite3.Connection:
    needs_build = not DB_PATH.is_file()
    if not needs_build and CORPUS_PATH.is_file():
        needs_build = CORPUS_PATH.stat().st_mtime > DB_PATH.stat().st_mtime
    if needs_build:
        rebuild_db()
    conn = sqlite3.connect(DB_PATH)
    conn.row_factory = sqlite3.Row
    return conn


def build_fts_query(raw: str, join_op: str = "AND") -> str:
    """Convert arbitrary user/C++ queries into safe FTS5 MATCH expressions."""
    tokens = [t for t in TOKEN_RE.findall(raw) if t]
    if not tokens:
        return ""
    quoted = [f'"{t}"' for t in tokens if t.upper() not in FTS_KEYWORDS]
    if not quoted:
        quoted = [f'"{t}"' for t in tokens]
    return f" {join_op} ".join(quoted)


def cmd_search(args: argparse.Namespace) -> int:
    conn = open_db()
    try:
        fts_and = build_fts_query(args.query, "AND")
        if not fts_and:
            print("No searchable terms in query.")
            return 1

        def run_query(expr: str) -> list[sqlite3.Row]:
            params: list[object] = [expr]
            where_cat = ""
            if args.category:
                where_cat = "AND c.category = ?"
                params.append(args.category)
            params.append(args.top)
            sql = f"""
                SELECT
                    c.id,
                    c.category,
                    c.path,
                    c.title,
                    c.start_line,
                    c.end_line,
                    c.symbols,
                    c.content,
                    bm25(chunks_fts, 0.0, 0.0, 3.0, 6.0, 5.0, 1.0) AS score,
                    snippet(chunks_fts, 5, '[', ']', ' ... ', 28) AS snip
                FROM chunks_fts
                JOIN chunks c ON c.id = chunks_fts.id
                WHERE chunks_fts MATCH ? {where_cat}
                ORDER BY score
                LIMIT ?
            """
            return conn.execute(sql, params).fetchall()

        rows = run_query(fts_and)
        used_fallback = False
        if not rows:
            fts_or = build_fts_query(args.query, "OR")
            if fts_or != fts_and:
                rows = run_query(fts_or)
                used_fallback = bool(rows)

        if not rows:
            print(f"No matches for: {args.query}")
            return 0

        if used_fallback:
            print("(relaxed to OR match)")
        for i, r in enumerate(rows, 1):
            print(
                f"{i}. [{r['id']}] ({r['category']}) {r['path']}:{r['start_line']}-{r['end_line']}"
            )
            print(f"   Title: {r['title']}")
            if r["symbols"]:
                syms = r["symbols"].split()[:12]
                print(f"   Symbols: {', '.join(syms)}")
            if args.full:
                print("--- content ---")
                print(r["content"])
                print("---------------")
            else:
                snip = " ".join(str(r["snip"]).split())
                print(f"   {snip}")
            print()
        return 0
    finally:
        conn.close()


def cmd_get(args: argparse.Namespace) -> int:
    conn = open_db()
    try:
        rows = conn.execute(
            "SELECT * FROM chunks WHERE id = ? ORDER BY start_line",
            (args.target,),
        ).fetchall()
        if not rows:
            rows = conn.execute(
                "SELECT * FROM chunks WHERE path = ? ORDER BY start_line",
                (args.target,),
            ).fetchall()
        if not rows:
            rows = conn.execute(
                "SELECT * FROM chunks WHERE path LIKE ? ORDER BY path, start_line",
                (f"%{args.target}%",),
            ).fetchall()
        if not rows:
            print(f"Not found: {args.target}")
            return 1
        for r in rows:
            print(
                f"=== [{r['id']}] ({r['category']}) {r['path']}:{r['start_line']}-{r['end_line']} ==="
            )
            print(f"Title: {r['title']}")
            if r["symbols"]:
                print(f"Symbols: {r['symbols']}")
            print()
            print(r["content"])
            print()
        return 0
    finally:
        conn.close()


def cmd_list(args: argparse.Namespace) -> int:
    conn = open_db()
    try:
        if args.category:
            rows = conn.execute(
                """
                SELECT category, path, COUNT(*) AS n_chunks, MIN(id) AS first_id
                FROM chunks WHERE category = ?
                GROUP BY category, path
                ORDER BY category, path
                """,
                (args.category,),
            ).fetchall()
        else:
            rows = conn.execute(
                """
                SELECT category, path, COUNT(*) AS n_chunks, MIN(id) AS first_id
                FROM chunks
                GROUP BY category, path
                ORDER BY category, path
                """
            ).fetchall()

        grouped: dict[str, list[sqlite3.Row]] = defaultdict(list)
        for r in rows:
            grouped[r["category"]].append(r)

        for cat in sorted(grouped):
            print(f"[{cat}] ({len(grouped[cat])} files)")
            for r in grouped[cat]:
                print(f"  {r['path']}  ({r['n_chunks']} chunks, e.g. {r['first_id']})")
            print()
        return 0
    finally:
        conn.close()


def cmd_stats(_: argparse.Namespace) -> int:
    if not MANIFEST_PATH.is_file():
        print("manifest.json not found.")
        return 1
    data = json.loads(MANIFEST_PATH.read_text(encoding="utf-8"))
    print(f"Repository : {data.get('repo_url')}")
    print(f"Pinned SHA : {data.get('commit_sha')}")
    print(f"Indexed at : {data.get('indexed_at')}")
    print(f"Totals     : {data.get('total_files')} files, {data.get('total_chunks')} chunks")
    print("Categories :")
    for cat, info in data.get("categories", {}).items():
        print(f"  - {cat:<12}: {info['files']:>4} files, {info['chunks']:>5} chunks")
    print(f"Index DB   : {'present' if DB_PATH.is_file() else 'will auto-build on next query'}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="Query the BamboUI documentation registry")
    sub = parser.add_subparsers(dest="command", required=True)

    p_search = sub.add_parser("search", help="BM25 full-text search across BamboUI docs/API")
    p_search.add_argument("query", help="Search query string")
    p_search.add_argument(
        "--category",
        choices=["docs", "headers", "components", "examples", "build"],
        help="Filter results to a single category",
    )
    p_search.add_argument("--top", type=int, default=8, help="Max results (default: 8)")
    p_search.add_argument("--full", action="store_true", help="Print full chunk contents")
    p_search.set_defaults(func=cmd_search)

    p_get = sub.add_parser("get", help="Print full chunk(s) by chunk id or relative path")
    p_get.add_argument("target", help="Chunk ID (e.g. doc-1234abcd56) or path substring")
    p_get.set_defaults(func=cmd_get)

    p_list = sub.add_parser("list", help="List indexed files grouped by category")
    p_list.add_argument(
        "--category",
        choices=["docs", "headers", "components", "examples", "build"],
        help="Filter listing to a single category",
    )
    p_list.set_defaults(func=cmd_list)

    p_stats = sub.add_parser("stats", help="Show registry manifest metadata and counts")
    p_stats.set_defaults(func=cmd_stats)

    args = parser.parse_args()
    return args.func(args)


if __name__ == "__main__":
    raise SystemExit(main())
