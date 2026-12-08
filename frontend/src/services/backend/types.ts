import type {
  ChatRequest,
  ConversationStats,
  CreateProjectInput,
  DocumentDetailsInput,
  DocumentEmbeddingStatus,
  DocumentPage,
  DocumentSearchHit,
  DraftDocument,
  Project,
  Memory,
  MemoryInput,
  ProjectSettingsSuggestion,
  ProjectSettingsSuggestionRequest,
  ProjectUpdate,
  PromptSection,
  ProofreadIssue,
  ProofreadRequest,
  ProofreadResult,
  ProjectDocument,
  ModelUsage,
  ToolCall,
} from "../../types";
import type {
  ConnectProviderInput,
  OAuthConnectionStatus,
  ProviderAuthorization,
  ProviderConnection,
  ProviderModel,
  SupportedProvider,
} from "../../types/providers";

export type ChatStreamEvent =
  | { type: "assistant_start"; messageId: string; createdAt: string }
  | { type: "assistant_delta"; messageId: string; content: string }
  | { type: "assistant_end"; messageId: string; finishedAt: string }
  | { type: "tool_call"; toolCall: ToolCall }
  | { type: "usage"; usage: ModelUsage }
  | { type: "done" };

export interface CowriterApi {
  listProjects(signal?: AbortSignal): Promise<Project[]>;
  createProject(input: CreateProjectInput, signal?: AbortSignal): Promise<Project>;
  openProject(projectId: string, signal?: AbortSignal): Promise<void>;
  saveDraft(projectId: string, draft: DraftDocument | null, signal?: AbortSignal): Promise<void>;
  /** Deletes the project's chat (messages and tool calls); the next message starts a new one. */
  deleteChat(projectId: string, signal?: AbortSignal): Promise<void>;
  /** Token use per model and tool use of the project's chat. */
  getConversationStats(projectId: string, signal?: AbortSignal): Promise<ConversationStats>;
  listDocuments(projectId: string, signal?: AbortSignal): Promise<ProjectDocument[]>;
  /** Uploads one file; rejects with DuplicateDocumentError when the project already has it. */
  uploadDocument(projectId: string, file: File, signal?: AbortSignal): Promise<ProjectDocument>;
  /** Queues a document's text extraction again, e.g. after a failure. */
  reindexDocument(projectId: string, documentId: number, signal?: AbortSignal): Promise<ProjectDocument>;
  deleteDocument(projectId: string, documentId: number, signal?: AbortSignal): Promise<void>;
  /** Saves the student's own title, authors, year or language for a source. */
  updateDocumentDetails(
    projectId: string,
    documentId: number,
    details: DocumentDetailsInput,
    signal?: AbortSignal,
  ): Promise<ProjectDocument>;
  /** A read document's extracted text, page by page. */
  getDocumentPages(projectId: string, documentId: number, signal?: AbortSignal): Promise<DocumentPage[]>;
  /** Searches one source by its words, the way chat's find_in_documents does. */
  searchDocument(projectId: string, documentId: number, query: string, signal?: AbortSignal): Promise<DocumentSearchHit[]>;
  /** Opens the uploaded file in the computer's own viewer. */
  openDocument(projectId: string, documentId: number, signal?: AbortSignal): Promise<void>;
  /** The project's embedding model for semantic document search, and how far embedding got. */
  getDocumentEmbedding(projectId: string, signal?: AbortSignal): Promise<DocumentEmbeddingStatus>;
  /** Picks the embedding model (null turns semantic search off); saving it again retries. */
  setDocumentEmbedding(
    projectId: string,
    choice: { connectionId: number; model: string } | null,
    signal?: AbortSignal,
  ): Promise<DocumentEmbeddingStatus>;
  /** Partial update of the title, writing settings and prompt overrides. */
  updateProject(projectId: string, update: ProjectUpdate, signal?: AbortSignal): Promise<Project>;
  /** The chat prompt's replaceable sections and their default text. */
  listPromptSections(signal?: AbortSignal): Promise<PromptSection[]>;
  listMemories(projectId: string, signal?: AbortSignal): Promise<Memory[]>;
  createMemory(projectId: string, input: MemoryInput, signal?: AbortSignal): Promise<Memory>;
  /** Partial update: only the given fields change. */
  updateMemory(
    projectId: string,
    memoryId: number,
    changes: Partial<MemoryInput>,
    signal?: AbortSignal,
  ): Promise<Memory>;
  deleteMemory(projectId: string, memoryId: number, signal?: AbortSignal): Promise<void>;
  proofread(input: ProofreadRequest, signal?: AbortSignal): Promise<ProofreadResult>;
  /** Model suggestions for a new project's name and writing settings; nothing is saved. */
  suggestProjectSettings(
    input: ProjectSettingsSuggestionRequest,
    signal?: AbortSignal,
  ): Promise<ProjectSettingsSuggestion>;
  streamChat(
    input: ChatRequest,
    onEvent: (event: ChatStreamEvent) => void,
    signal?: AbortSignal,
  ): Promise<void>;
  listProviders(signal?: AbortSignal): Promise<SupportedProvider[]>;
  listProviderConnections(signal?: AbortSignal): Promise<ProviderConnection[]>;
  listModels(connectionId: number, signal?: AbortSignal): Promise<ProviderModel[]>;
  /** The connection's models that can embed text (for semantic document search). */
  listEmbeddingModels(connectionId: number, signal?: AbortSignal): Promise<ProviderModel[]>;
  /** Removes a connection and the credentials stored for it. */
  deleteProviderConnection(connectionId: number, signal?: AbortSignal): Promise<void>;
  connectProvider(
    input: ConnectProviderInput,
    signal?: AbortSignal,
  ): Promise<ProviderConnection | ProviderAuthorization>;
  getOAuthConnectionStatus(
    providerId: string,
    attemptId: string,
    signal?: AbortSignal,
  ): Promise<OAuthConnectionStatus>;
}

/** The project already has a file with the same contents. */
export class DuplicateDocumentError extends Error {
  constructor(message: string, readonly existing: ProjectDocument | null) {
    super(message);
    this.name = "DuplicateDocumentError";
  }
}
