import { useEffect, useMemo, useState } from "react";
import { useMemories } from "../hooks/useMemories";
import type { DocumentsState } from "../hooks/useDocuments";
import { useDocumentEmbedding } from "../hooks/useDocumentEmbedding";
import { handleWindowDragMouseDown } from "../services/appWindow";
import type { ConversationStatsState } from "../hooks/useConversationStats";
import type { CowriterApi } from "../services/backend/types";
import type { DraftDocument, Project } from "../types";
import type { ProviderModel } from "../types/providers";
import { ChatTab } from "./chat/ChatTab";
import { DocumentsTab } from "./documents/DocumentsTab";
import { SourceLinksContext, type SourceLinks, type SourceOpenRequest } from "./documents/SourceLinks";
import { InstructionsTab } from "./instructions/InstructionsTab";
import { MemoriesTab } from "./memories/MemoriesTab";
import type { ProviderOption } from "./composer/ModelSelector";
import type { ProjectView } from "./projectViews";
import { WorkTab, type ProofreadTarget } from "./work/WorkTab";

interface WorkspaceProps {
  api: CowriterApi;
  project: Project;
  activeView: ProjectView;
  /** Switches tabs, e.g. to Documents when a chat source card is opened. */
  onSelectView: (view: ProjectView) => void;
  isSending: boolean;
  isThinking: boolean;
  /** The project's documents, loaded by App so the sidebar can show their status too. */
  documents: DocumentsState;
  error: string | null;
  providers: ProviderOption[];
  activeProviderId: number | null;
  models: ProviderModel[];
  selectedModelId: string | null;
  isModelsLoading: boolean;
  modelsError: string | null;
  proofreadTarget: ProofreadTarget | null;
  onSelectProvider: (providerId: number) => void;
  onSelectModel: (modelId: string) => void;
  onSendMessage: (message: string) => void;
  onStopMessage: () => void;
  onDeleteChat: (projectId: string) => Promise<void>;
  onDraftChange: (projectId: string, draft: DraftDocument) => void;
  onProjectUpdated: (project: Project) => void;
  /** The user's other projects, whose instructions can be copied into this one. */
  otherProjects: Project[];
  onOpenSettings: () => void;
  /** Opens Settings at the chat model choice. */
  onChooseModel: () => void;
  chatStats: ConversationStatsState;
}

export function Workspace({
  api,
  project,
  activeView,
  onSelectView,
  isSending,
  isThinking,
  documents,
  error,
  providers,
  activeProviderId,
  models,
  selectedModelId,
  isModelsLoading,
  modelsError,
  proofreadTarget,
  onSelectProvider,
  onSelectModel,
  onSendMessage,
  onStopMessage,
  onDeleteChat,
  onDraftChange,
  onProjectUpdated,
  otherProjects,
  onOpenSettings,
  onChooseModel,
  chatStats,
}: WorkspaceProps) {
  // Refreshes the passage count whenever a document finishes (or restarts) indexing.
  const documentsVersion = documents.documents
    .map((document) => `${document.id}:${document.indexStatus}`)
    .join(",");
  const embedding = useDocumentEmbedding(api, project.id, documentsVersion);
  const memories = useMemories(api, project.id, activeView === "memories");
  const [openRequest, setOpenRequest] = useState<SourceOpenRequest | null>(null);
  useEffect(() => setOpenRequest(null), [project.id]);

  const allDocuments = documents.documents;
  const sourceLinks = useMemo<SourceLinks>(() => ({
    find: (documentId, filename) => (
      (documentId !== null ? allDocuments.find((document) => document.id === documentId) : undefined)
      ?? allDocuments.find((document) => document.filename === filename)
      ?? null
    ),
    open: (documentId, page) => {
      setOpenRequest({ documentId, page, nonce: Date.now() });
      onSelectView("documents");
    },
  }), [allDocuments, onSelectView]);

  const composer = {
    onSend: onSendMessage,
    onStop: onStopMessage,
    isSending,
    canSend: Boolean(selectedModelId) && !isModelsLoading,
    needsModel: !selectedModelId && !isModelsLoading,
    onOpenSettings: onChooseModel,
  };

  return (
    <main className="workspace" data-phase="active" data-dialog-fallback-focus tabIndex={-1}>
      <header className="workspace-header" onMouseDown={handleWindowDragMouseDown}>
        <div className="workspace-title-row">
          <h1>{project.title}</h1>
        </div>
      </header>
      {error && (
        <div className="error-banner" role="alert">
          <span>{error}</span>
        </div>
      )}
      <SourceLinksContext.Provider value={sourceLinks}>
          <WorkTab
            key={project.id}
            api={api}
            project={project}
            isActive={activeView === "work"}
            proofreadTarget={proofreadTarget}
            modelSelection={{
              providers,
              activeProviderId,
              models,
              selectedModelId,
              isModelsLoading,
              modelsError,
              onSelectProvider,
              onSelectModel,
              onOpenSettings,
            }}
            onDraftChange={onDraftChange}
          />
          <DocumentsTab
            api={api}
            projectId={project.id}
            isActive={activeView === "documents"}
            documents={documents}
            embedding={embedding}
            providers={providers}
            openRequest={openRequest}
          />
          <ChatTab
            project={project}
            isActive={activeView === "chat"}
            isThinking={isThinking}
            canDeleteChat={!isSending}
            onDeleteChat={() => onDeleteChat(project.id)}
            composer={composer}
            stats={chatStats}
          />
          <MemoriesTab isActive={activeView === "memories"} memories={memories} />
          <InstructionsTab
            key={`instructions-${project.id}`}
            api={api}
            project={project}
            isActive={activeView === "instructions"}
            hasDocuments={documents.documents.length > 0}
            hasSemanticSearch={Boolean(embedding.status?.model)}
            onProjectUpdated={onProjectUpdated}
            otherProjects={otherProjects}
          />
      </SourceLinksContext.Provider>
    </main>
  );
}
