"""Seed a demo project whose chat shows every kind of source card.

    backend/.venv/bin/python -m backend.evals.demo_project [--replace] [--no-embed]

Uploads four eval fixture papers (a Portuguese survey with tables, an astronomy paper with
math in its tables, a genetics paper with display formulas, and a LaTeX paper whose math
pandoc wrote as Unicode) to a new project in the app database, indexes them from the
retrieval eval's extraction cache, and records a conversation in which the document tools
really ran against them: tables, inline and display math, folded long passages, extra
results, an empty search, a keyword fallback note, and a document read that continues.
The assistant replies are written by hand around the real tool output.

Needs the eval fixtures (`python -m backend.evals.prepare_projects`); a fixture missing from
the extraction cache is extracted once, which runs OCR for PDFs.
"""

import argparse
import sys
from pathlib import Path
from typing import Any

TITLE = "Demo: sources in chat"
FIXTURES = (
    "pt-ensino-distancia-covid",
    "en-gaia-giant-planet-coplanarity",
    "en-dominance-diploid-populations",
    "0806.1256",
)
EMBED_MODEL = "qwen3-embedding:0.6b"
# What the chat budget would give a small local model's read_document call.
READ_CHARS = 2400


def _cached_extractor(sources: list[Any]):
    from backend.documents.extract import METHOD_LAYOUT_OCR, Extraction
    from backend.evals import retrieval

    by_hash = {retrieval._sha256(source.path): source for source in sources}
    tools_state: dict[str, Any] = {}

    def tools():
        if not tools_state:
            from backend.documents.layout import LayoutClient
            from backend.documents.vision import DEFAULT_OLLAMA_URL, VisionRecognizer

            tools_state["tools"] = (LayoutClient(), VisionRecognizer(DEFAULT_OLLAMA_URL))
        return tools_state["tools"]

    def extract(path, _extension, **_kwargs) -> Extraction:
        source = by_hash[retrieval._sha256(Path(path))]
        cached = retrieval.extract_cached(source, METHOD_LAYOUT_OCR, cache_dir=retrieval.CACHE_DIR, tools=tools)
        return Extraction(
            text=cached.text, page_starts=cached.page_starts, method=cached.method,
            table_layers=[tuple(layer) for layer in cached.table_layers],
        )

    return extract


def _delete_existing(app, replace: bool) -> None:
    from backend.database import Project, db

    existing = Project.query.filter_by(name=TITLE).first()
    if existing is None:
        return
    if not replace:
        raise SystemExit(f"A project named {TITLE!r} already exists; rerun with --replace.")
    project_id = existing.id
    db.session.delete(existing)
    db.session.commit()
    app.extensions["document_store"].delete_project(project_id)


def _create_project(app) -> tuple[int, dict[str, int]]:
    from backend.database import Document, Project, db
    from backend.documents.indexer import DocumentIndexer
    from backend.evals import retrieval
    from backend.services.project_settings import DEFAULT_SETTINGS, parse_settings, render_description

    settings = parse_settings(dict(DEFAULT_SETTINGS))
    project = Project(name=TITLE, settings=settings, description=render_description(settings))
    db.session.add(project)
    db.session.commit()

    store = app.extensions["document_store"]
    sources = retrieval.fixture_sources(FIXTURES)
    indexer = DocumentIndexer(app, store, extractor=_cached_extractor(sources))
    document_ids: dict[str, int] = {}
    for source in sources:
        with source.path.open("rb") as stream:
            stored = store.save(project.id, stream, f"{source.project}{source.path.suffix}")
        document = Document(
            project_id=project.id, filename=stored.filename, stored_name=stored.stored_name,
            extension=stored.extension, content_type=stored.content_type,
            size_bytes=stored.size_bytes, sha256=stored.sha256,
        )
        db.session.add(document)
        db.session.commit()
        print(f"Indexing {stored.filename}…", flush=True)
        indexer.index_document(document.id)
        document_ids[source.project] = document.id
    return project.id, document_ids


def _turn_on_embeddings(app, project_id: int) -> bool:
    """Embed with the first connection that has EMBED_MODEL; False when none has it."""
    from backend.database import Project, ProviderConnection, db

    chat_service = app.extensions["chat_service"]
    for connection in ProviderConnection.query.filter_by(status="connected"):
        try:
            _provider, models = chat_service.list_embedding_models(connection.id)
        except Exception:
            continue
        model = next((name for name in models if name.startswith(EMBED_MODEL)), None)
        if model is None:
            continue
        project = db.session.get(Project, project_id)
        project.embedding_connection_id, project.embedding_model = connection.id, model
        db.session.commit()
        print(f"Embedding with {model}…", flush=True)
        embedding = app.extensions["embedding_indexer"]
        embedding.embed_project(project_id)
        return embedding.status(project_id)["state"] == "ready"
    return False


class Conversation:
    """Records messages and tool calls the way the chat route and tool loop do."""

    def __init__(self, app, project_id: int):
        from backend.services.chat_history import ChatHistoryService
        from backend.services.conversation_service import ConversationService
        from backend.services.tool_service import ToolCallService

        self.project_id = project_id
        self.history = ChatHistoryService()
        self.calls = ToolCallService()
        self.conversation_id = ConversationService().get_or_create_for_project(project_id).id
        self.tools = {tool.definition.name: tool for tool in app.extensions["chat_service"].local_tools}
        self.count = 0
        self.provider, self.model = "ollama", "qwen3.5:4b"

    def use(self, model: str) -> None:
        """The model that answers from here on (the chat statistics group by it)."""
        self.model = model

    def usage(self, *rounds: tuple[int, int]) -> None:
        """Record a turn's model calls, one (prompt, completion) token pair per round."""
        for prompt, completion in rounds:
            self.history.add_model_call(self.project_id, self.provider, self.model, prompt, completion)

    def say(self, role: str, content: str) -> None:
        self.history.add_message(self.project_id, role, content)

    def call(self, name: str, arguments: dict[str, Any], *, run_as: str | None = None,
             budget: int | None = None, note: str | None = None) -> dict[str, Any]:
        """Run a document tool for real and record it; `run_as` runs another tool's code."""
        self.count += 1
        record = self.calls.start_tool_call(
            conversation_id=self.conversation_id, provider_call_id=f"demo-{self.count}",
            tool_name=name, input_data=arguments, provider=self.provider, model=self.model,
        )
        self.calls.mark_tool_call_running(record.id)
        run_arguments = {**arguments, **({"max_chars": budget} if budget else {})}
        if run_as == "find_in_documents" and "query" in run_arguments:
            run_arguments["text"] = run_arguments.pop("query")
        output = self.tools[run_as or name].run(self.project_id, run_arguments)
        if note:
            output = {**output, "note": note}
        self.calls.complete_tool_call(record.id, output_data=output)
        return output


def _pages(output: dict[str, Any], filename_start: str, fallback: str = "?") -> str:
    """The page label of the first result from a file, for citing it in the reply."""
    for hit in output.get("results", []):
        if hit["filename"].startswith(filename_start):
            pages = hit["pages"]
            return f"pp. {pages.replace('-', '–')}" if "-" in pages else f"p. {pages}"
    return fallback


def _record_conversation(app, project_id: int, document_ids: dict[str, int], semantic: bool) -> None:
    from backend.database import Document, db

    chat = Conversation(app, project_id)
    survey = "pt-ensino-distancia-covid.pdf"

    chat.say("user", "How did the students in the Portuguese survey get by during remote teaching? "
                     "Which channels did they use, and did they have the equipment?")
    channels = chat.call("find_in_documents", {"text": "alternativas aprendizagem online email"})
    equipment = chat.call("find_in_documents", {"text": "computador próprio internet em casa",
                                                "document_id": document_ids["pt-ensino-distancia-covid"]})
    chat.usage((2140, 61), (3388, 58), (4630, 412))
    chat.say("assistant", f"""Almost everyone had the basics, but far fewer had a good place to study.

**Channels** besides the institution's own platform ({survey}, {_pages(channels, survey)}, Tabela 2):

| Channel | Students |
| --- | ---: |
| Online platforms (Colibri/Zoom, Teams) | 87.7% |
| Institutional platform (Blackboard, Moodle) | 77.0% |
| Email | 65.2% |
| Forums and chats | 23.1% |

**Equipment** ({survey}, {_pages(equipment, survey)}, Tabela 3):

- 96.9% had their own computer; only **52 students (1.9%)** did not.
- 96.0% had internet at home.
- Only **47.7%** said they had adequate conditions at home (space, quiet).""")

    gaia = "en-gaia-giant-planet-coplanarity.pdf"
    chat.say("user", "What orbit did the joint fit find for HD 164604 b?")
    orbit = chat.call("find_in_documents", {"text": "HD 164604 eccentricity period",
                                            "document_id": document_ids["en-gaia-giant-planet-coplanarity"]})
    chat.usage((5120, 49), (6311, 287))
    chat.say("assistant", f"""From Table 1 of the Gaia paper ({gaia}, {_pages(orbit, gaia)}), the joint astrometry and RV fit gives:

- period \\(P_b = 650^{{+2}}_{{-1}}\\) days,
- eccentricity \\(e_b = 0.45 \\pm 0.01\\),
- inclination \\(i_b = 12.2 \\pm 0.4^\\circ\\).

So the orbit is quite eccentric and seen close to face-on, which is why the true mass comes out much larger than \\(M_b \\sin i_b\\).""")

    dominance = "en-dominance-diploid-populations.pdf"
    chat.use("nemotron-3.5-bolt")
    chat.say("user", "Which distribution do they use for the gametes in the dominance paper? Show me the equation.")
    query = {"query": "distribution of gametes as an Ising-like exponential family"}
    if semantic:
        family = chat.call("search_documents", query)
    else:
        family = chat.call(
            "search_documents", query, run_as="find_in_documents",
            note="Searched by keywords instead (semantic search is not set up for this project).",
        )
    chat.usage((6702, 74), (8055, 341))
    chat.say("assistant", f"""Under weak selection they write the gamete distribution as an Ising-like exponential family, to pairwise order ({dominance}, {_pages(family, dominance)}, Eq. 3):

$$
P_t(\\boldsymbol{{s}}) = \\frac{{1}}{{Z_t}} \\exp\\left[\\sum_i h_i(t)\\, s_i + \\sum_{{i<j}} J_{{ij}}(t)\\, s_i s_j\\right]
$$

The fields \\(h_i\\) carry the single-locus effects and the couplings \\(J_{{ij}}\\) the direct statistical association between loci.""")

    chat.say("user", "Do any of my sources discuss Proxima Centauri?")
    chat.call("find_in_documents", {"text": "Proxima Centauri"})
    chat.usage((8530, 38), (8790, 66))
    chat.say("assistant", "No. None of your four sources mentions Proxima Centauri, so I can't cite anything on it. "
                          "The Gaia paper's sample is giant-planet pairs around other stars.")

    mobility = "0806.1256.tex"
    chat.say("user", "Read me the part of the human mobility paper about the displacement distribution.")
    document = db.session.get(Document, document_ids["0806.1256"])
    text = app.extensions["document_store"].read_text(project_id, document.stored_name)
    start = text.find("truncated power-law")
    offset = max(0, text.rfind("\n\n", 0, start) + 2) if start > 0 else 0
    reading = chat.call("read_document", {"document_id": document.id, "offset": offset}, budget=READ_CHARS)
    chat.usage((9012, 55), (11870, 298))
    chat.say("assistant", f"""The displacements follow a **truncated power law** ({mobility}, p. {reading.get('page', 1)}):

$$
P(\\Delta r) = (\\Delta r + \\Delta r_0)^{{-\\beta}} \\exp(-\\Delta r / \\kappa)
$$

with \\(\\beta = 1.75 \\pm 0.15\\), close to the \\(\\beta_B = 1.59\\) reported for bank-note dispersal. The passage continues past what I read; ask if you want the rest.""")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(prog="python -m backend.evals.demo_project", description=__doc__.splitlines()[0])
    parser.add_argument("--replace", action="store_true", help="delete an existing demo project first")
    parser.add_argument("--no-embed", action="store_true", help="skip semantic search (shows the keyword fallback note)")
    args = parser.parse_args(argv)

    from backend.app import app

    with app.app_context():
        _delete_existing(app, args.replace)
        project_id, document_ids = _create_project(app)
        semantic = not args.no_embed and _turn_on_embeddings(app, project_id)
        if not args.no_embed and not semantic:
            print(f"No connection has {EMBED_MODEL}; the semantic search call shows the keyword fallback.")
        _record_conversation(app, project_id, document_ids, semantic)
    print(f"Created project {project_id}: {TITLE!r}. Open it in Cowriter and go to the Chat tab.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
