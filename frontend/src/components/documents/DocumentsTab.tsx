import { useMemo, useRef, useState, type DragEvent } from "react";
import type { DocumentEmbeddingState } from "../../hooks/useDocumentEmbedding";
import { MAX_UPLOAD_MEGABYTES, type DocumentsState } from "../../hooks/useDocuments";
import type { ProjectDocument } from "../../types";
import type { ProviderOption } from "../composer/ModelSelector";
import { SemanticSearchBar } from "./SemanticSearchBar";

export const ACCEPTED_EXTENSIONS = [".pdf", ".docx", ".tex", ".txt", ".md"];

type SortKey = "name" | "type" | "status" | "size" | "added";

const COLUMNS: Array<{ key: SortKey; label: string; className: string }> = [
  { key: "name", label: "Name", className: "col-name" },
  { key: "type", label: "Type", className: "col-type" },
  { key: "status", label: "Status", className: "col-status" },
  { key: "size", label: "Size", className: "col-size" },
  { key: "added", label: "Added", className: "col-added" },
];

function sortValue(document: ProjectDocument, key: SortKey): string | number {
  switch (key) {
    case "name":
      return document.filename.toLowerCase();
    case "type":
      return document.extension;
    case "status":
      return STATUS_ORDER[document.indexStatus];
    case "size":
      return document.sizeBytes;
    case "added":
      return document.createdAt;
  }
}

const STATUS_ORDER: Record<ProjectDocument["indexStatus"], number> = {
  failed: 0,
  extracting: 1,
  pending: 2,
  ready: 3,
};

/** PDFs read without the OCR model: searchable, but tables and formulas may be flattened. */
export function isFlattened(document: ProjectDocument) {
  return document.indexStatus === "ready"
    && document.extension === "pdf"
    && (document.extraction === "layout" || document.extraction === "text-layer");
}

export function indexStatusLabel(document: ProjectDocument): { text: string; detail?: string } {
  switch (document.indexStatus) {
    case "pending":
      return { text: "Queued" };
    case "extracting":
      return {
        text: document.pageCount
          ? `Reading p. ${Math.min(document.pagesDone + 1, document.pageCount)} of ${document.pageCount}`
          : "Reading…",
      };
    case "failed":
      return { text: "Failed", detail: document.indexError ?? "Indexing failed." };
    case "ready":
      return isFlattened(document)
        ? {
          text: "Searchable, tables may be flattened",
          detail: "Read without the OCR model. Pull it in Ollama, then retry to read tables and formulas properly.",
        }
        : { text: "Searchable" };
  }
}

export function formatSize(bytes: number) {
  if (bytes < 1024) {
    return `${bytes} B`;
  }
  const units = ["KB", "MB", "GB"];
  let value = bytes / 1024;
  let unit = 0;
  while (value >= 1024 && unit < units.length - 1) {
    value /= 1024;
    unit += 1;
  }
  return `${value < 10 ? value.toFixed(1) : Math.round(value)} ${units[unit]}`;
}

function formatAdded(value: string) {
  const date = new Date(value.endsWith("Z") || value.includes("+") ? value : `${value}Z`);
  return Number.isNaN(date.getTime())
    ? ""
    : date.toLocaleDateString(undefined, { year: "numeric", month: "short", day: "numeric" });
}

function hasFiles(event: DragEvent) {
  return Array.from(event.dataTransfer.types).includes("Files");
}

interface DocumentsTabProps {
  isActive: boolean;
  documents: DocumentsState;
  embedding: DocumentEmbeddingState;
  /** Connected providers, to pick the embedding model from. */
  providers: ProviderOption[];
}

export function DocumentsTab({ isActive, documents, embedding, providers }: DocumentsTabProps) {
  const [sortKey, setSortKey] = useState<SortKey>("added");
  const [ascending, setAscending] = useState(false);
  const [query, setQuery] = useState("");
  const [confirmingId, setConfirmingId] = useState<number | null>(null);
  const [isDragging, setIsDragging] = useState(false);
  const dragDepth = useRef(0);
  const fileInput = useRef<HTMLInputElement>(null);

  const rows = useMemo(() => {
    const needle = query.trim().toLowerCase();
    const filtered = needle
      ? documents.documents.filter((document) => document.filename.toLowerCase().includes(needle))
      : documents.documents;
    return [...filtered].sort((first, second) => {
      const a = sortValue(first, sortKey);
      const b = sortValue(second, sortKey);
      const order = a < b ? -1 : a > b ? 1 : 0;
      return ascending ? order : -order;
    });
  }, [documents.documents, query, sortKey, ascending]);

  const toggleSort = (key: SortKey) => {
    if (key === sortKey) {
      setAscending((value) => !value);
    } else {
      setSortKey(key);
      setAscending(key === "name" || key === "type");
    }
  };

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

  const finishedUploads = documents.uploads.length > 0 && !documents.isUploading;
  const count = documents.documents.length;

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
    >
      <div className="research-toolbar">
        <span className="reference-count">
          {count} {count === 1 ? "document" : "documents"}
        </span>
        <input
          type="search"
          className="reference-filter"
          placeholder="Filter by name…"
          aria-label="Filter documents"
          value={query}
          onChange={(event) => setQuery(event.target.value)}
        />
        <button
          className="provider-primary-button documents-upload-button"
          type="button"
          disabled={documents.isUploading}
          onClick={() => fileInput.current?.click()}
        >
          {documents.isUploading ? "Uploading…" : "Upload documents"}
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
                      ? "Uploaded"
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

      <div className="reference-table-pane">
        {documents.isLoading && count === 0 ? (
          <p className="research-empty">Loading documents…</p>
        ) : count === 0 ? (
          <button
            type="button"
            className="documents-dropzone"
            disabled={documents.isUploading}
            onClick={() => fileInput.current?.click()}
          >
            <strong>Drop files here or click to upload</strong>
            <span>
              Add the papers, notes and sources you are writing from; chat can search them once they are read.
              PDF, Word (.docx), LaTeX (.tex), Markdown and plain text, up to {MAX_UPLOAD_MEGABYTES} MB each.
            </span>
          </button>
        ) : (
          <div className="reference-table-scroll">
            <table className="reference-table documents-table">
              <thead>
                <tr>
                  {COLUMNS.map((column) => (
                    <th
                      key={column.key}
                      className={column.className}
                      aria-sort={sortKey === column.key ? (ascending ? "ascending" : "descending") : "none"}
                    >
                      <button type="button" onClick={() => toggleSort(column.key)}>
                        {column.label}
                        <span className="sort-indicator" aria-hidden="true">
                          {sortKey === column.key ? (ascending ? "▲" : "▼") : ""}
                        </span>
                      </button>
                    </th>
                  ))}
                  <th className="col-actions"><span className="sr-only">Actions</span></th>
                </tr>
              </thead>
              <tbody>
                {rows.map((document) => {
                  const isPending = documents.pendingIds.has(document.id);
                  const isConfirming = confirmingId === document.id;
                  const status = indexStatusLabel(document);
                  const canRetry = document.indexStatus === "failed" || isFlattened(document);
                  return (
                    <tr key={document.id}>
                      <td className="col-name" title={document.filename}>{document.filename}</td>
                      <td className="col-type">{document.extension.toUpperCase()}</td>
                      <td
                        className={`col-status documents-status documents-status--${document.indexStatus}${isFlattened(document) ? " documents-status--flattened" : ""}`}
                        title={status.detail}
                      >
                        <span>{status.text}</span>
                        {document.indexStatus === "failed" && status.detail && (
                          <span className="documents-status-detail">{status.detail}</span>
                        )}
                      </td>
                      <td className="col-size">{formatSize(document.sizeBytes)}</td>
                      <td className="col-added">{formatAdded(document.createdAt)}</td>
                      <td className="col-actions">
                        {isConfirming ? (
                          <span className="documents-row-actions">
                            <button
                              className="provider-secondary-button"
                              type="button"
                              onClick={() => setConfirmingId(null)}
                            >
                              Keep
                            </button>
                            <button
                              className="provider-danger-button"
                              type="button"
                              disabled={isPending}
                              onClick={() => {
                                setConfirmingId(null);
                                void documents.remove(document);
                              }}
                            >
                              Delete
                            </button>
                          </span>
                        ) : (
                          <span className="documents-row-actions">
                            {canRetry && (
                              <button
                                className="provider-secondary-button"
                                type="button"
                                disabled={isPending}
                                aria-label={`Read ${document.filename} again`}
                                onClick={() => void documents.reindex(document)}
                              >
                                Retry
                              </button>
                            )}
                            <button
                              className="provider-danger-button"
                              type="button"
                              disabled={isPending}
                              aria-label={`Delete ${document.filename}`}
                              onClick={() => setConfirmingId(document.id)}
                            >
                              Delete
                            </button>
                          </span>
                        )}
                      </td>
                    </tr>
                  );
                })}
                {rows.length === 0 && (
                  <tr className="reference-no-match">
                    <td colSpan={COLUMNS.length + 1}>No documents match “{query}”.</td>
                  </tr>
                )}
              </tbody>
            </table>
          </div>
        )}
      </div>

      {isDragging && (
        <div className="documents-drop-overlay" aria-hidden="true">
          <p>Drop to upload</p>
        </div>
      )}
    </div>
  );
}
