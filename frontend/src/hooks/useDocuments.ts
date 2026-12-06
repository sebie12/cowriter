import { useCallback, useEffect, useRef, useState } from "react";
import { DuplicateDocumentError, type CowriterApi } from "../services/backend/types";
import type { ProjectDocument } from "../types";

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
  remove: (document: ProjectDocument) => Promise<void>;
  /** Queues a failed (or flattened) document's text extraction again. */
  reindex: (document: ProjectDocument) => Promise<void>;
  clearUploads: () => void;
}

/** Mirrors the backend's MAX_CONTENT_LENGTH so oversized files fail fast with a clear message. */
export const MAX_UPLOAD_MEGABYTES = 50;
const MAX_UPLOAD_BYTES = MAX_UPLOAD_MEGABYTES * 1024 * 1024;
/** How often the list is refreshed while documents are being indexed. */
const INDEX_POLL_MS = 2000;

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
  const [isUploading, setIsUploading] = useState(false);
  const [pendingIds, setPendingIds] = useState<Set<number>>(() => new Set());
  // Upload results that arrive after the user switched projects are dropped.
  const projectRef = useRef(projectId);
  projectRef.current = projectId;

  useEffect(() => {
    setDocuments([]);
    setError(null);
    setUploads([]);
    setIsUploading(false);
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
    setUploads(batch.map((item) => item.status));
    setIsUploading(true);
    try {
      // One at a time keeps memory flat and the server's duplicate check deterministic.
      for (const { file, status } of batch) {
        if (projectRef.current !== projectId) {
          return;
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
        setIsUploading(false);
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

  const remove = useCallback(async (document: ProjectDocument) => {
    if (!projectId) {
      return;
    }
    markPending(document.id, true);
    try {
      await api.deleteDocument(projectId, document.id);
      setDocuments((current) => current.filter((item) => item.id !== document.id));
      setError(null);
    } catch (removeError) {
      setError(errorMessage(removeError, "Could not delete the document."));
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

  return {
    documents, isLoading, error, uploads, isUploading, pendingIds, upload, remove, reindex, clearUploads,
  };
}
