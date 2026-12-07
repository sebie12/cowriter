import { useCallback, useEffect, useState } from "react";
import type { CowriterApi } from "../services/backend/types";
import type { ConversationStats, ModelUsage } from "../types";

interface State {
  projectId: string | null;
  stats: ConversationStats | null;
  error: string | null;
}

export interface ConversationStatsState {
  /** Null while the open project's statistics are loading. */
  stats: ConversationStats | null;
  error: string | null;
  /** Counts one model call's tokens as it streams in, if `projectId` is the open project. */
  applyUsage: (projectId: string, usage: ModelUsage) => void;
  /** Loads the statistics again, e.g. after a reply finished or the chat was deleted. */
  refresh: () => void;
}

function addUsage(stats: ConversationStats, usage: ModelUsage): ConversationStats {
  const prompt = usage.promptTokens ?? 0;
  const completion = usage.completionTokens ?? 0;
  const matches = (entry: ConversationStats["models"][number]) => (
    entry.model === usage.model && entry.provider === usage.provider
  );
  const models = stats.models.some(matches)
    ? stats.models.map((entry) => matches(entry)
      ? {
        ...entry,
        calls: entry.calls + 1,
        promptTokens: entry.promptTokens + prompt,
        completionTokens: entry.completionTokens + completion,
        totalTokens: entry.totalTokens + prompt + completion,
      }
      : entry)
    : [...stats.models, {
      provider: usage.provider,
      model: usage.model,
      calls: 1,
      promptTokens: prompt,
      completionTokens: completion,
      totalTokens: prompt + completion,
      tools: {},
    }];
  return {
    ...stats,
    models,
    promptTokens: stats.promptTokens + prompt,
    completionTokens: stats.completionTokens + completion,
    totalTokens: stats.totalTokens + prompt + completion,
  };
}

/**
 * Token use per model of the open project's chat: loaded from the backend, then counted live
 * from the chat stream's usage events until the next reload replaces it.
 */
export function useConversationStats(api: CowriterApi, projectId: string | null): ConversationStatsState {
  const [state, setState] = useState<State>({ projectId: null, stats: null, error: null });
  const [version, setVersion] = useState(0);

  useEffect(() => {
    if (!projectId) {
      return;
    }
    const controller = new AbortController();
    api.getConversationStats(projectId, controller.signal)
      .then((stats) => setState({ projectId, stats, error: null }))
      .catch((error: unknown) => {
        if (controller.signal.aborted) {
          return;
        }
        setState({
          projectId,
          stats: null,
          error: error instanceof Error ? error.message : "Could not load the chat statistics.",
        });
      });
    return () => controller.abort();
  }, [api, projectId, version]);

  const applyUsage = useCallback((usageProjectId: string, usage: ModelUsage) => {
    setState((current) => current.projectId === usageProjectId && current.stats
      ? { ...current, stats: addUsage(current.stats, usage) }
      : current);
  }, []);
  const refresh = useCallback(() => setVersion((value) => value + 1), []);

  const isCurrent = state.projectId === projectId;
  return {
    stats: isCurrent ? state.stats : null,
    error: isCurrent ? state.error : null,
    applyUsage,
    refresh,
  };
}
