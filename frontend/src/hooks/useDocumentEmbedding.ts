import { useCallback, useEffect, useRef, useState } from "react";
import type { CowriterApi } from "../services/backend/types";
import type { DocumentEmbeddingStatus } from "../types";
import type { ProviderModel } from "../types/providers";

/** The embedding model suggested first when the connection has it (best in the retrieval eval). */
export const RECOMMENDED_EMBEDDING_MODEL = "qwen3-embedding:0.6b";
const POLL_MS = 2000;

export interface DocumentEmbeddingState {
  status: DocumentEmbeddingStatus | null;
  error: string | null;
  isSaving: boolean;
  /** Embedding models of the connection being picked from; null while loading. */
  models: ProviderModel[] | null;
  modelsError: string | null;
  loadModels: (connectionId: number) => void;
  save: (choice: { connectionId: number; model: string } | null) => Promise<void>;
}

function errorMessage(error: unknown, fallback: string) {
  return error instanceof Error ? error.message : fallback;
}

function isAbort(error: unknown) {
  return error instanceof Error && error.name === "AbortError";
}

/**
 * The project's semantic search setting. `documentsVersion` changes when documents finish
 * indexing, so the passage count is refreshed even while embedding is idle.
 */
export function useDocumentEmbedding(
  api: CowriterApi,
  projectId: string | null,
  documentsVersion: string,
): DocumentEmbeddingState {
  const [status, setStatus] = useState<DocumentEmbeddingStatus | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [isSaving, setIsSaving] = useState(false);
  const [models, setModels] = useState<ProviderModel[] | null>(null);
  const [modelsError, setModelsError] = useState<string | null>(null);
  const projectRef = useRef(projectId);
  projectRef.current = projectId;
  const modelsRequest = useRef<AbortController | null>(null);

  useEffect(() => {
    setStatus(null);
    setError(null);
  }, [projectId]);

  useEffect(() => {
    if (!projectId) {
      return;
    }
    const controller = new AbortController();
    api.getDocumentEmbedding(projectId, controller.signal)
      .then((loaded) => {
        setStatus(loaded);
        setError(null);
      })
      .catch((loadError) => {
        if (!isAbort(loadError)) {
          setError(errorMessage(loadError, "Could not load the semantic search setting."));
        }
      });
    return () => controller.abort();
  }, [api, projectId, documentsVersion]);

  const embedding = status?.state === "embedding";
  useEffect(() => {
    if (!projectId || !embedding) {
      return;
    }
    const controller = new AbortController();
    const timer = window.setInterval(() => {
      api.getDocumentEmbedding(projectId, controller.signal)
        .then((loaded) => {
          if (projectRef.current === projectId) {
            setStatus(loaded);
          }
        })
        .catch(() => {
          // Retried on the next tick.
        });
    }, POLL_MS);
    return () => {
      window.clearInterval(timer);
      controller.abort();
    };
  }, [api, projectId, embedding]);

  useEffect(() => () => modelsRequest.current?.abort(), []);

  const loadModels = useCallback((connectionId: number) => {
    modelsRequest.current?.abort();
    const controller = new AbortController();
    modelsRequest.current = controller;
    setModels(null);
    setModelsError(null);
    api.listEmbeddingModels(connectionId, controller.signal)
      .then((loaded) => {
        if (!controller.signal.aborted) {
          setModels(loaded);
        }
      })
      .catch((loadError) => {
        if (!isAbort(loadError)) {
          setModels([]);
          setModelsError(errorMessage(loadError, "Could not list embedding models."));
        }
      });
  }, [api]);

  const save = useCallback(async (choice: { connectionId: number; model: string } | null) => {
    if (!projectId) {
      return;
    }
    setIsSaving(true);
    try {
      const saved = await api.setDocumentEmbedding(projectId, choice);
      if (projectRef.current === projectId) {
        setStatus(saved);
        setError(null);
      }
    } catch (saveError) {
      if (projectRef.current === projectId) {
        setError(errorMessage(saveError, "Could not save the semantic search setting."));
      }
    } finally {
      setIsSaving(false);
    }
  }, [api, projectId]);

  return { status, error, isSaving, models, modelsError, loadModels, save };
}
