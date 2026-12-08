export type MessageRole = "user" | "assistant";

export interface Message {
  kind: "message";
  id: string;
  role: MessageRole;
  content: string;
  createdAt: string;
  status?: "streaming" | "complete" | "stopped" | "error";
}

export type ToolCallStatus = "pending" | "running" | "completed" | "failed";

export interface ToolCall {
  kind: "tool-call";
  id: string;
  providerCallId: string | null;
  toolName: string;
  input: unknown;
  output: unknown | null;
  status: ToolCallStatus;
  error: string | null;
  calledAt: string;
  finishedAt: string | null;
  /** The model that asked for the call; null for calls recorded before this was tracked. */
  provider: string | null;
  model: string | null;
}

export type ConversationItem = Message | ToolCall;

/** Token use of one provider call, as streamed by the chat. */
export interface ModelUsage {
  provider: string;
  model: string;
  promptTokens: number | null;
  completionTokens: number | null;
}

export interface ModelStats {
  provider: string | null;
  /** Null groups tool calls made before models were recorded. */
  model: string | null;
  calls: number;
  promptTokens: number;
  completionTokens: number;
  totalTokens: number;
  tools: Record<string, number>;
}

/** Token and tool use of a project's chat. */
export interface ConversationStats {
  totalTokens: number;
  promptTokens: number;
  completionTokens: number;
  models: ModelStats[];
  tools: Record<string, number>;
  /** Replies saved before token use was recorded. */
  untrackedReplies: number;
}

/** TipTap/ProseMirror document JSON as stored by the backend. */
export interface DraftDocument {
  type: "doc";
  content?: unknown[];
  [key: string]: unknown;
}

/** A project's structured writing settings; `Project.writingContext` is the prose rendered from them. */
export interface ProjectContextValue {
  tone:
    | "Academic"
    | "Neutral"
    | "Persuasive"
    | "Analytical"
    | "Conversational";

  writingStyle:
    | "Formal"
    | "Clear"
    | "Concise"
    | "Descriptive"
    | "Creative";

  academicLevel:
    | "Undergraduate"
    | "Masters"
    | "Doctoral"
    | "Other";

  language: "English" | "Portuguese" | "Spanish";

  essayType:
    | "Argumentative"
    | "Expository"
    | "Descriptive"
    | "Narrative"
    | "Analytical";

  additionalInstructions?: string;
}

/** One replaceable section of the chat model's system prompt. */
export interface PromptSection {
  key: string;
  label: string;
  description: string;
  defaultText: string;
  /** Tools the default text tells the model how to use. */
  tools: string[];
}

export interface ProjectUpdate {
  title?: string;
  settings?: ProjectContextValue;
  /** Replaced prompt sections by key; omitted sections use the default. */
  promptOverrides?: Record<string, string>;
  /** A new folder for the project, e.g. after the old one was moved. */
  path?: string;
}

export interface Project {
  id: string;
  title: string;
  path: string | null;
  /** The project has a folder, but it no longer exists on disk. */
  pathMissing: boolean;
  writingContext: string | null;
  settings: ProjectContextValue | null;
  promptOverrides: Record<string, string>;
  draft: DraftDocument | null;
  createdAt: string;
  updatedAt: string;
  conversationItems: ConversationItem[];
}

export interface CreateProjectInput {
  name: string;
  writingContext: {
    tone: string;
    writingStyle: string;
    academicLevel: string;
    language: string;
    essayType: string;
    additionalInstructions?: string;
  } | null;
  path: string | null;
}

/** Asks the selected model to fill a new project's name and writing settings. */
export interface ProjectSettingsSuggestionRequest {
  connectionId: number;
  provider: string;
  model: string;
  /** The user's short description of the project, if any. */
  brief: string | null;
  /** The chosen project folder; its main LaTeX essay is read when there is one. */
  path: string | null;
}

/** The model's suggestions; fields it gave nothing usable for are null. Never includes additional instructions. */
export interface ProjectSettingsSuggestion {
  title: string | null;
  settings: { [K in Exclude<keyof ProjectContextValue, "additionalInstructions">]: ProjectContextValue[K] | null };
  /** Folder-relative path of the essay the suggestions were based on, if any. */
  essayFile: string | null;
}

export interface ProjectFileEntry {
  name: string;
  kind: "file" | "directory";
}

export interface ProjectSourceFile {
  name: string;
  relativePath: string;
}

export interface ChatRequest {
  projectId: string;
  connectionId: number;
  provider: string;
  model: string;
  message: string;
  projectTitle?: string;
  projectDescription?: string;
  systemPrompt?: string;
  history?: Array<Pick<Message, "role" | "content">>;
}

/** A source file the user uploaded to a project; stored raw for now. */
export interface ProjectDocument {
  id: number;
  filename: string;
  /** Lower-case extension without the dot, e.g. "pdf". */
  extension: string;
  contentType: string;
  sizeBytes: number;
  createdAt: string;
  /** Background text extraction and search indexing. */
  indexStatus: DocumentIndexStatus;
  /** Why indexing failed, readable by the user. */
  indexError: string | null;
  /** How the text was obtained; "layout" or "text-layer" PDFs may have flattened tables. */
  extraction: string | null;
  pagesDone: number;
  pageCount: number | null;
  /** Bibliographic details: guesses read from the file ("file") until the student edits them ("user"). */
  title: string | null;
  authors: string[];
  year: number | null;
  /** Language code such as "pt", or null when it couldn't be told. */
  language: string | null;
  detailsSource: "file" | "user" | null;
}

/** The fields of a source's details the student can edit; absent fields stay as they are. */
export interface DocumentDetailsInput {
  title?: string | null;
  authors?: string[];
  year?: number | null;
  language?: string | null;
}

/** One page of a document's extracted text, as chat's tools read it. */
export interface DocumentPage {
  number: number;
  text: string;
}

/** A passage found inside one source. */
export interface DocumentSearchHit {
  kind: string;
  /** "3" or "3-4". */
  pages: string;
  firstPage: number;
  text: string;
  offset: number;
}

export type DocumentIndexStatus = "pending" | "extracting" | "ready" | "failed";

export type EmbeddingState = "off" | "embedding" | "ready" | "failed";

/** The project's embedding model for searching documents by meaning, and its progress. */
export interface DocumentEmbeddingStatus {
  state: EmbeddingState;
  connectionId: number | null;
  model: string | null;
  /** Passages of ready documents that have a vector, out of `total`. */
  embedded: number;
  total: number;
  error: string | null;
}

/** A fact the chat model (or the user) saved about a project; hidden ones stay out of its prompt. */
export interface Memory {
  id: number;
  topic: string;
  content: string;
  hidden: boolean;
  createdAt: string;
  updatedAt: string;
}

export interface MemoryInput {
  topic: string;
  content: string;
  hidden?: boolean;
}

export type ProofreadIssueType = "spelling" | "grammar" | "claim" | "style";

export interface ProofreadIssue {
  id: string;
  type: ProofreadIssueType;
  start: number;
  end: number;
  quote: string;
  explanation: string;
  suggestion: string | null;
}

export interface ProofreadTopic {
  /** False when the draft has nothing to do with the essay's topic. */
  onTopic: boolean;
  explanation: string;
}

export interface ProofreadResult {
  issues: ProofreadIssue[];
  /** The model's verdict on whether the draft fits the essay's topic; null without an essay. */
  topic: ProofreadTopic | null;
  /** Project-relative path of the essay the draft was compared with, if any. */
  essayFile: string | null;
  essayTruncated: boolean;
}

export interface ProofreadRequest {
  projectId: string;
  connectionId: number;
  provider: string;
  model: string;
  text: string;
}
