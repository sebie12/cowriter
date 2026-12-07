import { BreakableName } from "./BreakableName";
import { useEffect, useMemo, useRef, useState, type DragEvent, type KeyboardEvent } from "react";
import type { DocumentEmbeddingState } from "../../hooks/useDocumentEmbedding";
import { ACCEPTED_EXTENSIONS, MAX_UPLOAD_MEGABYTES, isIndexing, type DocumentsState } from "../../hooks/useDocuments";
import type { CowriterApi } from "../../services/backend/types";
import type { ProjectDocument } from "../../types";
import type { ProviderOption } from "../composer/ModelSelector";
import { PlusIcon, SearchIcon } from "../ui/Icons";
import { SemanticSearchBar } from "./SemanticSearchBar";
import type { SourceOpenRequest } from "./SourceLinks";
import { SourcePreview } from "./SourcePreview";
import { StatusGlyph } from "./StatusGlyph";
import {
  LANGUAGE_NAMES,
  failureHelp,
  isFlattened,
  sourceCitation,
  sourceHeading,
  sourceStatus,
  timeLeft,
} from "./sourceFormat";

type SortKey = "added" | "author" | "year" | "title";
type StatusFilter = "all" | "reading" | "failed" | "flattened";

const SORTS: Array<{ key: SortKey; label: string }> = [
  { key: "added", label: "Newest first" },
  { key: "author", label: "Author" },
  { key: "year", label: "Year" },
  { key: "title", label: "Title" },
];

function compare(first: ProjectDocument, second: ProjectDocument, key: SortKey): number {
  const text = (value: string | null | undefined) => (value ?? "").toLocaleLowerCase();
  switch (key) {
    case "added":
      return second.createdAt.localeCompare(first.createdAt) || second.id - first.id;
    case "author":
      return text(first.authors[0]?.split(/\s+/).pop() ?? first.title ?? first.filename)
        .localeCompare(text(second.authors[0]?.split(/\s+/).pop() ?? second.title ?? second.filename));
    case "year":
      return (second.year ?? -1) - (first.year ?? -1);
    case "title":
      return text(first.title ?? first.filename).localeCompare(text(second.title ?? second.filename));
  }
}

function matches(document: ProjectDocument, needle: string) {
  if (!needle) {
    return true;
  }
  return [document.filename, document.title ?? "", document.authors.join(" "), String(document.year ?? "")]
    .some((value) => value.toLocaleLowerCase().includes(needle));
}

function inFilter(document: ProjectDocument, filter: StatusFilter) {
  switch (filter) {
    case "all":
      return true;
    case "reading":
      return isIndexing(document);
    case "failed":
      return document.indexStatus === "failed";
    case "flattened":
      return isFlattened(document);
  }
}

function hasFiles(event: DragEvent) {
  return Array.from(event.dataTransfer.types).includes("Files");
}

function isTyping(target: EventTarget | null) {
  return target instanceof HTMLElement
    && (target.isContentEditable || ["INPUT", "TEXTAREA", "SELECT"].includes(target.tagName));
}

/** Seconds per page for each document being read, measured from its progress since we first saw it. */
function useReadingRates(documents: ProjectDocument[]) {
  const seen = useRef(new Map<number, { at: number; pages: number }>());
  const [rates, setRates] = useState<Map<number, number>>(() => new Map());
  useEffect(() => {
    const now = Date.now();
    const next = new Map<number, number>();
    for (const document of documents) {
      if (document.indexStatus !== "extracting") {
        seen.current.delete(document.id);
        continue;
      }
      const first = seen.current.get(document.id);
      if (!first || document.pagesDone < first.pages) {
        seen.current.set(document.id, { at: now, pages: document.pagesDone });
        continue;
      }
      const pages = document.pagesDone - first.pages;
      if (pages >= 2) {
        next.set(document.id, (now - first.at) / 1000 / pages);
      }
    }
    setRates(next);
  }, [documents]);
  return rates;
}

interface DocumentsTabProps {
  api: CowriterApi;
  projectId: string;
  isActive: boolean;
  documents: DocumentsState;
  embedding: DocumentEmbeddingState;
  /** Connected providers, to pick the embedding model from. */
  providers: ProviderOption[];
  /** A source to show, e.g. from a chat card. */
  openRequest: SourceOpenRequest | null;
}

export function DocumentsTab({ api, projectId, isActive, documents, embedding, providers, openRequest }: DocumentsTabProps) {
  const [sortKey, setSortKey] = useState<SortKey>("added");
  const [query, setQuery] = useState("");
  const [statusFilter, setStatusFilter] = useState<StatusFilter>("all");
  const [selectedId, setSelectedId] = useState<number | null>(null);
  const [target, setTarget] = useState<{ page: number; nonce: number } | null>(null);
  const [isDragging, setIsDragging] = useState(false);
  const [announcement, setAnnouncement] = useState("");
  const dragDepth = useRef(0);
  const fileInput = useRef<HTMLInputElement>(null);
  const filterInput = useRef<HTMLInputElement>(null);
  const listRef = useRef<HTMLUListElement>(null);
  const all = documents.documents;
  const rates = useReadingRates(all);

  // Queue order is upload order: the indexer takes documents first come, first served.
  const queuePositions = useMemo(() => {
    const positions = new Map<number, number>();
    const reading = all.filter((document) => document.indexStatus === "extracting").length;
    all.filter((document) => document.indexStatus === "pending")
      .sort((a, b) => a.id - b.id)
      .forEach((document, index) => positions.set(document.id, index + 1 + reading));
    return positions;
  }, [all]);

  const counts = useMemo(() => ({
    total: all.length,
    ready: all.filter((document) => document.indexStatus === "ready").length,
    reading: all.filter(isIndexing).length,
    failed: all.filter((document) => document.indexStatus === "failed").length,
    flattened: all.filter(isFlattened).length,
  }), [all]);

  const readingLeft = useMemo(() => {
    let seconds = 0;
    let known = false;
    for (const document of all) {
      const rate = rates.get(document.id);
      if (document.indexStatus === "extracting" && rate && document.pageCount) {
        seconds += (document.pageCount - document.pagesDone) * rate;
        known = true;
      }
    }
    return known ? timeLeft(Math.max(1, Math.round(seconds)), 1) : null;
  }, [all, rates]);

  const rows = useMemo(() => {
    const needle = query.trim().toLocaleLowerCase();
    return all
      .filter((document) => matches(document, needle) && inFilter(document, statusFilter))
      .sort((a, b) => compare(a, b, sortKey) || a.id - b.id);
  }, [all, query, statusFilter, sortKey]);

  const selected = all.find((document) => document.id === selectedId) ?? null;

  // A filter that no longer matches anything (the failed one was retried) falls back to all.
  useEffect(() => {
    if (statusFilter !== "all" && !all.some((document) => inFilter(document, statusFilter))) {
      setStatusFilter("all");
    }
  }, [all, statusFilter]);

  useEffect(() => {
    if (selectedId !== null && !all.some((document) => document.id === selectedId)) {
      setSelectedId(null);
    }
  }, [all, selectedId]);

  useEffect(() => {
    if (openRequest) {
      setSelectedId(openRequest.documentId);
      setTarget(openRequest.page ? { page: openRequest.page, nonce: openRequest.nonce } : null);
      setQuery("");
      setStatusFilter("all");
    }
  }, [openRequest]);

  // Say when a source finishes or fails, once, not on every page of progress.
  const lastStatus = useRef(new Map<number, string>());
  useEffect(() => {
    const messages: string[] = [];
    for (const document of all) {
      const before = lastStatus.current.get(document.id);
      if (before && before !== document.indexStatus) {
        if (document.indexStatus === "ready") {
          messages.push(`${sourceCitation(document)} is ready.`);
        } else if (document.indexStatus === "failed") {
          messages.push(`${sourceCitation(document)} couldn’t be read.`);
        }
      }
    }
    lastStatus.current = new Map(all.map((document) => [document.id, document.indexStatus]));
    if (messages.length > 0) {
      setAnnouncement(messages.join(" "));
    }
  }, [all]);

  // "/" filters and Ctrl+O adds sources while this tab is showing.
  useEffect(() => {
    if (!isActive) {
      return;
    }
    const onKeyDown = (event: globalThis.KeyboardEvent) => {
      if (event.key === "/" && !isTyping(event.target) && !event.ctrlKey && !event.metaKey && !event.altKey) {
        event.preventDefault();
        filterInput.current?.focus();
      } else if ((event.ctrlKey || event.metaKey) && event.key.toLowerCase() === "o") {
        event.preventDefault();
        fileInput.current?.click();
      }
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [isActive]);

  const uploadFiles = (files: FileList | null) => {
    if (files && files.length > 0) {
      void documents.upload(Array.from(files));
    }
  };

  const handleDragEnter = (event: DragEvent<HTMLDivElement>) => {
    if (!hasFiles(event)) {
      return;
    }
    event.preventDefault();
    dragDepth.current += 1;
    setIsDragging(true);
  };

  const handleDragLeave = (event: DragEvent<HTMLDivElement>) => {
    if (!hasFiles(event)) {
      return;
    }
    dragDepth.current = Math.max(0, dragDepth.current - 1);
    if (dragDepth.current === 0) {
      setIsDragging(false);
    }
  };

  const handleDrop = (event: DragEvent<HTMLDivElement>) => {
    if (!hasFiles(event)) {
      return;
    }
    event.preventDefault();
    dragDepth.current = 0;
    setIsDragging(false);
    uploadFiles(event.dataTransfer.files);
  };

  const onListKeyDown = (event: KeyboardEvent<HTMLUListElement>) => {
    if (event.key !== "ArrowDown" && event.key !== "ArrowUp" && event.key !== "Home" && event.key !== "End") {
      return;
    }
    const buttons = Array.from(listRef.current?.querySelectorAll<HTMLButtonElement>(".source-row") ?? []);
    const index = buttons.indexOf(document.activeElement as HTMLButtonElement);
    const next = event.key === "Home" ? 0
      : event.key === "End" ? buttons.length - 1
        : Math.min(buttons.length - 1, Math.max(0, index + (event.key === "ArrowDown" ? 1 : -1)));
    event.preventDefault();
    buttons[next]?.focus();
  };

  const closePreview = () => {
    const id = selectedId;
    setSelectedId(null);
    setTarget(null);
    // Back to the row it was opened from.
    window.requestAnimationFrame(() => {
      listRef.current?.querySelector<HTMLButtonElement>(`[data-source-id="${id}"]`)?.focus();
    });
  };

  const finishedUploads = documents.uploads.length > 0 && !documents.isUploading;
  const count = all.length;
  const removing = documents.removing;

  const summaryParts: Array<{ filter: StatusFilter; text: string }> = [];
  if (counts.reading) {
    summaryParts.push({
      filter: "reading",
      text: `${counts.reading} being read${readingLeft ? ` (${readingLeft})` : ""}`,
    });
  }
  if (counts.failed) {
    summaryParts.push({ filter: "failed", text: `${counts.failed} couldn’t be read` });
  }
  if (counts.flattened) {
    summaryParts.push({ filter: "flattened", text: `${counts.flattened} with flattened tables` });
  }

  return (
    <div
      id="project-documents-panel"
      className={`workspace-body documents-body${isDragging ? " is-dragging" : ""}`}
      role="tabpanel"
      aria-labelledby="project-documents-tab"
      hidden={!isActive}
      onDragEnter={handleDragEnter}
      onDragOver={(event) => {
        if (hasFiles(event)) {
          event.preventDefault();
          event.dataTransfer.dropEffect = "copy";
        }
      }}
      onDragLeave={handleDragLeave}
      onDrop={handleDrop}
      onKeyDown={(event) => {
        if (event.key === "Escape" && selected && !event.defaultPrevented) {
          event.preventDefault();
          closePreview();
        }
      }}
    >
      <div className="sources-toolbar">
        <div className="sources-summary">
          {count === 0 ? (
            <h2 className="sources-summary-lead">Sources</h2>
          ) : (
            <h2 className="sources-summary-lead">
              {counts.ready === count
                ? `${count} ${count === 1 ? "source" : "sources"}, all ready`
                : `${counts.ready} of ${count} ${count === 1 ? "source" : "sources"} ready`}
            </h2>
          )}
          {summaryParts.map((part) => (
            <button
              key={part.filter}
              type="button"
              className={`sources-summary-chip sources-summary-chip--${part.filter}`}
              aria-pressed={statusFilter === part.filter}
              onClick={() => setStatusFilter((current) => (current === part.filter ? "all" : part.filter))}
            >
              {part.text}
            </button>
          ))}
        </div>
        <div className="sources-actions">
          {count > 0 && (
            <>
              <label className="sources-filter">
                <SearchIcon size={14} aria-hidden="true" />
                <input
                  ref={filterInput}
                  type="search"
                  placeholder="Filter by author, title or file"
                  aria-label="Filter sources"
                  aria-keyshortcuts="/"
                  value={query}
                  onChange={(event) => setQuery(event.target.value)}
                />
              </label>
              <label className="sources-sort">
                <span className="sr-only">Sort by</span>
                <select value={sortKey} aria-label="Sort sources" onChange={(event) => setSortKey(event.target.value as SortKey)}>
                  {SORTS.map((sort) => <option key={sort.key} value={sort.key}>{sort.label}</option>)}
                </select>
              </label>
            </>
          )}
          <button
            className="provider-primary-button sources-add"
            type="button"
            aria-keyshortcuts="Control+O"
            title="Add sources (Ctrl+O)"
            onClick={() => fileInput.current?.click()}
          >
            <PlusIcon size={14} aria-hidden="true" />
            Add sources
          </button>
          <input
            ref={fileInput}
            type="file"
            multiple
            hidden
            accept={ACCEPTED_EXTENSIONS.join(",")}
            onChange={(event) => {
              uploadFiles(event.target.files);
              event.target.value = "";
            }}
          />
        </div>
      </div>

      {count > 0 && <SemanticSearchBar providers={providers} embedding={embedding} />}

      {documents.error && <p className="research-error" role="alert">{documents.error}</p>}

      {documents.uploads.length > 0 && (
        <div className="documents-uploads" aria-live="polite">
          <ul>
            {documents.uploads.map((upload) => (
              <li key={upload.key} className={`documents-upload documents-upload--${upload.state}`}>
                <span className="documents-upload-name">{upload.filename}</span>
                <span className="documents-upload-state">
                  {upload.state === "uploading"
                    ? "Uploading…"
                    : upload.state === "done"
                      ? "Added, queued for reading"
                      : upload.message}
                </span>
              </li>
            ))}
          </ul>
          {finishedUploads && (
            <button type="button" className="documents-uploads-dismiss" onClick={documents.clearUploads}>
              Dismiss
            </button>
          )}
        </div>
      )}

      <div className="sr-only" role="status" aria-live="polite">{announcement}</div>

      <div className={`sources-layout${selected ? " has-preview" : ""}`}>
        <div className="sources-list-pane">
          {documents.isLoading && count === 0 ? (
            <p className="research-empty">Loading sources…</p>
          ) : count === 0 ? (
            <button
              type="button"
              className="documents-dropzone"
              onClick={() => fileInput.current?.click()}
            >
              <strong>Drop papers here or click to add them</strong>
              <span>
                Add the papers, notes and sources you are writing from. Chat can search them once they are read,
                and you can check every page it reads.
              </span>
              <span className="documents-dropzone-meta">
                PDF, Word (.docx), LaTeX (.tex), Markdown and plain text, up to {MAX_UPLOAD_MEGABYTES} MB each.
                Files stay on this computer.
              </span>
            </button>
          ) : (
            <ul className="sources-list" ref={listRef} aria-label="Sources" onKeyDown={onListKeyDown}>
              {rows.map((document) => {
                const heading = sourceHeading(document);
                const status = sourceStatus(document, queuePositions.get(document.id) ?? null);
                const rate = rates.get(document.id);
                const left = document.indexStatus === "extracting" && document.pageCount
                  ? timeLeft(document.pageCount - document.pagesDone, rate ?? null)
                  : null;
                const language = document.language ? LANGUAGE_NAMES[document.language] ?? document.language.toUpperCase() : null;
                const isSelected = document.id === selectedId;
                const meta = [
                  // The lead already is the filename when nothing better is known.
                  heading.lead === document.filename ? null : document.filename,
                  language,
                  document.pageCount && document.indexStatus === "ready"
                    ? `${document.pageCount} ${document.pageCount === 1 ? "page" : "pages"}`
                    : null,
                ].filter(Boolean).join(" · ");
                return (
                  <li key={document.id}>
                    <button
                      type="button"
                      className={`source-row${isSelected ? " is-selected" : ""}`}
                      data-source-id={document.id}
                      aria-current={isSelected ? "true" : undefined}
                      onClick={() => {
                        setSelectedId(isSelected ? null : document.id);
                        setTarget(null);
                      }}
                    >
                      <span className="source-row-lead"><BreakableName text={heading.lead} /></span>
                      <span className={`source-status source-status--${status.tone}`}>
                        <StatusGlyph tone={status.tone} />
                        <span>{status.label}</span>
                      </span>
                      {heading.title && <span className="source-row-title">{heading.title}</span>}
                      <span className="source-row-meta">{meta}</span>
                      {status.progress !== null && (
                        <span className="source-progress" aria-hidden="true">
                          <span style={{ transform: `scaleX(${Math.max(0.02, status.progress)})` }} />
                        </span>
                      )}
                      {left && <span className="source-row-note">{left}</span>}
                      {document.indexStatus === "failed" && (
                        <span className="source-row-note source-row-note--failed">{failureHelp(document)}</span>
                      )}
                    </button>
                  </li>
                );
              })}
              {rows.length === 0 && (
                <li className="sources-no-match">
                  No sources match{query.trim() ? ` “${query.trim()}”` : " this filter"}.{" "}
                  <button
                    type="button"
                    onClick={() => {
                      setQuery("");
                      setStatusFilter("all");
                    }}
                  >
                    Show all
                  </button>
                </li>
              )}
            </ul>
          )}
        </div>

        {selected && (
          <SourcePreview
            key={selected.id}
            api={api}
            projectId={projectId}
            document={selected}
            targetPage={target}
            isBusy={documents.pendingIds.has(selected.id)}
            onClose={closePreview}
            onReindex={() => void documents.reindex(selected)}
            onDelete={() => {
              setSelectedId(null);
              documents.remove(selected);
            }}
            onSaveDetails={(details) => documents.updateDetails(selected, details)}
          />
        )}
      </div>

      {removing && (
        <div className="sources-undo" role="status">
          <span>Deleted {sourceCitation(removing)}.</span>
          <button type="button" onClick={documents.undoRemove}>Undo</button>
        </div>
      )}

      {isDragging && (
        <div className="documents-drop-overlay" aria-hidden="true">
          <p>Drop to add sources</p>
        </div>
      )}
    </div>
  );
}
