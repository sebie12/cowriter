import { BreakableName } from "./BreakableName";
import { useEffect, useId, useMemo, useRef, useState, type FormEvent, type KeyboardEvent } from "react";
import type { CowriterApi } from "../../services/backend/types";
import type { DocumentDetailsInput, DocumentPage, DocumentSearchHit, ProjectDocument } from "../../types";
import { MarkdownContent } from "../MarkdownContent";
import { CloseIcon, CopyIcon, SearchIcon } from "../ui/Icons";
import { StatusGlyph } from "./StatusGlyph";
import {
  LANGUAGE_NAMES,
  OCR_MODEL,
  extractionLabel,
  failureHelp,
  formatAdded,
  formatSize,
  isFlattened,
  sourceHeading,
  sourceStatus,
} from "./sourceFormat";

export type PreviewTab = "pages" | "search" | "details";

interface SourcePreviewProps {
  api: CowriterApi;
  projectId: string;
  document: ProjectDocument;
  /** Page to scroll to and mark when it opens (from a chat card or a search hit). */
  targetPage: { page: number; nonce: number } | null;
  isBusy: boolean;
  onClose: () => void;
  onReindex: () => void;
  onDelete: () => void;
  onSaveDetails: (details: DocumentDetailsInput) => Promise<boolean>;
}

const TABS: Array<{ id: PreviewTab; label: string }> = [
  { id: "pages", label: "Pages" },
  { id: "search", label: "Search" },
  { id: "details", label: "Details" },
];

function errorText(error: unknown, fallback: string) {
  return error instanceof Error ? error.message : fallback;
}

/** The open source: what chat reads from it, a search inside it, and its details. */
export function SourcePreview({
  api,
  projectId,
  document,
  targetPage,
  isBusy,
  onClose,
  onReindex,
  onDelete,
  onSaveDetails,
}: SourcePreviewProps) {
  const isReady = document.indexStatus === "ready";
  const [tab, setTab] = useState<PreviewTab>(isReady ? "pages" : "details");
  const [jump, setJump] = useState<{ page: number; nonce: number } | null>(targetPage);
  const [openError, setOpenError] = useState<string | null>(null);
  const [confirmingDelete, setConfirmingDelete] = useState(false);
  const baseId = useId().replace(/:/g, "");
  const heading = sourceHeading(document);
  const status = sourceStatus(document, null);
  const tabRefs = useRef<Record<PreviewTab, HTMLButtonElement | null>>({ pages: null, search: null, details: null });

  // A new request (another card, the same card again) goes back to Pages at that page.
  useEffect(() => {
    if (targetPage) {
      setJump(targetPage);
      setTab(document.indexStatus === "ready" ? "pages" : "details");
    }
  }, [targetPage, document.indexStatus]);

  useEffect(() => {
    setConfirmingDelete(false);
    setOpenError(null);
  }, [document.id]);

  // Until it is read there are no pages to show or search.
  useEffect(() => {
    if (!isReady && tab !== "details") {
      setTab("details");
    }
  }, [isReady, tab]);

  const openOriginal = async () => {
    setOpenError(null);
    try {
      await api.openDocument(projectId, document.id);
    } catch (error) {
      setOpenError(errorText(error, "Could not open the file."));
    }
  };

  const onTabKeyDown = (event: KeyboardEvent<HTMLButtonElement>) => {
    const enabled = TABS.filter((item) => isReady || item.id === "details").map((item) => item.id);
    const index = enabled.indexOf(tab);
    const next = event.key === "ArrowRight" ? enabled[(index + 1) % enabled.length]
      : event.key === "ArrowLeft" ? enabled[(index - 1 + enabled.length) % enabled.length]
        : null;
    if (next) {
      event.preventDefault();
      setTab(next);
      tabRefs.current[next]?.focus();
    }
  };

  // Reading a flattened PDF again only helps once the OCR model is installed; after one
  // try that comes back flattened, say so instead of offering the same result again.
  const [rereadFlattened, setRereadFlattened] = useState(false);
  useEffect(() => setRereadFlattened(false), [document.id]);
  const stillFlattened = rereadFlattened && isReady && isFlattened(document);
  const canReadAgain = document.indexStatus === "failed" || isFlattened(document);
  const readAgain = () => {
    if (isFlattened(document)) {
      setRereadFlattened(true);
    }
    onReindex();
  };

  return (
    <aside className="source-preview" aria-labelledby={`${baseId}-title`}>
      <header className="source-preview-header">
        <div className="source-preview-heading">
          <h2 id={`${baseId}-title`}><BreakableName text={heading.lead} /></h2>
          {heading.title && <p className="source-preview-title">{heading.title}</p>}
          <p className={`source-status source-status--${status.tone}`}>
            <StatusGlyph tone={status.tone} />
            <span>{status.label}</span>
          </p>
        </div>
        <button className="source-icon-button" type="button" aria-label="Close preview" title="Close (Esc)" onClick={onClose}>
          <CloseIcon size={16} />
        </button>
      </header>

      <div className="source-preview-actions">
        <button className="provider-secondary-button" type="button" onClick={() => void openOriginal()}>
          Open original
        </button>
        {canReadAgain && (
          <button
            className="provider-secondary-button"
            type="button"
            disabled={isBusy || stillFlattened}
            aria-describedby={stillFlattened ? `${baseId}-still-flattened` : undefined}
            onClick={readAgain}
          >
            Read again
          </button>
        )}
        {confirmingDelete ? (
          <span className="source-delete-confirm" role="group" aria-label="Confirm deletion">
            <span>Delete this source? You can undo for a few seconds.</span>
            <button className="provider-secondary-button" type="button" autoFocus onClick={() => setConfirmingDelete(false)}>
              Keep
            </button>
            <button
              className="provider-danger-button"
              type="button"
              aria-label={`Delete ${document.filename}`}
              onClick={() => {
                setConfirmingDelete(false);
                onDelete();
              }}
            >
              Delete
            </button>
          </span>
        ) : (
          <button className="provider-danger-button source-delete" type="button" disabled={isBusy} onClick={() => setConfirmingDelete(true)}>
            Delete
          </button>
        )}
      </div>
      {stillFlattened && (
        <p className="source-inline-error source-still-flattened" id={`${baseId}-still-flattened`}>
          Still flattened: the OCR model isn’t installed or Ollama isn’t running. See Details for the command.
        </p>
      )}
      {openError && <p className="source-inline-error" role="alert">{openError}</p>}

      <div className="source-preview-tabs" role="tablist" aria-label="Source views">
        {TABS.map((item) => {
          const disabled = !isReady && item.id !== "details";
          return (
            <button
              key={item.id}
              ref={(element) => {
                tabRefs.current[item.id] = element;
              }}
              id={`${baseId}-tab-${item.id}`}
              type="button"
              role="tab"
              aria-selected={tab === item.id}
              aria-controls={`${baseId}-panel-${item.id}`}
              tabIndex={tab === item.id ? 0 : -1}
              disabled={disabled}
              title={disabled ? "Available once the source has been read" : undefined}
              onKeyDown={onTabKeyDown}
              onClick={() => setTab(item.id)}
            >
              {item.label}
            </button>
          );
        })}
      </div>

      <div
        id={`${baseId}-panel-${tab}`}
        className="source-preview-body"
        role="tabpanel"
        aria-labelledby={`${baseId}-tab-${tab}`}
      >
        {tab === "pages" && isReady && (
          <PagesView key={document.id} api={api} projectId={projectId} document={document} jump={jump} />
        )}
        {tab === "search" && isReady && (
          <SearchView
            key={document.id}
            api={api}
            projectId={projectId}
            document={document}
            onShowPage={(page) => {
              setJump({ page, nonce: Date.now() });
              setTab("pages");
            }}
          />
        )}
        {tab === "details" && (
          <DetailsView key={document.id} document={document} isBusy={isBusy} onSave={onSaveDetails} />
        )}
      </div>
    </aside>
  );
}

function PagesView({ api, projectId, document, jump }: {
  api: CowriterApi;
  projectId: string;
  document: ProjectDocument;
  jump: { page: number; nonce: number } | null;
}) {
  const [pages, setPages] = useState<DocumentPage[] | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [marked, setMarked] = useState<number | null>(null);
  const [current, setCurrent] = useState(1);
  const scroller = useRef<HTMLDivElement>(null);
  const pageRefs = useRef(new Map<number, HTMLElement>());

  useEffect(() => {
    const controller = new AbortController();
    setPages(null);
    setError(null);
    api.getDocumentPages(projectId, document.id, controller.signal)
      .then(setPages)
      .catch((loadError) => {
        if (!(loadError instanceof Error && loadError.name === "AbortError")) {
          setError(errorText(loadError, "Could not load the pages."));
        }
      });
    return () => controller.abort();
  }, [api, projectId, document.id, document.extraction, document.pageCount]);

  const goTo = (page: number, mark: boolean, focus = false) => {
    const element = pageRefs.current.get(page);
    if (!element || !scroller.current) {
      return;
    }
    // The scroller is the sections' offset parent, so offsetTop is the distance from its top.
    // Once more on the next frame: math and fonts can still change the heights above it.
    const container = scroller.current;
    container.scrollTo({ top: element.offsetTop, behavior: "auto" });
    window.requestAnimationFrame(() => container.scrollTo({ top: element.offsetTop, behavior: "auto" }));
    setCurrent(page);
    if (mark) {
      setMarked(page);
    }
    if (focus) {
      // A jump from a chat card or a search hit leaves focus behind on a hidden control.
      element.focus({ preventScroll: true });
    }
  };

  useEffect(() => {
    if (pages && jump) {
      goTo(Math.min(Math.max(1, jump.page), pages.length), true, true);
    }
    // goTo reads refs only.
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [pages, jump]);

  // Tracks the page in view for the jumper.
  const onScroll = () => {
    const container = scroller.current;
    if (!container || !pages) {
      return;
    }
    const top = container.scrollTop + 24;
    let visible = 1;
    for (const page of pages) {
      const element = pageRefs.current.get(page.number);
      if (element && element.offsetTop <= top) {
        visible = page.number;
      }
    }
    setCurrent(visible);
  };

  if (error) {
    return <p className="source-inline-error" role="alert">{error}</p>;
  }
  if (!pages) {
    return <p className="source-muted" role="status">Loading pages…</p>;
  }
  const isPaged = pages.length > 1;

  return (
    <div className="source-pages">
      {isPaged && (
        <form
          className="source-page-jumper"
          onSubmit={(event) => {
            event.preventDefault();
            const input = event.currentTarget.elements.namedItem("page") as HTMLInputElement;
            goTo(Math.min(Math.max(1, Number(input.value) || 1), pages.length), true);
          }}
        >
          <label>
            Page
            <input
              key={current}
              name="page"
              type="number"
              inputMode="numeric"
              min={1}
              max={pages.length}
              defaultValue={current}
              aria-label={`Page number, 1 to ${pages.length}`}
            />
          </label>
          <span>of {pages.length}</span>
        </form>
      )}
      <div className="source-pages-scroll" ref={scroller} onScroll={onScroll} tabIndex={0} aria-label="Extracted text">
        {pages.map((page) => (
          <section
            key={page.number}
            ref={(element) => {
              if (element) {
                pageRefs.current.set(page.number, element);
              } else {
                pageRefs.current.delete(page.number);
              }
            }}
            className={`source-page${marked === page.number ? " is-marked" : ""}`}
            aria-label={isPaged ? `Page ${page.number}` : undefined}
            tabIndex={-1}
            onAnimationEnd={() => setMarked(null)}
          >
            {isPaged && <h3 className="source-page-number">Page {page.number}</h3>}
            {page.text
              ? <MarkdownContent content={page.text} />
              : <p className="source-muted">No text on this page.</p>}
          </section>
        ))}
      </div>
    </div>
  );
}

function SearchView({ api, projectId, document, onShowPage }: {
  api: CowriterApi;
  projectId: string;
  document: ProjectDocument;
  onShowPage: (page: number) => void;
}) {
  const [query, setQuery] = useState("");
  const [hits, setHits] = useState<DocumentSearchHit[] | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [isSearching, setIsSearching] = useState(false);
  const [searched, setSearched] = useState("");
  const controller = useRef<AbortController | null>(null);

  useEffect(() => () => controller.current?.abort(), []);

  const submit = (event: FormEvent) => {
    event.preventDefault();
    const text = query.trim();
    if (!text) {
      return;
    }
    controller.current?.abort();
    controller.current = new AbortController();
    setIsSearching(true);
    setError(null);
    api.searchDocument(projectId, document.id, text, controller.current.signal)
      .then((results) => {
        setHits(results);
        setSearched(text);
      })
      .catch((searchError) => {
        if (!(searchError instanceof Error && searchError.name === "AbortError")) {
          setError(errorText(searchError, "The search failed."));
        }
      })
      .finally(() => setIsSearching(false));
  };

  return (
    <div className="source-search">
      <form className="source-search-form" role="search" onSubmit={submit}>
        <label className="source-search-field">
          <SearchIcon size={14} aria-hidden="true" />
          <input
            type="search"
            value={query}
            autoFocus
            placeholder="Words, numbers or a “quoted phrase”"
            aria-label="Search inside this source"
            onChange={(event) => setQuery(event.target.value)}
          />
        </label>
        <button className="provider-secondary-button" type="submit" disabled={isSearching || !query.trim()}>
          {isSearching ? "Searching…" : "Search"}
        </button>
      </form>
      <p className="source-muted">The same word search chat uses, limited to this source.</p>
      {error && <p className="source-inline-error" role="alert">{error}</p>}
      <div role="status" className="sr-only">
        {hits && !isSearching ? `${hits.length} ${hits.length === 1 ? "passage" : "passages"} found` : ""}
      </div>
      {hits && hits.length === 0 && (
        <p className="source-muted">Nothing in this source matches “{searched}”. Try other words, a number or a name.</p>
      )}
      {hits && hits.length > 0 && (
        <ol className="source-hits">
          {hits.map((hit) => (
            <li key={`${hit.offset}-${hit.kind}`} className="source-hit">
              <button type="button" className="source-hit-page" onClick={() => onShowPage(hit.firstPage)}>
                {hit.pages.includes("-") ? `pp. ${hit.pages.replace("-", "–")}` : `p. ${hit.pages}`}
                <span className="sr-only">, show in pages</span>
              </button>
              <MarkdownContent content={hit.text} className={hit.kind === "table" ? undefined : "source-quote"} />
            </li>
          ))}
        </ol>
      )}
    </div>
  );
}

function DetailsView({ document, isBusy, onSave }: {
  document: ProjectDocument;
  isBusy: boolean;
  onSave: (details: DocumentDetailsInput) => Promise<boolean>;
}) {
  const initial = useMemo(() => ({
    title: document.title ?? "",
    authors: document.authors.join("\n"),
    year: document.year ? String(document.year) : "",
    language: document.language ?? "",
  }), [document.title, document.authors, document.year, document.language]);
  const [form, setForm] = useState(initial);
  const [saved, setSaved] = useState(false);
  const [yearError, setYearError] = useState<string | null>(null);
  const baseId = useId().replace(/:/g, "");
  useEffect(() => setForm(initial), [initial]);

  const changed = form.title !== initial.title || form.authors !== initial.authors
    || form.year !== initial.year || form.language !== initial.language;
  const fromFile = document.detailsSource === "file";
  const status = sourceStatus(document, null);

  const submit = async (event: FormEvent) => {
    event.preventDefault();
    const yearText = form.year.trim();
    const year = yearText ? Number(yearText) : null;
    if (year !== null && (!Number.isInteger(year) || year < 1000 || year > new Date().getFullYear() + 1)) {
      setYearError("Enter a year such as 2021, or leave it empty.");
      return;
    }
    setYearError(null);
    const ok = await onSave({
      title: form.title.trim() || null,
      authors: form.authors.split("\n").map((name) => name.trim()).filter(Boolean),
      year,
      language: form.language || null,
    });
    setSaved(ok);
  };

  const languages = Object.entries(LANGUAGE_NAMES);
  const knownLanguage = !form.language || form.language in LANGUAGE_NAMES;

  return (
    <div className="source-details">
      {document.indexStatus === "failed" && (
        <section className="source-callout source-callout--failed">
          <h3>Why it couldn’t be read</h3>
          <p>{failureHelp(document)}</p>
        </section>
      )}
      {isFlattened(document) && <FlattenedHelp />}
      {(document.indexStatus === "pending" || document.indexStatus === "extracting") && (
        <section className="source-callout">
          <h3>{status.label}</h3>
          <p>Its pages and search open here once it has been read. You can fill in the details meanwhile.</p>
        </section>
      )}

      <form className="source-details-form" onSubmit={(event) => void submit(event)}>
        {fromFile && (
          <p className="source-muted">
            Read from the file. Check them, and correct anything that’s wrong.
          </p>
        )}
        <label htmlFor={`${baseId}-title`}>Title</label>
        <textarea
          id={`${baseId}-title`}
          rows={2}
          value={form.title}
          maxLength={300}
          onChange={(event) => setForm({ ...form, title: event.target.value })}
        />
        <label htmlFor={`${baseId}-authors`}>Authors <span className="source-hint">one per line</span></label>
        <textarea
          id={`${baseId}-authors`}
          rows={Math.max(2, form.authors.split("\n").length)}
          value={form.authors}
          onChange={(event) => setForm({ ...form, authors: event.target.value })}
        />
        <div className="source-details-row">
          <div>
            <label htmlFor={`${baseId}-year`}>Year</label>
            <input
              id={`${baseId}-year`}
              inputMode="numeric"
              value={form.year}
              maxLength={4}
              aria-invalid={yearError ? true : undefined}
              aria-describedby={yearError ? `${baseId}-year-error` : undefined}
              onChange={(event) => setForm({ ...form, year: event.target.value })}
            />
          </div>
          <div>
            <label htmlFor={`${baseId}-language`}>Language</label>
            <select
              id={`${baseId}-language`}
              value={form.language}
              onChange={(event) => setForm({ ...form, language: event.target.value })}
            >
              <option value="">Not set</option>
              {languages.map(([code, name]) => <option key={code} value={code}>{name}</option>)}
              {!knownLanguage && <option value={form.language}>{form.language}</option>}
            </select>
          </div>
        </div>
        {yearError && <p id={`${baseId}-year-error`} className="source-inline-error">{yearError}</p>}
        <div className="source-details-actions">
          <button className="provider-primary-button" type="submit" disabled={isBusy || (!changed && !fromFile)}>
            {changed ? "Save details" : fromFile ? "These are right" : "Saved"}
          </button>
          {changed && (
            <button className="provider-secondary-button" type="button" onClick={() => setForm(initial)}>
              Undo changes
            </button>
          )}
          <span className="source-muted" role="status">{saved && !changed ? "Saved." : ""}</span>
        </div>
      </form>

      <dl className="source-facts">
        <dt>File</dt>
        <dd>{document.filename}</dd>
        <dt>Size</dt>
        <dd>{formatSize(document.sizeBytes)}{document.pageCount ? `, ${document.pageCount} ${document.pageCount === 1 ? "page" : "pages"}` : ""}</dd>
        <dt>Added</dt>
        <dd>{formatAdded(document.createdAt)}</dd>
        {extractionLabel(document) && (
          <>
            <dt>How it was read</dt>
            <dd>{extractionLabel(document)}</dd>
          </>
        )}
      </dl>
    </div>
  );
}

function FlattenedHelp() {
  const command = `ollama pull ${OCR_MODEL}`;
  const [copied, setCopied] = useState(false);
  return (
    <section className="source-callout source-callout--warning">
      <h3>Tables and formulas may be flattened</h3>
      <p>
        This PDF was read without the OCR model, so its tables and formulas may have become plain
        lines of text. To read them properly, install the model in Ollama, then choose Read again.
      </p>
      <div className="source-command">
        <code>{command}</code>
        <button
          className="source-icon-button"
          type="button"
          aria-label="Copy the install command"
          title="Copy"
          onClick={() => {
            void navigator.clipboard?.writeText(command).then(() => setCopied(true));
          }}
        >
          <CopyIcon size={14} />
        </button>
        <span className="sr-only" role="status">{copied ? "Copied" : ""}</span>
      </div>
    </section>
  );
}
