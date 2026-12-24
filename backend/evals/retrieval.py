"""Retrieval eval: does document search put the evidence for file QA questions near the top?

    python -m backend.evals.runner retrieval [--extraction layout-ocr] [--scope pooled] [--language pt]

No chat model is involved. Each fixture's source file (its manifest's ``essay_file``: a PDF or
the main .tex) is extracted the way the app does after an upload, chunked, and indexed. Every
answerable ``file_qa`` question is then searched with its own wording, and the example is
found at rank r when the r-th chunk contains one of its evidence quotes.

- Extraction methods: ``layout-ocr`` (layout model + PaddleOCR-VL in Ollama for tables,
  formulas and scans) and ``text-layer`` (each PDF page's text layer, the app's fallback).
  Results are cached per method and source file under ``runs/retrieval-cache/``, so the slow OCR
  pass runs once.
- Scopes: ``pooled`` searches every fixture's chunks together, like a project with many
  sources; ``project`` searches only the example's own document.
- Evidence is matched loosely (folded word 4-grams, ``MATCH_COVERAGE`` of them), since
  extraction changes punctuation, hyphenation and table layout. ``in_text`` reports whether the
  evidence survived extraction at all, separating extraction losses from ranking losses.
"""

import functools
import hashlib
import json
import re
import time
from collections import defaultdict
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Callable, Iterable

import numpy as np

from backend.documents.chunking import chunk_markdown
from backend.documents.embeddings import document_input, normalized_matrix, query_input
from backend.documents.extract import METHOD_LAYOUT_OCR, METHOD_TEXT_LAYER, extract_document
from backend.documents.search import build_index, normalize
from backend.documents.tex_text import flatten_math
from backend.evals import datasets as ds
from backend.evals.prepare_projects import REPO_ROOT, TEXT_DIR

RUNS_DIR = Path(__file__).resolve().parent / "runs"
CACHE_DIR = RUNS_DIR / "retrieval-cache"
EXTRACTIONS = (METHOD_LAYOUT_OCR, METHOD_TEXT_LAYER)
SCOPES = ("pooled", "project")
CUTOFFS = (1, 5, 10)
# Progress lines show up live even when stdout goes to a file.
log_line = functools.partial(print, flush=True)
DEPTH = max(CUTOFFS)
SHINGLE = 4
MATCH_COVERAGE = 0.6
# Bump a format's version when its extraction changes, so its cached text is redone.
EXTRACTOR_VERSIONS = {"pdf": 3, "tex": 3, "docx": 2, "md": 2, "txt": 2}

_WORD = re.compile(r"\w+")


# ---------------------------------------------------------------- evidence matching


def words(text: str) -> list[str]:
    return _WORD.findall(normalize(flatten_math(text)))


@dataclass(frozen=True)
class Passage:
    """A text's folded words, for evidence matching."""

    joined: str
    shingles: frozenset

    @classmethod
    def of(cls, text: str) -> "Passage":
        found = words(text)
        return cls(
            joined=f" {' '.join(found)} ",
            shingles=frozenset(tuple(found[i:i + SHINGLE]) for i in range(len(found) - SHINGLE + 1)),
        )


def contains(passage: Passage, evidence: str) -> bool:
    """Whether the passage holds the evidence, allowing for extraction differences."""
    found = words(evidence)
    if not found:
        return False
    if len(found) < SHINGLE * 2:
        if f" {' '.join(found)} " in passage.joined:
            return True
        if len(found) < SHINGLE:
            return False
    wanted = {tuple(found[i:i + SHINGLE]) for i in range(len(found) - SHINGLE + 1)}
    return len(wanted & passage.shingles) / len(wanted) >= MATCH_COVERAGE


# ---------------------------------------------------------------- corpus


@dataclass
class Source:
    project: str
    path: Path
    language: str

    @property
    def kind(self) -> str:
        return self.path.suffix.lower().lstrip(".")


def fixture_sources(projects: Iterable[str]) -> list[Source]:
    sources = []
    for project in sorted(set(projects)):
        manifest_path = TEXT_DIR / f"{project}.json"
        if not manifest_path.exists():
            raise FileNotFoundError(
                f"Fixture {project} is not prepared; run python -m backend.evals.prepare_projects"
            )
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        path = REPO_ROOT / manifest["path"] / manifest["essay_file"]
        if not path.is_file():
            raise FileNotFoundError(f"Fixture file {path} is missing; run prepare_projects")
        sources.append(Source(project, path, manifest.get("language", "")))
    return sources


@dataclass
class Extracted:
    text: str
    page_starts: list[int]
    method: str
    seconds: float
    pages: int
    table_layers: list = field(default_factory=list)


def _sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def extract_cached(
    source: Source,
    method: str,
    *,
    cache_dir: Path,
    tools: Callable[[], tuple[Any, Any]],
    refresh: bool = False,
    log: Callable[[str], None] = log_line,
) -> Extracted:
    """The source's text by `method`, from the cache when the file and extractor are unchanged."""
    cache_path = cache_dir / method / f"{source.project}.json"
    key = {"sha256": _sha256(source.path), "extractor_version": EXTRACTOR_VERSIONS.get(source.kind, 1)}
    if cache_path.exists() and not refresh:
        cached = json.loads(cache_path.read_text(encoding="utf-8"))
        if cached.get("key") == key:
            return Extracted(**cached["extracted"])
    layout, vision = tools() if method == METHOD_LAYOUT_OCR and source.kind == "pdf" else (None, None)
    started = time.perf_counter()
    result = extract_document(source.path, source.kind, layout=layout, vision=vision)
    extracted = Extracted(
        text=result.text,
        page_starts=result.page_starts,
        method=result.method,
        seconds=round(time.perf_counter() - started, 2),
        pages=result.page_count,
        table_layers=[list(layer) for layer in result.table_layers],
    )
    if method == METHOD_LAYOUT_OCR and source.kind == "pdf" and result.method != METHOD_LAYOUT_OCR:
        log(f"  warning: {source.project} was extracted as {result.method}, not {method}")
    cache_path.parent.mkdir(parents=True, exist_ok=True)
    cache_path.write_text(
        json.dumps({"key": key, "extracted": extracted.__dict__}, ensure_ascii=False),
        encoding="utf-8",
    )
    log(f"  {method} {source.project}: {extracted.pages} pages in {extracted.seconds:.0f}s")
    return extracted


# ---------------------------------------------------------------- index and search


@dataclass
class Corpus:
    """Every source's chunks in one BM25 index; a source's document id is its position."""

    sources: list[Source]
    extracted: list[Extracted]
    index: Any = None
    passages: list[Passage] = field(default_factory=list)
    documents: list[Passage] = field(default_factory=list)
    chunk_documents: Any = None  # numpy array: each chunk's document id
    # Per embedding model: chunk vectors (rows match index.rows) and question vectors.
    vectors: dict[str, Any] = field(default_factory=dict)
    query_vectors: dict[str, dict[str, Any]] = field(default_factory=dict)

    @classmethod
    def build(cls, sources: list[Source], extracted: list[Extracted]) -> "Corpus":
        corpus = cls(sources, extracted)
        rows = []
        for document_id, item in enumerate(extracted):
            layers = [tuple(layer) for layer in item.table_layers]
            for chunk in chunk_markdown(item.text, item.page_starts, layers):
                rows.append((len(rows), document_id, chunk.kind, chunk.text,
                             chunk.page_start, chunk.page_end, chunk.char_start, chunk.search_text))
        corpus.index = build_index(rows)
        corpus.chunk_documents = np.array([row[1] for row in rows], dtype=np.int64)
        # Evidence counts as found in what search reads: the text plus any table text layer.
        corpus.passages = [Passage.of(f"{row[3]}\n{row[7]}" if row[7] else row[3]) for row in rows]
        corpus.documents = [
            Passage.of("\n".join([item.text, *(layer[2] for layer in item.table_layers)]))
            for item in extracted
        ]
        return corpus

    def document_id(self, project: str) -> int:
        return next(i for i, source in enumerate(self.sources) if source.project == project)


def bm25(corpus: Corpus, query: str, document_id: int | None, limit: int = DEPTH) -> list[int]:
    ranked, _exact, _terms, _phrases = corpus.index.rank(query, document_id=document_id, limit=limit)
    return [position for position, _score in ranked]


def semantic(corpus: Corpus, model: str, query: str, document_id: int | None, limit: int = DEPTH) -> list[int]:
    scores = corpus.vectors[model] @ corpus.query_vectors[model][query]
    if document_id is not None:
        scores = np.where(corpus.chunk_documents == document_id, scores, -np.inf)
    order = np.argsort(-scores, kind="stable")[:limit]
    return [int(position) for position in order if np.isfinite(scores[position])]


RRF_K = 60
FUSION_DEPTH = 50


def hybrid(corpus: Corpus, model: str, query: str, document_id: int | None, limit: int = DEPTH) -> list[int]:
    """Reciprocal rank fusion of BM25 and semantic rankings."""
    fused: dict[int, float] = defaultdict(float)
    for ranked in (
        bm25(corpus, query, document_id, FUSION_DEPTH),
        semantic(corpus, model, query, document_id, FUSION_DEPTH),
    ):
        for rank, position in enumerate(ranked, start=1):
            fused[position] += 1 / (RRF_K + rank)
    return sorted(fused, key=lambda position: (-fused[position], position))[:limit]


# Rankers that need an embedding model are named "<ranker>:<model>" in configs.
RANKERS = ("bm25", "semantic", "hybrid")


def ranked_chunks(corpus: Corpus, ranker: str, query: str, document_id: int | None) -> list[int]:
    name, _, model = ranker.partition(":")
    if name == "bm25":
        return bm25(corpus, query, document_id)
    if name == "semantic":
        return semantic(corpus, model, query, document_id)
    if name == "hybrid":
        return hybrid(corpus, model, query, document_id)
    raise ValueError(f"Unknown ranker {ranker}")


def evaluate(corpus: Corpus, example: dict[str, Any], scope: str, ranker: str) -> dict[str, Any]:
    evidence = example["expected"]["evidence"]
    document_id = corpus.document_id(example["project"])
    in_text = any(contains(corpus.documents[document_id], quote) for quote in evidence)
    ranked = ranked_chunks(
        corpus, ranker, example["input"]["question"], document_id if scope == "project" else None
    )
    rank = next(
        (
            position + 1
            for position, chunk in enumerate(ranked)
            if corpus.index.rows[chunk][1] == document_id
            and any(contains(corpus.passages[chunk], quote) for quote in evidence)
        ),
        None,
    )
    top = corpus.index.rows[ranked[0]] if ranked else None
    return {
        "id": example["id"],
        "project": example["project"],
        "language": example["language"],
        "source": corpus.sources[document_id].kind,
        "tags": example.get("tags") or [],
        "in_text": in_text,
        "rank": rank,
        "top": {
            "project": corpus.sources[top[1]].project,
            "kind": top[2],
            "pages": [top[4], top[5]],
        } if top else None,
    }


# ---------------------------------------------------------------- embeddings

EMBED_BATCH = 32


def embed_corpus(
    corpus: Corpus,
    model: str,
    questions: list[str],
    *,
    embed: Callable[[str, list[str]], list[list[float]]],
    extraction: str,
    cache_dir: Path,
    log: Callable[[str], None] = log_line,
) -> None:
    """Fill corpus.vectors[model] and corpus.query_vectors[model], with chunk vectors cached."""
    folder = cache_dir / "embeddings" / re.sub(r"[^\w.-]+", "_", model) / extraction
    blocks = []
    for document_id, source in enumerate(corpus.sources):
        positions = np.flatnonzero(corpus.chunk_documents == document_id)
        inputs = [document_input(model, corpus.index.rows[i][3], source.path.name) for i in positions]
        key = hashlib.sha256("\0".join(inputs).encode("utf-8")).hexdigest()
        cache_path = folder / f"{source.project}.npy"
        key_path = folder / f"{source.project}.key"
        if cache_path.exists() and key_path.exists() and key_path.read_text() == key:
            blocks.append(np.load(cache_path))
            continue
        started = time.perf_counter()
        vectors = [
            vector
            for start in range(0, len(inputs), EMBED_BATCH)
            for vector in embed(model, inputs[start:start + EMBED_BATCH])
        ]
        matrix = normalized_matrix(vectors)
        folder.mkdir(parents=True, exist_ok=True)
        np.save(cache_path, matrix)
        key_path.write_text(key)
        log(f"  {model} {source.project}: {len(inputs)} chunks in {time.perf_counter() - started:.0f}s")
        blocks.append(matrix)
    corpus.vectors[model] = np.vstack(blocks)
    unique = list(dict.fromkeys(questions))
    query_matrix = normalized_matrix([
        vector
        for start in range(0, len(unique), EMBED_BATCH)
        for vector in embed(model, [query_input(model, q) for q in unique[start:start + EMBED_BATCH]])
    ])
    corpus.query_vectors[model] = dict(zip(unique, query_matrix))


# ---------------------------------------------------------------- metrics


def metrics(results: list[dict[str, Any]]) -> dict[str, Any]:
    count = len(results)
    if not count:
        return {"n": 0}
    ranks = [result["rank"] for result in results]
    summary = {
        "n": count,
        "in_text": sum(result["in_text"] for result in results) / count,
        **{f"recall@{k}": sum(rank is not None and rank <= k for rank in ranks) / count for k in CUTOFFS},
        f"mrr@{DEPTH}": sum(1 / rank for rank in ranks if rank) / count,
    }
    return summary


def groups(results: list[dict[str, Any]]) -> dict[str, list[dict[str, Any]]]:
    grouped: dict[str, list[dict[str, Any]]] = defaultdict(list)
    for result in results:
        grouped["all"].append(result)
        grouped[f"lang:{result['language']}"].append(result)
        grouped[f"source:{result['source']}"].append(result)
        for tag in result["tags"] or ["none"]:
            grouped[f"tag:{tag}"].append(result)
    return dict(grouped)


def format_report(summary: dict[str, Any]) -> str:
    header = ["extraction", "scope", "ranker", "group", "n", "in_text",
              *(f"R@{k}" for k in CUTOFFS), f"MRR@{DEPTH}"]
    rows = []
    for config in summary["configs"]:
        for group, values in config["groups"].items():
            if not values.get("n"):
                continue
            rows.append([
                config["extraction"], config["scope"], config["ranker"], group, str(values["n"]),
                f"{values['in_text']:.0%}",
                *(f"{values[f'recall@{k}']:.0%}" for k in CUTOFFS),
                f"{values[f'mrr@{DEPTH}']:.2f}",
            ])
    widths = [max(len(row[i]) for row in [header, *rows]) for i in range(len(header))]
    lines = ["  ".join(cell.ljust(width) for cell, width in zip(header, widths))]
    lines.append("  ".join("-" * width for width in widths))
    previous = None
    for row in rows:
        if previous is not None and row[:3] != previous:
            lines.append("")
        lines.append("  ".join(cell.ljust(width) for cell, width in zip(row, widths)))
        previous = row[:3]
    extraction = summary.get("extraction_stats") or {}
    for method, stats in extraction.items():
        if stats.get("pdf_pages"):
            lines.append(
                f"\n{method}: {stats['pdf_pages']} PDF pages, "
                f"{stats['pdf_seconds'] / stats['pdf_pages']:.1f} s/page when extracted"
            )
    return "\n".join(lines)


# ---------------------------------------------------------------- run


def select(examples: list[dict[str, Any]], *, language: str | None, ids: list[str] | None) -> list[dict[str, Any]]:
    chosen = [
        example for example in examples
        if example["expected"].get("answerable") and example["expected"].get("evidence")
    ]
    if language:
        chosen = [example for example in chosen if example["language"] == language]
    if ids:
        wanted = set(ids)
        chosen = [example for example in chosen if example["id"] in wanted]
    return chosen


def run(
    *,
    extractions: list[str],
    scopes: list[str],
    rankers: list[str],
    run_dir: Path,
    ollama_url: str,
    embed_models: list[str] | None = None,
    language: str | None = None,
    ids: list[str] | None = None,
    validated_only: bool = False,
    refresh: bool = False,
    cache_dir: Path = CACHE_DIR,
    log: Callable[[str], None] = log_line,
) -> dict[str, Any]:
    embed_models = embed_models or []
    if any(ranker != "bm25" for ranker in rankers) and not embed_models:
        raise ValueError("The semantic and hybrid rankers need --embed-model.")
    configured = [
        name for ranker in rankers
        for name in ([ranker] if ranker == "bm25" else [f"{ranker}:{model}" for model in embed_models])
    ]
    statuses = (ds.VALIDATED,) if validated_only else (ds.VALIDATED, ds.UNVALIDATED)
    examples = select(ds.load_dataset("file_qa", statuses), language=language, ids=ids)
    if not examples:
        raise ValueError("No answerable file QA examples match.")
    # Pooled search always indexes every fixture with questions, so filters don't shrink it.
    all_projects = {example["project"] for example in ds.load_dataset("file_qa", statuses)}
    sources = fixture_sources(all_projects)

    tools_state: dict[str, Any] = {}

    def tools():
        if not tools_state:
            from backend.documents.layout import LayoutClient
            from backend.documents.vision import VisionRecognizer

            vision = VisionRecognizer(ollama_url)
            if not vision.available():
                raise RuntimeError(
                    f"The OCR model {vision.model} is not available at {ollama_url}; "
                    f"pull it with `ollama pull {vision.model}` or use --extraction text-layer."
                )
            tools_state["layout"] = LayoutClient()
            tools_state["vision"] = vision
        return tools_state["layout"], tools_state["vision"]

    def embed(model: str, texts: list[str]) -> list[list[float]]:
        from backend.auth.providers.Ollama import OllamaProvider
        from backend.llm import ProviderConfig

        return OllamaProvider().embed(ProviderConfig(endpoint_url=ollama_url), model, texts)

    summary: dict[str, Any] = {
        "examples": len(examples),
        "embed_models": embed_models,
        "documents": len(sources),
        "filters": {"language": language, "ids": ids, "validated_only": validated_only},
        "match": {"shingle": SHINGLE, "coverage": MATCH_COVERAGE},
        "configs": [],
        "extraction_stats": {},
    }
    details: list[dict[str, Any]] = []
    try:
        for extraction in extractions:
            log(f"Extracting {len(sources)} documents ({extraction})…")
            extracted = [
                extract_cached(source, extraction, cache_dir=cache_dir, tools=tools, refresh=refresh, log=log)
                for source in sources
            ]
            pdfs = [item for source, item in zip(sources, extracted) if source.kind == "pdf"]
            summary["extraction_stats"][extraction] = {
                "pdf_pages": sum(item.pages for item in pdfs),
                "pdf_seconds": sum(item.seconds for item in pdfs),
                "methods": sorted({item.method for item in extracted}),
            }
            corpus = Corpus.build(sources, extracted)
            log(f"Indexed {len(corpus.index.rows)} chunks.")
            if any(ranker != "bm25" for ranker in rankers):
                questions = [example["input"]["question"] for example in examples]
                for model in embed_models:
                    log(f"Embedding with {model}…")
                    embed_corpus(corpus, model, questions, embed=embed, extraction=extraction,
                                 cache_dir=cache_dir, log=log)
            for scope in scopes:
                for ranker in configured:
                    results = [evaluate(corpus, example, scope, ranker) for example in examples]
                    for result in results:
                        details.append({"extraction": extraction, "scope": scope, "ranker": ranker, **result})
                    summary["configs"].append({
                        "extraction": extraction,
                        "scope": scope,
                        "ranker": ranker,
                        "chunks": len(corpus.index.rows),
                        "groups": {name: metrics(items) for name, items in sorted(groups(results).items())},
                    })
    finally:
        layout = tools_state.get("layout")
        if layout is not None:
            layout.close()

    run_dir.mkdir(parents=True, exist_ok=True)
    (run_dir / "retrieval.json").write_text(json.dumps(summary, indent=2, ensure_ascii=False), encoding="utf-8")
    with (run_dir / "retrieval_results.jsonl").open("w", encoding="utf-8") as handle:
        for detail in details:
            handle.write(json.dumps(detail, ensure_ascii=False) + "\n")
    return summary
