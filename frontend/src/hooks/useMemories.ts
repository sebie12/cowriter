import { useCallback, useEffect, useState } from "react";
import type { CowriterApi } from "../services/backend/types";
import type { Memory, MemoryInput } from "../types";

export interface MemoriesState {
  memories: Memory[];
  isLoading: boolean;
  error: string | null;
  pendingIds: Set<number>;
  reload: () => Promise<void>;
  /** Resolves true when saved; on failure `error` explains why. */
  create: (input: MemoryInput) => Promise<boolean>;
  update: (memory: Memory, changes: Partial<MemoryInput>) => Promise<boolean>;
  remove: (memory: Memory) => Promise<void>;
}

function errorMessage(error: unknown, fallback: string) {
  return error instanceof Error ? error.message : fallback;
}

/** The project's memories; reloads whenever `isActive` turns on so chat-saved ones appear. */
export function useMemories(
  api: CowriterApi,
  projectId: string | null,
  isActive: boolean,
): MemoriesState {
  const [memories, setMemories] = useState<Memory[]>([]);
  const [isLoading, setIsLoading] = useState(false);
  const [error, setError] = useState<string | null>(null);
  const [pendingIds, setPendingIds] = useState<Set<number>>(() => new Set());

  const load = useCallback((signal?: AbortSignal) => {
    if (!projectId) {
      return Promise.resolve();
    }
    return api.listMemories(projectId, signal).then((loaded) => {
      setMemories(loaded);
      setError(null);
    });
  }, [api, projectId]);

  useEffect(() => {
    setMemories([]);
    setError(null);
  }, [projectId]);

  useEffect(() => {
    if (!projectId || !isActive) {
      return;
    }
    const controller = new AbortController();
    setIsLoading(true);
    load(controller.signal)
      .catch((loadError) => {
        if (loadError instanceof Error && loadError.name === "AbortError") {
          return;
        }
        setError(errorMessage(loadError, "Could not load memories."));
      })
      .finally(() => {
        if (!controller.signal.aborted) {
          setIsLoading(false);
        }
      });
    return () => controller.abort();
  }, [projectId, isActive, load]);

  const markPending = (memoryId: number, pending: boolean) => {
    setPendingIds((current) => {
      const next = new Set(current);
      if (pending) {
        next.add(memoryId);
      } else {
        next.delete(memoryId);
      }
      return next;
    });
  };

  const replace = (memory: Memory) => {
    setMemories((current) => current.map((item) => (item.id === memory.id ? memory : item)));
  };

  const create = async (input: MemoryInput) => {
    if (!projectId) {
      return false;
    }
    try {
      const memory = await api.createMemory(projectId, input);
      setMemories((current) => [...current, memory]);
      setError(null);
      return true;
    } catch (createError) {
      setError(errorMessage(createError, "Could not save the memory."));
      return false;
    }
  };

  const update = async (memory: Memory, changes: Partial<MemoryInput>) => {
    if (!projectId) {
      return false;
    }
    markPending(memory.id, true);
    try {
      replace(await api.updateMemory(projectId, memory.id, changes));
      setError(null);
      return true;
    } catch (updateError) {
      setError(errorMessage(updateError, "Could not update the memory."));
      return false;
    } finally {
      markPending(memory.id, false);
    }
  };

  const remove = async (memory: Memory) => {
    if (!projectId) {
      return;
    }
    markPending(memory.id, true);
    try {
      await api.deleteMemory(projectId, memory.id);
      setMemories((current) => current.filter((item) => item.id !== memory.id));
      setError(null);
    } catch (removeError) {
      setError(errorMessage(removeError, "Could not delete the memory."));
    } finally {
      markPending(memory.id, false);
    }
  };

  return {
    memories,
    isLoading,
    error,
    pendingIds,
    reload: () => load().catch((loadError) => {
      setError(errorMessage(loadError, "Could not load memories."));
    }),
    create,
    update,
    remove,
  };
}
