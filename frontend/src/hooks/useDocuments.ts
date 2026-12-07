import { useCallback, useEffect, useRef, useState } from "react";
import { DuplicateDocumentError, type CowriterApi } from "../services/backend/types";
import type { DocumentDetailsInput, ProjectDocument } from "../types";

/** One file's outcome in the current upload batch. */
export interface UploadStatus {
  key: string;
  filename: string;
  state: "uploading" | "done" | "duplicate" | "failed";
  message?: string;
}

export interface DocumentsState {
  documents: ProjectDocument[];
  isLoading: boolean;
  error: string | null;
  uploads: UploadStatus[];
  isUploading: boolean;
  pendingIds: Set<number>;
  upload: (files: File[]) => Promise<void>;
  /** Hides the document now and deletes it after UNDO_DELETE_MS unless `undoRemove` is called. */
  remove: (document: ProjectDocument) => void;
  undoRemove: () => void;
  /** The document whose deletion can still be undone. */
  removing: ProjectDocument | null;
  updateDetails: (document: ProjectDocument, details: DocumentDetailsInput) => Promise<boolean>;
  /** Queues a failed (or flattened) document's text extraction again. */
  reindex: (document: ProjectDocument) => Promise<void>;
  clearUploads: () => void;
}

/** Mirrors the backend's MAX_CONTENT_LENGTH so oversized files fail fast with a clear message. */
export const MAX_UPLOAD_MEGABYTES = 50;
const MAX_UPLOAD_BYTES = MAX_UPLOAD_MEGABYTES * 1024 * 1024;
/** How often the list is refreshed while documents are being indexed. */
const INDEX_POLL_MS = 2000;
/** How long a deletion can be undone before it is sent. */
export const UNDO_DELETE_MS = 8000;
/** File types the backend can read; drops skip the file picker's filter, so they're checked here. */
export const ACCEPTED_EXTENSIONS = [".pdf", ".docx", ".tex", ".txt", ".md"];

function hasAcceptedExtension(name: string) {
  const lower = name.toLowerCase();
  return ACCEPTED_EXTENSIONS.some((extension) => lower.endsWith(extension));
}

export function isIndexing(document: ProjectDocument) {
  return document.indexStatus === "pending" || document.indexStatus === "extracting";
}

function errorMessage(error: unknown, fallback: string) {
  return error instanceof Error ? error.message : fallback;
}

export function useDocuments(api: CowriterApi, projectId: string | null): DocumentsState {
  const [documents, setDocuments] = useState<ProjectDocument[]>([]);
  const [isLoading, setIsLoading] = useState(false);
  const [error, setError] = useState<string | null>(null);
  const [uploads, setUploads] = useState<UploadStatus[]>([]);
  // Batches still sending; a second drop while one runs is appended, not swapped in.
  const [activeBatches, setActiveBatches] = useState(0);
  const isUploading = activeBatches > 0;
  const [removing, setRemoving] = useState<ProjectDocument | null>(null);
  const removeTimer = useRef<number | null>(null);
  const [pendingIds, setPendingIds] = useState<Set<number>>(() => new Set());
  // Upload results that arrive after the user switched projects are dropped.
  const projectRef = useRef(projectId);
  projectRef.current = projectId;

  useEffect(() => {
    setDocuments([]);
    setError(null);
    setUploads([]);
    setActiveBatches(0);
    if (!projectId) {
      return;
    }
    const controller = new AbortController();
    setIsLoading(true);
    api.listDocuments(projectId, controller.signal)
      .then((loaded) => {
        setDocuments(loaded);
        setError(null);
      })
      .catch((loadError) => {
        if (loadError instanceof Error && loadError.name === "AbortError") {
          return;
        }
        setError(errorMessage(loadError, "Could not load documents."));
      })
      .finally(() => {
        if (!controller.signal.aborted) {
          setIsLoading(false);
        }
      });
    return () => controller.abort();
  }, [api, projectId]);

  // Refresh while any document is being indexed, so status and page progress move.
  const indexing = documents.some(isIndexing);
  useEffect(() => {
    if (!projectId || !indexing) {
      return;
    }
    const controller = new AbortController();
    const timer = window.setInterval(() => {
      api.listDocuments(projectId, controller.signal)
        .then((loaded) => {
          if (projectRef.current === projectId) {
            setDocuments(loaded);
          }
        })
        .catch(() => {
          // A missed refresh is retried on the next tick.
        });
    }, INDEX_POLL_MS);
    return () => {
      window.clearInterval(timer);
      controller.abort();
    };
  }, [api, projectId, indexing]);

  const setUpload = (key: string, update: Partial<UploadStatus>) => {
    setUploads((current) => current.map((item) => (item.key === key ? { ...item, ...update } : item)));
  };

  const upload = useCallback(async (files: File[]) => {
    if (!projectId || files.length === 0) {
      return;
    }
    const batch = files.map((file, index) => ({
      file,
      status: {
        key: `${Date.now()}-${index}-${file.name}`,
        filename: file.name,
        state: "uploading" as const,
      },
    }));
    setUploads((current) => [
      // Finished rows of an earlier batch make way; ones still uploading stay.
      ...current.filter((item) => item.state === "uploading"),
      ...batch.map((item) => item.status),
    ]);
    setActiveBatches((count) => count + 1);
    try {
      // One at a time keeps memory flat and the server's duplicate check deterministic.
      for (const { file, status } of batch) {
        if (projectRef.current !== projectId) {
          return;
        }
        if (!hasAcceptedExtension(file.name)) {
          setUpload(status.key, {
            state: "failed",
            message: "Only PDF, Word (.docx), LaTeX, Markdown and plain text files can be read.",
          });
          continue;
        }
        if (file.size > MAX_UPLOAD_BYTES) {
          setUpload(status.key, {
            state: "failed",
            message: `Larger than ${MAX_UPLOAD_MEGABYTES} MB.`,
          });
          continue;
        }
        try {
          const document = await api.uploadDocument(projectId, file);
          if (projectRef.current !== projectId) {
            return;
          }
          setDocuments((current) => [...current.filter((item) => item.id !== document.id), document]);
          setUpload(status.key, { state: "done" });
        } catch (uploadError) {
          if (uploadError instanceof DuplicateDocumentError) {
            const existing = uploadError.existing;
            setUpload(status.key, {
              state: "duplicate",
              message: existing && existing.filename !== file.name
                ? `Already uploaded as ${existing.filename}.`
                : "Already uploaded.",
            });
          } else {
            setUpload(status.key, {
              state: "failed",
              message: errorMessage(uploadError, "Upload failed."),
            });
          }
        }
      }
    } finally {
      if (projectRef.current === projectId) {
        setActiveBatches((count) => Math.max(0, count - 1));
      }
    }
  }, [api, projectId]);

  const markPending = (documentId: number, pending: boolean) => {
    setPendingIds((current) => {
      const next = new Set(current);
      if (pending) {
        next.add(documentId);
      } else {
        next.delete(documentId);
      }
      return next;
    });
  };

  const sendDelete = useCallback(async (document: ProjectDocument) => {
    if (!projectId) {
      return;
    }
    try {
      await api.deleteDocument(projectId, document.id);
      setError(null);
    } catch (removeError) {
      // Put it back so the list doesn't hide a file that still exists.
      if (projectRef.current === projectId) {
        setDocuments((current) => (current.some((item) => item.id === document.id) ? current : [...current, document]));
        setError(errorMessage(removeError, "Could not delete the document."));
      }
    }
  }, [api, projectId]);

  const removingRef = useRef<ProjectDocument | null>(null);
  removingRef.current = removing;

  const flushRemove = useCallback(() => {
    if (removeTimer.current !== null) {
      window.clearTimeout(removeTimer.current);
      removeTimer.current = null;
    }
    const pending = removingRef.current;
    removingRef.current = null;
    setRemoving(null);
    if (pending) {
      void sendDelete(pending);
    }
  }, [sendDelete]);

  const remove = useCallback((document: ProjectDocument) => {
    // A second delete sends the first one straight away; only the latest can be undone.
    flushRemove();
    setDocuments((current) => current.filter((item) => item.id !== document.id));
    removingRef.current = document;
    setRemoving(document);
    removeTimer.current = window.setTimeout(flushRemove, UNDO_DELETE_MS);
  }, [flushRemove]);

  const undoRemove = useCallback(() => {
    if (removeTimer.current !== null) {
      window.clearTimeout(removeTimer.current);
      removeTimer.current = null;
    }
    const pending = removingRef.current;
    removingRef.current = null;
    setRemoving(null);
    if (pending) {
      setDocuments((current) => (current.some((item) => item.id === pending.id) ? current : [...current, pending]));
    }
  }, []);

  // Leaving the project (or the app view) sends a waiting deletion rather than dropping it.
  useEffect(() => () => flushRemove(), [flushRemove]);

  const updateDetails = useCallback(async (document: ProjectDocument, details: DocumentDetailsInput) => {
    if (!projectId) {
      return false;
    }
    markPending(document.id, true);
    try {
      const updated = await api.updateDocumentDetails(projectId, document.id, details);
      setDocuments((current) => current.map((item) => (item.id === updated.id ? updated : item)));
      setError(null);
      return true;
    } catch (updateError) {
      setError(errorMessage(updateError, "Could not save the details."));
      return false;
    } finally {
      markPending(document.id, false);
    }
  }, [api, projectId]);

  const reindex = useCallback(async (document: ProjectDocument) => {
    if (!projectId) {
      return;
    }
    markPending(document.id, true);
    try {
      const updated = await api.reindexDocument(projectId, document.id);
      setDocuments((current) => current.map((item) => (item.id === updated.id ? updated : item)));
      setError(null);
    } catch (reindexError) {
      setError(errorMessage(reindexError, "Could not restart indexing."));
    } finally {
      markPending(document.id, false);
    }
  }, [api, projectId]);

  const clearUploads = useCallback(() => setUploads([]), []);

  // A refresh mid-undo would otherwise bring the hidden document back.
  const visible = removing ? documents.filter((item) => item.id !== removing.id) : documents;

  return {
    documents: visible,
    isLoading,
    error,
    uploads,
    isUploading,
    pendingIds,
    upload,
    remove,
    undoRemove,
    removing,
    updateDetails,
    reindex,
    clearUploads,
  };
}
