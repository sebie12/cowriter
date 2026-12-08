import type {
  ConnectProviderInput,
  OAuthConnectionStatus,
  ProviderAuthorization,
  ProviderConnection,
  ProviderConnectionStatus,
  ProviderModel,
  SupportedProvider,
} from "../../types/providers";
import type {
  ConversationItem,
  ConversationStats,
  ModelStats,
  DraftDocument,
  Memory,
  Message,
  Project,
  ProjectContextValue,
  PromptSection,
  DocumentEmbeddingStatus,
  DocumentPage,
  DocumentSearchHit,
  DocumentIndexStatus,
  EmbeddingState,
  ProjectDocument,
  ProofreadIssue,
  ToolCall,
  ToolCallStatus,
} from "../../types";
import { HttpError, request, requestJson } from "./http";
import { DuplicateDocumentError, type ChatStreamEvent, type CowriterApi } from "./types";

interface ProviderConnectionResponse {
  id?: unknown;
  provider?: unknown;
  auth_method?: unknown;
  account_label?: unknown;
  endpoint_url?: unknown;
  status?: unknown;
  created_at?: unknown;
  updated_at?: unknown;
}

interface ProjectResponse {
  id?: unknown;
  name?: unknown;
  description?: unknown;
  path?: unknown;
  path_missing?: unknown;
  settings?: unknown;
  prompt_overrides?: unknown;
  draft?: unknown;
  conversations?: unknown;
  created_at?: unknown;
  updated_at?: unknown;
}

function isRecord(value: unknown): value is Record<string, unknown> {
  return typeof value === "object" && value !== null;
}

function normalizeProviderId(value: string): string {
  return value.trim().toLowerCase().replace(/[\s-]+/g, "_");
}

function normalizeAuthMethod(value: string): string {
  const normalized = value.trim().toLowerCase().replace(/[\s.-]+/g, "_");
  if (["oauth", "oauth2", "oauth_2", "oauth_2_0"].includes(normalized)) {
    return "oauth";
  }
  if (["api_key", "apikey"].includes(normalized)) {
    return "api_key";
  }
  return normalized;
}

function normalizeStatus(value: unknown): ProviderConnectionStatus {
  return value === "disconnected" || value === "connecting" || value === "connected" || value === "error"
    ? value
    : "disconnected";
}

function normalizeStringList(value: unknown): string[] {
  return Array.isArray(value)
    ? value.filter((item): item is string => typeof item === "string" && item.trim().length > 0)
    : [];
}

function normalizeProviderConnection(value: unknown): ProviderConnection {
  if (!isRecord(value)) {
    throw new Error("Backend returned an invalid provider connection.");
  }
  const connection = value as ProviderConnectionResponse;
  if (
    typeof connection.id !== "number"
    || typeof connection.provider !== "string"
    || typeof connection.auth_method !== "string"
    || typeof connection.account_label !== "string"
  ) {
    throw new Error("Backend returned an invalid provider connection.");
  }
  return {
    id: connection.id,
    providerId: normalizeProviderId(connection.provider),
    authType: normalizeAuthMethod(connection.auth_method),
    accountLabel: connection.account_label,
    endpointUrl: typeof connection.endpoint_url === "string" ? connection.endpoint_url : undefined,
    createdAt: typeof connection.created_at === "string" ? connection.created_at : undefined,
    updatedAt: typeof connection.updated_at === "string" ? connection.updated_at : undefined,
    status: normalizeStatus(connection.status),
  };
}

function normalizeProjectMessage(value: unknown): Message | null {
  if (
    !isRecord(value)
    || typeof value.id !== "number"
    || (value.role !== "user" && value.role !== "assistant")
    || typeof value.content !== "string"
    || typeof value.created_at !== "string"
  ) {
    return null;
  }
  return {
    kind: "message",
    id: String(value.id),
    role: value.role,
    content: value.content,
    createdAt: value.created_at,
    status: "complete",
  };
}

function conversationItemTime(item: ConversationItem): string {
  return item.kind === "message" ? item.createdAt : item.calledAt;
}

/** Maps the backend's snake_case settings; the backend validated the values. */
export function normalizeProjectSettings(value: unknown): ProjectContextValue | null {
  if (
    !isRecord(value)
    || typeof value.tone !== "string"
    || typeof value.writing_style !== "string"
    || typeof value.academic_level !== "string"
    || typeof value.language !== "string"
    || typeof value.essay_type !== "string"
  ) {
    return null;
  }
  return {
    tone: value.tone as ProjectContextValue["tone"],
    writingStyle: value.writing_style as ProjectContextValue["writingStyle"],
    academicLevel: value.academic_level as ProjectContextValue["academicLevel"],
    language: value.language as ProjectContextValue["language"],
    essayType: value.essay_type as ProjectContextValue["essayType"],
    additionalInstructions:
      typeof value.additional_instructions === "string" ? value.additional_instructions : "",
  };
}

function normalizePromptOverrides(value: unknown): Record<string, string> {
  if (!isRecord(value)) {
    return {};
  }
  return Object.fromEntries(
    Object.entries(value).filter((entry): entry is [string, string] => typeof entry[1] === "string"),
  );
}

function normalizePromptSection(value: unknown): PromptSection {
  if (
    !isRecord(value)
    || typeof value.key !== "string"
    || typeof value.label !== "string"
    || typeof value.default !== "string"
  ) {
    throw new Error("Backend returned an invalid prompt section.");
  }
  return {
    key: value.key,
    label: value.label,
    description: typeof value.description === "string" ? value.description : "",
    defaultText: value.default,
    tools: Array.isArray(value.tools) ? value.tools.filter((tool): tool is string => typeof tool === "string") : [],
  };
}

function normalizeProject(value: unknown): Project {
  if (!isRecord(value)) {
    throw new Error("Backend returned an invalid project.");
  }
  const project = value as ProjectResponse;
  if (
    typeof project.id !== "number"
    || typeof project.name !== "string"
    || (project.description !== null && typeof project.description !== "string")
    || (project.path !== null && typeof project.path !== "string")
    || !Array.isArray(project.conversations)
    || typeof project.created_at !== "string"
    || typeof project.updated_at !== "string"
  ) {
    throw new Error("Backend returned an invalid project.");
  }

  const conversationItems = project.conversations.flatMap((conversation) => {
    if (!isRecord(conversation) || !Array.isArray(conversation.messages)) {
      throw new Error("Backend returned an invalid project conversation.");
    }
    const messages = conversation.messages
      .map(normalizeProjectMessage)
      .filter((message): message is Message => message !== null);
    const toolCalls = Array.isArray(conversation.tool_calls)
      ? conversation.tool_calls.map(normalizeToolCall)
      : [];
    // Saved timestamps are naive UTC ISO strings, so they sort correctly as text.
    return [...messages, ...toolCalls].sort((left, right) => (
      conversationItemTime(left).localeCompare(conversationItemTime(right))
    ));
  });

  return {
    id: String(project.id),
    title: project.name,
    path: project.path,
    pathMissing: project.path_missing === true,
    writingContext: project.description,
    settings: normalizeProjectSettings(project.settings),
    promptOverrides: normalizePromptOverrides(project.prompt_overrides),
    draft: isRecord(project.draft) && project.draft.type === "doc" ? project.draft as DraftDocument : null,
    createdAt: project.created_at,
    updatedAt: project.updated_at,
    conversationItems,
  };
}

function normalizeProvider(value: unknown): SupportedProvider {
  if (!isRecord(value) || typeof value.id !== "string" || typeof value.name !== "string") {
    throw new Error("Backend returned an invalid provider.");
  }
  return {
    id: normalizeProviderId(value.id),
    name: value.name,
    description: typeof value.description === "string" ? value.description : undefined,
    authMethods: Array.from(new Set(normalizeStringList(value.auth_methods).map(normalizeAuthMethod))),
    chatSupported: value.chat_supported === true,
  };
}

function normalizeToolCallStatus(value: unknown): ToolCallStatus | null {
  return value === "pending" || value === "running" || value === "completed" || value === "failed"
    ? value
    : null;
}

function normalizeToolCall(value: unknown): ToolCall {
  if (!isRecord(value)) {
    throw new Error("Backend returned an invalid tool call.");
  }
  const status = normalizeToolCallStatus(value.status);
  if (
    (typeof value.id !== "number" && typeof value.id !== "string")
    || typeof value.tool_name !== "string"
    || status === null
    || typeof value.created_at !== "string"
    || (value.provider_call_id !== null && typeof value.provider_call_id !== "string")
    || (value.error !== null && typeof value.error !== "string")
    || (value.completed_at !== null && typeof value.completed_at !== "string")
  ) {
    throw new Error("Backend returned an invalid tool call.");
  }
  return {
    kind: "tool-call",
    id: `tool-call-${String(value.id)}`,
    providerCallId: value.provider_call_id,
    toolName: value.tool_name,
    input: value.input_data,
    output: value.output_data ?? null,
    status,
    error: value.error,
    calledAt: value.created_at,
    finishedAt: value.completed_at,
    provider: optionalString(value.provider),
    model: optionalString(value.model),
  };
}

function tokenCount(value: unknown): number | null {
  return typeof value === "number" && Number.isFinite(value) && value >= 0 ? value : null;
}

function toolCounts(value: unknown): Record<string, number> {
  const counts: Record<string, number> = {};
  if (isRecord(value)) {
    for (const [name, count] of Object.entries(value)) {
      const number = tokenCount(count);
      if (number !== null) counts[name] = number;
    }
  }
  return counts;
}

function normalizeConversationStats(value: unknown): ConversationStats {
  if (!isRecord(value) || !Array.isArray(value.models)) {
    throw new Error("Backend returned invalid conversation statistics.");
  }
  const models: ModelStats[] = value.models.filter(isRecord).map((entry) => ({
    provider: optionalString(entry.provider),
    model: optionalString(entry.model),
    calls: tokenCount(entry.calls) ?? 0,
    promptTokens: tokenCount(entry.prompt_tokens) ?? 0,
    completionTokens: tokenCount(entry.completion_tokens) ?? 0,
    totalTokens: tokenCount(entry.total_tokens) ?? 0,
    tools: toolCounts(entry.tools),
  }));
  return {
    totalTokens: tokenCount(value.total_tokens) ?? 0,
    promptTokens: tokenCount(value.prompt_tokens) ?? 0,
    completionTokens: tokenCount(value.completion_tokens) ?? 0,
    models,
    tools: toolCounts(value.tools),
    untrackedReplies: tokenCount(value.untracked_replies) ?? 0,
  };
}

function optionalString(value: unknown): string | null {
  return typeof value === "string" && value.trim() ? value : null;
}

function optionalInteger(value: unknown): number | null {
  return typeof value === "number" && Number.isInteger(value) ? value : null;
}

function normalizeDocument(value: unknown): ProjectDocument {
  if (
    !isRecord(value)
    || typeof value.id !== "number"
    || typeof value.filename !== "string"
    || typeof value.created_at !== "string"
  ) {
    throw new Error("Backend returned an invalid document.");
  }
  return {
    id: value.id,
    filename: value.filename,
    extension: typeof value.extension === "string" ? value.extension : "",
    contentType: typeof value.content_type === "string" ? value.content_type : "",
    sizeBytes: optionalInteger(value.size_bytes) ?? 0,
    createdAt: value.created_at,
    indexStatus: isIndexStatus(value.index_status) ? value.index_status : "pending",
    indexError: typeof value.index_error === "string" ? value.index_error : null,
    extraction: typeof value.extraction === "string" ? value.extraction : null,
    pagesDone: optionalInteger(value.pages_done) ?? 0,
    pageCount: optionalInteger(value.page_count),
    title: optionalString(value.title),
    authors: Array.isArray(value.authors)
      ? value.authors.filter((name): name is string => typeof name === "string" && name.trim() !== "")
      : [],
    year: optionalInteger(value.year),
    language: optionalString(value.language),
    detailsSource: value.details_source === "file" || value.details_source === "user" ? value.details_source : null,
  };
}

function normalizePages(value: unknown): DocumentPage[] {
  if (!isRecord(value) || !Array.isArray(value.pages)) {
    throw new Error("Backend returned invalid pages.");
  }
  return value.pages.flatMap((page): DocumentPage[] => (
    isRecord(page) && typeof page.number === "number" && typeof page.text === "string"
      ? [{ number: page.number, text: page.text }]
      : []
  ));
}

function normalizeSearchHits(value: unknown): DocumentSearchHit[] {
  if (!isRecord(value) || !Array.isArray(value.results)) {
    throw new Error("Backend returned invalid search results.");
  }
  return value.results.flatMap((hit): DocumentSearchHit[] => {
    if (!isRecord(hit) || typeof hit.text !== "string") {
      return [];
    }
    const pages = typeof hit.pages === "string" ? hit.pages : String(hit.pages ?? "1");
    return [{
      kind: typeof hit.kind === "string" ? hit.kind : "text",
      pages,
      firstPage: Number.parseInt(pages, 10) || 1,
      text: hit.text,
      offset: optionalInteger(hit.offset) ?? 0,
    }];
  });
}

const EMBEDDING_STATES: readonly EmbeddingState[] = ["off", "embedding", "ready", "failed"];

function normalizeEmbeddingStatus(value: unknown): DocumentEmbeddingStatus {
  if (!isRecord(value) || typeof value.state !== "string" || !(EMBEDDING_STATES as readonly string[]).includes(value.state)) {
    throw new Error("Backend returned an invalid embedding status.");
  }
  return {
    state: value.state as EmbeddingState,
    connectionId: optionalInteger(value.connection_id),
    model: typeof value.model === "string" ? value.model : null,
    embedded: optionalInteger(value.embedded) ?? 0,
    total: optionalInteger(value.total) ?? 0,
    error: typeof value.error === "string" ? value.error : null,
  };
}

function normalizeModelList(response: unknown): ProviderModel[] {
  if (!isRecord(response) || typeof response.provider !== "string" || !Array.isArray(response.models)) {
    throw new Error("Backend returned an invalid provider model list.");
  }
  const providerId = normalizeProviderId(response.provider);
  return response.models.map((model): ProviderModel => {
    if (!isRecord(model) || typeof model.id !== "string" || !model.id.trim()) {
      throw new Error("Backend returned an invalid provider model.");
    }
    return {
      id: model.id,
      name: typeof model.name === "string" ? model.name : undefined,
      providerId,
      capabilities: Array.isArray(model.capabilities)
        ? model.capabilities.filter((capability): capability is string => typeof capability === "string")
        : null,
      parameterSize: typeof model.parameter_size === "string" ? model.parameter_size : null,
    };
  });
}

const INDEX_STATUSES: readonly DocumentIndexStatus[] = ["pending", "extracting", "ready", "failed"];

function isIndexStatus(value: unknown): value is DocumentIndexStatus {
  return typeof value === "string" && (INDEX_STATUSES as readonly string[]).includes(value);
}

function normalizeMemory(value: unknown): Memory {
  if (
    !isRecord(value)
    || typeof value.id !== "number"
    || typeof value.topic !== "string"
    || typeof value.content !== "string"
    || typeof value.hidden !== "boolean"
    || typeof value.created_at !== "string"
  ) {
    throw new Error("Backend returned an invalid memory.");
  }
  return {
    id: value.id,
    topic: value.topic,
    content: value.content,
    hidden: value.hidden,
    createdAt: value.created_at,
    updatedAt: typeof value.updated_at === "string" ? value.updated_at : value.created_at,
  };
}

const PROOFREAD_ISSUE_TYPES = new Set(["spelling", "grammar", "claim", "style"]);

function normalizeProofreadIssue(value: unknown): ProofreadIssue {
  if (
    !isRecord(value)
    || typeof value.id !== "string"
    || typeof value.type !== "string"
    || !PROOFREAD_ISSUE_TYPES.has(value.type)
    || typeof value.start !== "number"
    || typeof value.end !== "number"
    || value.end <= value.start
    || typeof value.quote !== "string"
  ) {
    throw new Error("Backend returned an invalid proofreading issue.");
  }
  return {
    id: value.id,
    type: value.type as ProofreadIssue["type"],
    start: value.start,
    end: value.end,
    quote: value.quote,
    explanation: typeof value.explanation === "string" ? value.explanation : "",
    suggestion: typeof value.suggestion === "string" ? value.suggestion : null,
  };
}

function processStreamLine(line: string): ChatStreamEvent | { type: "error"; error: string } | null {
  if (!line.trim()) {
    return null;
  }
  let value: unknown;
  try {
    value = JSON.parse(line);
  } catch {
    throw new Error("Backend returned an invalid chat stream.");
  }
  if (!isRecord(value) || typeof value.type !== "string") {
    throw new Error("Backend returned an invalid chat stream.");
  }
  if (
    value.type === "assistant_start"
    && typeof value.id === "string"
    && typeof value.created_at === "string"
  ) {
    return { type: "assistant_start", messageId: value.id, createdAt: value.created_at };
  }
  if (
    value.type === "assistant_delta"
    && typeof value.id === "string"
    && typeof value.content === "string"
  ) {
    return { type: "assistant_delta", messageId: value.id, content: value.content };
  }
  if (
    value.type === "assistant_end"
    && typeof value.id === "string"
    && typeof value.finished_at === "string"
  ) {
    return { type: "assistant_end", messageId: value.id, finishedAt: value.finished_at };
  }
  if (value.type === "tool_call") {
    return { type: "tool_call", toolCall: normalizeToolCall(value.tool_call) };
  }
  if (value.type === "usage" && typeof value.model === "string" && typeof value.provider === "string") {
    return {
      type: "usage",
      usage: {
        provider: value.provider,
        model: value.model,
        promptTokens: tokenCount(value.prompt_tokens),
        completionTokens: tokenCount(value.completion_tokens),
      },
    };
  }
  if (value.type === "done") {
    return { type: "done" };
  }
  if (value.type === "error" && typeof value.error === "string") {
    return { type: "error", error: value.error };
  }
  throw new Error("Backend returned an invalid chat stream.");
}

export const cowriterApi: CowriterApi = {
  async listProjects(signal) {
    const projects = await requestJson<unknown>("/api/projects", { signal });
    if (!Array.isArray(projects)) {
      throw new Error("Backend returned an invalid project list.");
    }
    return projects.map(normalizeProject);
  },

  async createProject(input, signal) {
    const project = await requestJson<unknown>("/api/projects", {
      method: "POST",
      signal,
      body: JSON.stringify({
        name: input.name,
        description: input.writingContext
          ? {
              tone: input.writingContext.tone,
              writing_style: input.writingContext.writingStyle,
              academic_level: input.writingContext.academicLevel,
              language: input.writingContext.language,
              essay_type: input.writingContext.essayType,
              additional_instructions: input.writingContext.additionalInstructions,
            }
          : null,
        path: input.path,
      }),
    });
    return normalizeProject(project);
  },

  async openProject(projectId, signal) {
    await request(`/api/projects/${encodeURIComponent(projectId)}/open`, {
      method: "POST",
      signal,
    });
  },

  async saveDraft(projectId, draft, signal) {
    await request(`/api/projects/${encodeURIComponent(projectId)}/draft`, {
      method: "PUT",
      signal,
      body: JSON.stringify({ draft }),
    });
  },

  async listDocuments(projectId, signal) {
    const documents = await requestJson<unknown>(
      `/api/projects/${encodeURIComponent(projectId)}/documents`,
      { signal },
    );
    if (!Array.isArray(documents)) {
      throw new Error("Backend returned an invalid document list.");
    }
    return documents.map(normalizeDocument);
  },

  async uploadDocument(projectId, file, signal) {
    const body = new FormData();
    body.append("file", file, file.name);
    try {
      const document = await requestJson<unknown>(
        `/api/projects/${encodeURIComponent(projectId)}/documents`,
        { method: "POST", signal, body },
      );
      return normalizeDocument(document);
    } catch (error) {
      if (error instanceof HttpError && error.status === 409) {
        const existing = isRecord(error.body) && error.body.document !== undefined
          ? normalizeDocument(error.body.document)
          : null;
        throw new DuplicateDocumentError(error.message, existing);
      }
      throw error;
    }
  },

  async deleteChat(projectId, signal) {
    await request(`/api/projects/${encodeURIComponent(projectId)}/conversation`, {
      method: "DELETE",
      signal,
    });
  },

  async getConversationStats(projectId, signal) {
    return normalizeConversationStats(await requestJson<unknown>(
      `/api/projects/${encodeURIComponent(projectId)}/conversation/stats`,
      { signal },
    ));
  },

  async reindexDocument(projectId, documentId, signal) {
    const document = await requestJson<unknown>(
      `/api/projects/${encodeURIComponent(projectId)}/documents/${encodeURIComponent(documentId)}/reindex`,
      { method: "POST", signal },
    );
    return normalizeDocument(document);
  },

  async getDocumentEmbedding(projectId, signal) {
    return normalizeEmbeddingStatus(await requestJson<unknown>(
      `/api/projects/${encodeURIComponent(projectId)}/documents/embedding`,
      { signal },
    ));
  },

  async setDocumentEmbedding(projectId, choice, signal) {
    return normalizeEmbeddingStatus(await requestJson<unknown>(
      `/api/projects/${encodeURIComponent(projectId)}/documents/embedding`,
      {
        method: "PUT",
        signal,
        body: JSON.stringify(choice ? { connection_id: choice.connectionId, model: choice.model } : { connection_id: null }),
      },
    ));
  },

  async deleteDocument(projectId, documentId, signal) {
    await request(
      `/api/projects/${encodeURIComponent(projectId)}/documents/${encodeURIComponent(documentId)}`,
      { method: "DELETE", signal },
    );
  },

  async updateDocumentDetails(projectId, documentId, details, signal) {
    return normalizeDocument(await requestJson<unknown>(
      `/api/projects/${encodeURIComponent(projectId)}/documents/${encodeURIComponent(documentId)}/details`,
      { method: "PUT", signal, body: JSON.stringify(details) },
    ));
  },

  async getDocumentPages(projectId, documentId, signal) {
    return normalizePages(await requestJson<unknown>(
      `/api/projects/${encodeURIComponent(projectId)}/documents/${encodeURIComponent(documentId)}/pages`,
      { signal },
    ));
  },

  async searchDocument(projectId, documentId, query, signal) {
    return normalizeSearchHits(await requestJson<unknown>(
      `/api/projects/${encodeURIComponent(projectId)}/documents/${encodeURIComponent(documentId)}/search?q=${encodeURIComponent(query)}`,
      { signal },
    ));
  },

  async openDocument(projectId, documentId, signal) {
    await request(
      `/api/projects/${encodeURIComponent(projectId)}/documents/${encodeURIComponent(documentId)}/open`,
      { method: "POST", signal },
    );
  },

  async updateProject(projectId, update, signal) {
    const body: Record<string, unknown> = {};
    if (update.title !== undefined) {
      body.name = update.title;
    }
    if (update.settings !== undefined) {
      body.description = {
        tone: update.settings.tone,
        writing_style: update.settings.writingStyle,
        academic_level: update.settings.academicLevel,
        language: update.settings.language,
        essay_type: update.settings.essayType,
        additional_instructions: update.settings.additionalInstructions,
      };
    }
    if (update.promptOverrides !== undefined) {
      body.prompt_overrides = update.promptOverrides;
    }
    if (update.path !== undefined) {
      body.path = update.path;
    }
    const project = await requestJson<unknown>(
      `/api/projects/${encodeURIComponent(projectId)}`,
      { method: "PUT", signal, body: JSON.stringify(body) },
    );
    return normalizeProject(project);
  },

  async listPromptSections(signal) {
    const sections = await requestJson<unknown>("/api/chat/prompt-sections", { signal });
    if (!Array.isArray(sections)) {
      throw new Error("Backend returned an invalid prompt section list.");
    }
    return sections.map(normalizePromptSection);
  },

  async listMemories(projectId, signal) {
    const memories = await requestJson<unknown>(
      `/api/projects/${encodeURIComponent(projectId)}/memories`,
      { signal },
    );
    if (!Array.isArray(memories)) {
      throw new Error("Backend returned an invalid memory list.");
    }
    return memories.map(normalizeMemory);
  },

  async createMemory(projectId, input, signal) {
    const memory = await requestJson<unknown>(
      `/api/projects/${encodeURIComponent(projectId)}/memories`,
      { method: "POST", signal, body: JSON.stringify(input) },
    );
    return normalizeMemory(memory);
  },

  async updateMemory(projectId, memoryId, changes, signal) {
    const memory = await requestJson<unknown>(
      `/api/projects/${encodeURIComponent(projectId)}/memories/${encodeURIComponent(memoryId)}`,
      { method: "PUT", signal, body: JSON.stringify(changes) },
    );
    return normalizeMemory(memory);
  },

  async deleteMemory(projectId, memoryId, signal) {
    await request(
      `/api/projects/${encodeURIComponent(projectId)}/memories/${encodeURIComponent(memoryId)}`,
      { method: "DELETE", signal },
    );
  },

  async suggestProjectSettings(input, signal) {
    const response = await requestJson<unknown>("/api/projects/suggest-settings", {
      method: "POST",
      signal,
      body: JSON.stringify({
        connection_id: input.connectionId,
        provider: input.provider,
        model: input.model,
        brief: input.brief,
        path: input.path,
      }),
    });
    if (!isRecord(response)) {
      throw new Error("Backend returned invalid suggestions.");
    }
    // The backend only returns allowed values (or null), as for saved settings.
    const setting = <K extends keyof ProjectContextValue>(key: string) => (
      typeof response[key] === "string" ? response[key] as ProjectContextValue[K] : null
    );
    return {
      title: optionalString(response.title),
      settings: {
        tone: setting<"tone">("tone"),
        writingStyle: setting<"writingStyle">("writing_style"),
        academicLevel: setting<"academicLevel">("academic_level"),
        language: setting<"language">("language"),
        essayType: setting<"essayType">("essay_type"),
      },
      essayFile: optionalString(response.essay_file),
    };
  },

  async proofread(input, signal) {
    const response = await requestJson<unknown>(
      `/api/projects/${encodeURIComponent(input.projectId)}/proofread`,
      {
        method: "POST",
        signal,
        body: JSON.stringify({
          connection_id: input.connectionId,
          provider: input.provider,
          model: input.model,
          text: input.text,
        }),
      },
    );
    if (!isRecord(response) || !Array.isArray(response.issues)) {
      throw new Error("Backend returned an invalid review.");
    }
    return {
      issues: response.issues.map(normalizeProofreadIssue),
      topic: isRecord(response.topic) && typeof response.topic.on_topic === "boolean"
        ? {
          onTopic: response.topic.on_topic,
          explanation: typeof response.topic.explanation === "string" ? response.topic.explanation : "",
        }
        : null,
      essayFile: optionalString(response.essay_file),
      essayTruncated: response.essay_truncated === true,
    };
  },

  async streamChat(input, onEvent, signal) {
    const response = await request("/api/chat", {
      method: "POST",
      signal,
      body: JSON.stringify({
        project_id: Number(input.projectId),
        connection_id: input.connectionId,
        provider: input.provider,
        model: input.model,
        message: input.message,
        title: input.projectTitle,
        description: input.projectDescription,
        system_prompt: input.systemPrompt,
        history: input.history ?? [],
      }),
    });
    if (!response.body) {
      throw new Error("Backend returned an unreadable chat stream.");
    }

    const reader = response.body.getReader();
    const decoder = new TextDecoder();
    let buffer = "";
    let finished = false;

    const emitLine = (line: string) => {
      const event = processStreamLine(line);
      if (event === null) {
        return;
      }
      if (event.type === "error") {
        throw new Error(event.error);
      }
      if (event.type === "done") {
        finished = true;
      }
      onEvent(event);
    };

    try {
      while (!finished) {
        const { value, done } = await reader.read();
        buffer += decoder.decode(value, { stream: !done });
        let newlineIndex = buffer.indexOf("\n");
        while (newlineIndex >= 0) {
          emitLine(buffer.slice(0, newlineIndex));
          buffer = buffer.slice(newlineIndex + 1);
          if (finished) {
            break;
          }
          newlineIndex = buffer.indexOf("\n");
        }
        if (done) {
          if (!finished && buffer.trim()) {
            emitLine(buffer);
          }
          break;
        }
      }
    } finally {
      reader.releaseLock();
    }
    if (!finished) {
      throw new Error("Backend chat stream ended unexpectedly.");
    }
  },

  async listProviders(signal) {
    const providers = await requestJson<unknown>("/api/providers/", { signal });
    if (!Array.isArray(providers)) {
      throw new Error("Backend returned an invalid provider list.");
    }
    return providers.map(normalizeProvider);
  },

  async listProviderConnections(signal) {
    const connections = await requestJson<unknown>("/api/provider-connections/", { signal });
    if (!Array.isArray(connections)) {
      throw new Error("Backend returned an invalid provider connection list.");
    }
    return connections.map(normalizeProviderConnection);
  },

  async listModels(connectionId, signal) {
    return normalizeModelList(await requestJson<unknown>(
      `/api/provider-connections/${encodeURIComponent(connectionId)}/models`,
      { signal },
    ));
  },

  async listEmbeddingModels(connectionId, signal) {
    return normalizeModelList(await requestJson<unknown>(
      `/api/provider-connections/${encodeURIComponent(connectionId)}/embedding-models`,
      { signal },
    ));
  },

  async deleteProviderConnection(connectionId, signal) {
    await requestJson<unknown>(`/api/provider-connections/${encodeURIComponent(connectionId)}`, {
      method: "DELETE",
      signal,
    });
  },

  async connectProvider(input: ConnectProviderInput, signal?: AbortSignal) {
    const response = await requestJson<unknown>(`/api/providers/${encodeURIComponent(input.providerId)}/connect`, {
      method: "POST",
      signal,
      body: JSON.stringify({
        auth_method: input.authMethod,
        api_key: input.apiKey,
        account_label: input.accountLabel,
        server_url: input.serverUrl,
      }),
    });
    if (
      isRecord(response)
      && response.status === "connecting"
      && typeof response.provider === "string"
      && typeof response.attempt_id === "string"
      && typeof response.authorization_url === "string"
    ) {
      return {
        providerId: normalizeProviderId(response.provider),
        status: "connecting",
        attemptId: response.attempt_id,
        authorizationUrl: response.authorization_url,
      } satisfies ProviderAuthorization;
    }
    return normalizeProviderConnection(response);
  },

  async getOAuthConnectionStatus(providerId, attemptId, signal) {
    const response = await requestJson<unknown>(
      `/api/providers/${encodeURIComponent(providerId)}/oauth/status/${encodeURIComponent(attemptId)}`,
      { signal },
    );
    if (
      !isRecord(response)
      || typeof response.provider !== "string"
      || !["connecting", "connected", "error"].includes(String(response.status))
    ) {
      throw new Error("Backend returned an invalid OAuth status.");
    }
    return {
      providerId: normalizeProviderId(response.provider),
      status: response.status as OAuthConnectionStatus["status"],
      error: typeof response.error === "string" ? response.error : undefined,
    };
  },
};
