import { useEffect, useMemo, useRef, useState } from "react";
import { Landing } from "./components/Landing";
import { ProjectModal } from "./components/projects/ProjectModal";
import { SettingsModal } from "./components/settings/SettingsModal";
import { Sidebar, type TabStatus } from "./components/Sidebar";
import { SIDEBAR_TEXT } from "./components/sidebar/sidebarText";
import { Workspace } from "./components/Workspace";
import { WindowControls } from "./components/ui/WindowControls";
import { PROJECT_VIEWS, type ProjectView } from "./components/projectViews";
import { useProviders } from "./hooks/useProviders";
import { useConversationStats } from "./hooks/useConversationStats";
import { projectFilesystemService } from "./services/projectFilesystem";
import { normalizeProjectSettings } from "./services/backend/cowriterApi";
import { isServerUnreachable, SERVER_UNREACHABLE_MESSAGE } from "./services/backend/http";
import type { CowriterApi } from "./services/backend/types";
import type { ConversationItem, CreateProjectInput, DraftDocument, Message, Project, ToolCall } from "./types";
import { canUseTools, type ProviderModel } from "./types/providers";
import { createId } from "./utils/ids";
import { useAppZoom } from "./hooks/useAppZoom";
import { isIndexing, useDocuments } from "./hooks/useDocuments";
import { useSidebarCollapse } from "./hooks/useSidebarCollapse";
import { unsavedDraftCount, useInstructionsDraft } from "./components/instructions/instructionDrafts";

const CHAT_PREFERENCES_KEY = "cowriter.chat-preferences.v1";
const DRAFT_SAVE_DELAY_MS = 800;

interface ChatPreferences {
  activeConnectionId: number | null;
  modelByConnectionId: Record<string, string>;
}

function loadChatPreferences(): ChatPreferences {
  try {
    const stored = JSON.parse(window.localStorage.getItem(CHAT_PREFERENCES_KEY) ?? "null") as unknown;
    if (typeof stored !== "object" || stored === null) {
      throw new Error("Invalid chat preferences.");
    }

    const candidate = stored as Partial<ChatPreferences>;
    const activeConnectionId = typeof candidate.activeConnectionId === "number"
      && Number.isInteger(candidate.activeConnectionId)
      && candidate.activeConnectionId > 0
      ? candidate.activeConnectionId
      : null;
    const modelByConnectionId = typeof candidate.modelByConnectionId === "object"
      && candidate.modelByConnectionId !== null
      ? Object.fromEntries(
        Object.entries(candidate.modelByConnectionId).filter(
          ([connectionId, modelId]) => /^\d+$/.test(connectionId) && typeof modelId === "string" && modelId.length > 0,
        ),
      )
      : {};

    return { activeConnectionId, modelByConnectionId };
  } catch {
    return { activeConnectionId: null, modelByConnectionId: {} };
  }
}

function createMessage(
  role: Message["role"],
  content: string,
  status: Message["status"] = "complete",
): Message {
  return {
    kind: "message",
    id: createId("message"),
    role,
    content,
    createdAt: new Date().toISOString(),
    status,
  };
}

function titleFromMessage(message: string): string {
  const normalized = message.trim().replace(/\s+/g, " ");
  if (!normalized) {
    return "Untitled project";
  }

  return normalized.length > 42 ? `${normalized.slice(0, 42)}...` : normalized;
}

export default function App({ api }: { api: CowriterApi }) {
  useAppZoom();
  const initialChatPreferencesRef = useRef<ChatPreferences | null>(null);
  if (initialChatPreferencesRef.current === null) {
    initialChatPreferencesRef.current = loadChatPreferences();
  }
  const initialChatPreferences = initialChatPreferencesRef.current;
  const [projects, setProjects] = useState<Project[]>([]);
  const [isProjectsLoading, setIsProjectsLoading] = useState(true);
  const [projectsError, setProjectsError] = useState<string | null>(null);
  // The server may not be up yet (the desktop app doesn't start it), so the list keeps retrying.
  const [isServerDown, setIsServerDown] = useState(false);
  const [projectsAttempt, setProjectsAttempt] = useState(0);
  const [isRetryingProjects, setIsRetryingProjects] = useState(false);
  const [selectedProjectId, setSelectedProjectId] = useState<string | null>(null);
  const [activeView, setActiveView] = useState<ProjectView>("work");
  const [isSettingsOpen, setIsSettingsOpen] = useState(false);
  const [isProjectModalOpen, setIsProjectModalOpen] = useState(false);
  const sidebar = useSidebarCollapse();
  const [isSending, setIsSending] = useState(false);
  const [sendingProjectId, setSendingProjectId] = useState<string | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [models, setModels] = useState<ProviderModel[]>([]);
  const [activeConnectionId, setActiveConnectionId] = useState<number | null>(
    initialChatPreferences.activeConnectionId,
  );
  const [modelByConnectionId, setModelByConnectionId] = useState<Record<string, string>>(
    initialChatPreferences.modelByConnectionId,
  );
  const [modelsConnectionId, setModelsConnectionId] = useState<number | null>(null);
  const [isModelsLoading, setIsModelsLoading] = useState(false);
  const [modelsError, setModelsError] = useState<string | null>(null);
  const isSendingRef = useRef(false);
  const chatControllerRef = useRef<AbortController | null>(null);
  const providerState = useProviders(api);
  const selectedProject = useMemo(
    () => projects.find((project) => project.id === selectedProjectId) ?? null,
    [projects, selectedProjectId],
  );
  const chatStats = useConversationStats(api, selectedProject?.id ?? null);
  // Loaded here rather than in the Documents tab, so the sidebar can show reading and failures from any tab.
  const documents = useDocuments(api, selectedProject?.id ?? null);
  const chatProviderIds = new Set(
    providerState.providers
      .filter((provider) => provider.chatSupported)
      .map((provider) => provider.id),
  );
  const connectedProviders = providerState.connections
    .filter((connection) => connection.status === "connected" && chatProviderIds.has(connection.providerId))
    .sort((firstConnection, secondConnection) => firstConnection.id - secondConnection.id);
  const activeConnection = providerState.connections.find(
    (connection) => connection.id === activeConnectionId
      && connectedProviders.some((candidate) => candidate.id === connection.id),
  ) ?? null;
  // Remembered so a replaced connection can be followed by the same provider's new one.
  const activeProviderIdRef = useRef<string | null>(null);
  if (activeConnection) {
    activeProviderIdRef.current = activeConnection.providerId;
  }
  const preferredModelId = activeConnection
    ? modelByConnectionId[String(activeConnection.id)] ?? null
    : null;
  const selectedModelId = activeConnection
    && modelsConnectionId === activeConnection.id
    && models.some((model) => model.id === preferredModelId)
    ? preferredModelId
    : null;

  useEffect(() => {
    const controller = new AbortController();
    let retryTimer: number | null = null;

    void api.listProjects(controller.signal)
      .then((loadedProjects) => {
        setProjects(loadedProjects);
        setProjectsError(null);
        setIsServerDown(false);
      })
      .catch((loadError) => {
        if (loadError instanceof Error && loadError.name === "AbortError") {
          return;
        }
        const unreachable = isServerUnreachable(loadError);
        setIsServerDown(unreachable);
        setProjectsError(loadError instanceof Error ? loadError.message : "Could not load projects.");
        if (unreachable) {
          // Check again on its own: 2 s, 4 s, 8 s, then every 15 s.
          const delay = Math.min(15000, 2000 * 2 ** Math.min(projectsAttempt, 3));
          retryTimer = window.setTimeout(() => setProjectsAttempt((attempt) => attempt + 1), delay);
        }
      })
      .finally(() => {
        if (!controller.signal.aborted) {
          setIsProjectsLoading(false);
          setIsRetryingProjects(false);
        }
      });

    return () => {
      controller.abort();
      if (retryTimer !== null) {
        window.clearTimeout(retryTimer);
      }
    };
  }, [api, projectsAttempt]);

  const retryProjects = () => {
    setIsRetryingProjects(true);
    setProjectsAttempt((attempt) => attempt + 1);
  };

  useEffect(() => {
    if (providerState.isLoading || providerState.isRefreshing || providerState.error) {
      return;
    }

    // A replaced connection (a new API key) keeps the same provider in use.
    setActiveConnectionId((currentConnectionId) => (
      connectedProviders.some((connection) => connection.id === currentConnectionId)
        ? currentConnectionId
        : (connectedProviders.find((connection) => connection.providerId === activeProviderIdRef.current)
          ?? connectedProviders[0])?.id ?? null
    ));
  }, [
    providerState.isLoading,
    providerState.isRefreshing,
    providerState.error,
    providerState.providers,
    providerState.connections,
  ]);

  useEffect(() => {
    try {
      window.localStorage.setItem(CHAT_PREFERENCES_KEY, JSON.stringify({
        activeConnectionId,
        modelByConnectionId,
      } satisfies ChatPreferences));
    } catch {
      // Preferences remain available for the current session when storage is unavailable.
    }
  }, [activeConnectionId, modelByConnectionId]);

  useEffect(() => {
    if (!activeConnection) {
      setModels([]);
      setModelsConnectionId(null);
      setModelsError(null);
      setIsModelsLoading(false);
      return;
    }

    const controller = new AbortController();
    const connectionId = activeConnection.id;
    const previousModelId = modelByConnectionId[String(connectionId)] ?? null;
    setModels([]);
    setModelsConnectionId(null);
    setIsModelsLoading(true);
    setModelsError(null);

    void api.listModels(connectionId, controller.signal)
      .then((nextModels) => {
        // Keep the saved choice; otherwise never default by list order (Ollama may list an OCR model
        // first): take the first model that can use tools, which the chat and proofreading need.
        const nextModelId = nextModels.some((model) => model.id === previousModelId)
          ? previousModelId
          : (nextModels.find(canUseTools) ?? nextModels[0])?.id ?? null;
        setModels(nextModels);
        setModelsConnectionId(connectionId);
        setModelByConnectionId((currentModels) => {
          if (nextModelId) {
            return { ...currentModels, [String(connectionId)]: nextModelId };
          }
          return currentModels;
        });
      })
      .catch((loadError) => {
        if (loadError instanceof Error && loadError.name === "AbortError") {
          return;
        }
        setModels([]);
        setModelsConnectionId(null);
        setModelsError(loadError instanceof Error ? loadError.message : "Could not load provider models.");
      })
      .finally(() => {
        if (!controller.signal.aborted) {
          setIsModelsLoading(false);
        }
      });

    return () => controller.abort();
  }, [api, activeConnection?.id, activeConnection?.endpointUrl, activeConnection?.updatedAt, providerState.refreshVersion]);

  const appendProjectConversationItems = (
    projectId: string,
    items: ConversationItem[],
    title?: string,
  ) => {
    const timestamp = new Date().toISOString();

    setProjects((currentProjects) =>
      currentProjects.map((project) => {
        if (project.id !== projectId) {
          return project;
        }

        return {
          ...project,
          title: title ?? project.title,
          updatedAt: timestamp,
          conversationItems: [...project.conversationItems, ...items],
        };
      }),
    );
  };

  const startProjectAssistantMessage = (projectId: string, message: Message) => {
    const timestamp = new Date().toISOString();
    setProjects((currentProjects) => currentProjects.map((project) => {
      if (project.id !== projectId || project.conversationItems.some((item) => item.id === message.id)) {
        return project;
      }
      return {
        ...project,
        updatedAt: timestamp,
        conversationItems: [...project.conversationItems, message],
      };
    }));
  };

  const appendToProjectMessage = (projectId: string, messageId: string, content: string) => {
    const timestamp = new Date().toISOString();

    setProjects((currentProjects) =>
      currentProjects.map((project) => project.id === projectId
        ? {
            ...project,
            updatedAt: timestamp,
            conversationItems: project.conversationItems.map((item) => (
              item.kind === "message" && item.id === messageId
                ? { ...item, content: item.content + content }
                : item
            )),
          }
        : project),
    );
  };

  const updateProjectMessageStatus = (
    projectId: string,
    messageId: string,
    status: NonNullable<Message["status"]>,
  ) => {
    const timestamp = new Date().toISOString();
    setProjects((currentProjects) => currentProjects.map((project) => project.id === projectId
      ? {
          ...project,
          updatedAt: timestamp,
          conversationItems: project.conversationItems.map((item) => (
            item.kind === "message" && item.id === messageId
              ? { ...item, status }
              : item
          )),
        }
      : project));
  };

  /** Mirror a successful chat-made settings change so the next message uses it. */
  const applyProjectSettingsChange = (projectId: string, toolCall: ToolCall) => {
    if (toolCall.toolName !== "update_project_settings" || toolCall.status !== "completed") {
      return;
    }
    const output = toolCall.output;
    if (typeof output !== "object" || output === null) {
      return;
    }
    const { name, description, settings } = output as {
      name?: unknown;
      description?: unknown;
      settings?: unknown;
    };
    setProjects((currentProjects) => currentProjects.map((project) => project.id === projectId
      ? {
          ...project,
          title: typeof name === "string" ? name : project.title,
          writingContext: typeof description === "string" ? description : project.writingContext,
          settings: normalizeProjectSettings(settings) ?? project.settings,
        }
      : project));
  };

  /** Apply a saved Instructions-tab update; the chat and draft stay as they are locally. */
  const handleProjectUpdated = (updated: Project) => {
    setProjects((currentProjects) => currentProjects.map((project) => project.id === updated.id
      ? {
          ...project,
          title: updated.title,
          writingContext: updated.writingContext,
          settings: updated.settings,
          promptOverrides: updated.promptOverrides,
          path: updated.path,
          pathMissing: updated.pathMissing,
          updatedAt: updated.updatedAt,
        }
      : project));
  };

  const upsertProjectToolCall = (projectId: string, toolCall: ToolCall) => {
    const timestamp = new Date().toISOString();
    setProjects((currentProjects) => currentProjects.map((project) => {
      if (project.id !== projectId) {
        return project;
      }
      const existingIndex = project.conversationItems.findIndex((item) => item.id === toolCall.id);
      if (existingIndex < 0) {
        return {
          ...project,
          updatedAt: timestamp,
          conversationItems: [...project.conversationItems, toolCall],
        };
      }
      return {
        ...project,
        updatedAt: timestamp,
        conversationItems: project.conversationItems.map((item, index) => (
          index === existingIndex ? toolCall : item
        )),
      };
    }));
  };

  const sendMessageToProject = async (activeProject: Project, trimmedContent: string) => {
    if (!activeConnection || !selectedModelId || isModelsLoading) {
      setError("Connect a provider and select a model before sending a message.");
      return;
    }

    isSendingRef.current = true;
    setError(null);
    setIsSending(true);

    const userMessage = createMessage("user", trimmedContent);
    const streamingMessageIds = new Set<string>();
    const shouldRenameProject = activeProject.title === "Untitled project"
      && activeProject.conversationItems.every((item) => item.kind !== "message");
    appendProjectConversationItems(
      activeProject.id,
      [userMessage],
      shouldRenameProject ? titleFromMessage(trimmedContent) : undefined,
    );
    setSendingProjectId(activeProject.id);
    const controller = new AbortController();
    chatControllerRef.current = controller;

    try {
      await api.streamChat(
        {
          projectId: activeProject.id,
          connectionId: activeConnection.id,
          provider: activeConnection.providerId,
          model: selectedModelId,
          message: trimmedContent,
          projectTitle: activeProject.title,
          projectDescription: activeProject.writingContext ?? undefined,
          history: activeProject.conversationItems
            .filter((item): item is Message => item.kind === "message" && item.content.trim().length > 0)
            .map(({ role, content: messageContent }) => ({ role, content: messageContent })),
        },
        (event) => {
          if (event.type === "assistant_start") {
            streamingMessageIds.add(event.messageId);
            startProjectAssistantMessage(activeProject.id, {
              kind: "message",
              id: event.messageId,
              role: "assistant",
              content: "",
              createdAt: event.createdAt,
              status: "streaming",
            });
          } else if (event.type === "assistant_delta") {
            appendToProjectMessage(activeProject.id, event.messageId, event.content);
          } else if (event.type === "assistant_end") {
            streamingMessageIds.delete(event.messageId);
            updateProjectMessageStatus(activeProject.id, event.messageId, "complete");
          } else if (event.type === "usage") {
            chatStats.applyUsage(activeProject.id, event.usage);
          } else if (event.type === "tool_call") {
            upsertProjectToolCall(activeProject.id, event.toolCall);
            applyProjectSettingsChange(activeProject.id, event.toolCall);
          } else if (event.type === "done") {
            for (const messageId of streamingMessageIds) {
              updateProjectMessageStatus(activeProject.id, messageId, "complete");
            }
            streamingMessageIds.clear();
          }
        },
        controller.signal,
      );
    } catch (requestError) {
      if (requestError instanceof Error && requestError.name === "AbortError") {
        for (const messageId of streamingMessageIds) {
          updateProjectMessageStatus(activeProject.id, messageId, "stopped");
        }
        return;
      }
      for (const messageId of streamingMessageIds) {
        updateProjectMessageStatus(activeProject.id, messageId, "error");
      }
      setError(
        requestError instanceof Error
          ? requestError.message
          : SERVER_UNREACHABLE_MESSAGE,
      );
    } finally {
      if (chatControllerRef.current === controller) {
        chatControllerRef.current = null;
      }
      isSendingRef.current = false;
      setIsSending(false);
      setSendingProjectId(null);
      // The stored totals replace the live count (and include calls whose events were cut off).
      chatStats.refresh();
    }
  };

  const handleSendMessage = async (content: string) => {
    const trimmedContent = content.trim();
    if (!trimmedContent || isSendingRef.current) {
      return;
    }
    if (!activeConnection || !selectedModelId || isModelsLoading) {
      setError("Connect a provider and select a model before sending a message.");
      return;
    }
    if (!selectedProject) {
      return;
    }
    await sendMessageToProject(selectedProject, trimmedContent);
  };

  const handleCreateProject = async (input: CreateProjectInput) => {
    const project = await api.createProject(input);
    setProjects((currentProjects) => [project, ...currentProjects]);
    setProjectsError(null);
    setSelectedProjectId(project.id);
    setIsSettingsOpen(false);
    setError(null);
  };

  const handleSelectProject = (projectId: string) => {
    setSelectedProjectId(projectId);
    setIsSettingsOpen(false);
    setIsProjectModalOpen(false);
    setError(null);

    void api.openProject(projectId).catch((openError) => {
      setError(openError instanceof Error ? openError.message : "Could not update the project's last-opened time.");
    });
  };

  const handleStopMessage = () => {
    chatControllerRef.current?.abort();
  };

  useEffect(() => () => chatControllerRef.current?.abort(), []);

  // In a browser, reloading or closing the tab asks first when instructions are unsaved.
  useEffect(() => {
    const onBeforeUnload = (event: BeforeUnloadEvent) => {
      if (unsavedDraftCount() > 0) {
        event.preventDefault();
      }
    };
    window.addEventListener("beforeunload", onBeforeUnload);
    return () => window.removeEventListener("beforeunload", onBeforeUnload);
  }, []);

  const pendingDraftSavesRef = useRef(new Map<string, { draft: DraftDocument; timer: number }>());

  const flushDraftSave = (projectId: string) => {
    const pending = pendingDraftSavesRef.current.get(projectId);
    if (!pending) {
      return;
    }
    window.clearTimeout(pending.timer);
    pendingDraftSavesRef.current.delete(projectId);
    void api.saveDraft(projectId, pending.draft).catch((saveError) => {
      setError(saveError instanceof Error ? `Could not save the draft: ${saveError.message}` : "Could not save the draft.");
    });
  };

  const handleDeleteChat = async (projectId: string) => {
    if (isSendingRef.current) {
      return;
    }
    try {
      await api.deleteChat(projectId);
    } catch (deleteError) {
      setError(deleteError instanceof Error ? deleteError.message : "Could not delete the chat.");
      return;
    }
    setError(null);
    setProjects((currentProjects) => currentProjects.map((project) => project.id === projectId
      ? { ...project, conversationItems: [] }
      : project));
    chatStats.refresh();
  };

  const handleDraftChange = (projectId: string, draft: DraftDocument) => {
    setProjects((currentProjects) => currentProjects.map((project) => (
      project.id === projectId ? { ...project, draft } : project
    )));
    const pending = pendingDraftSavesRef.current.get(projectId);
    if (pending) {
      window.clearTimeout(pending.timer);
    }
    const timer = window.setTimeout(() => flushDraftSave(projectId), DRAFT_SAVE_DELAY_MS);
    pendingDraftSavesRef.current.set(projectId, { draft, timer });
  };

  // Save pending drafts right away when the user leaves a project or closes the app.
  const flushDraftSaveRef = useRef(flushDraftSave);
  flushDraftSaveRef.current = flushDraftSave;
  useEffect(() => {
    const flushAll = () => {
      for (const projectId of Array.from(pendingDraftSavesRef.current.keys())) {
        flushDraftSaveRef.current(projectId);
      }
    };
    window.addEventListener("beforeunload", flushAll);
    return () => {
      window.removeEventListener("beforeunload", flushAll);
      flushAll();
    };
  }, []);

  useEffect(() => {
    for (const projectId of Array.from(pendingDraftSavesRef.current.keys())) {
      if (projectId !== selectedProjectId) {
        flushDraftSave(projectId);
      }
    }
  }, [selectedProjectId]);

  // Each project opens on the Work view.
  useEffect(() => {
    setActiveView("work");
  }, [selectedProjectId]);

  const openNewProject = () => {
    setIsSettingsOpen(false);
    setIsProjectModalOpen(true);
    setError(null);
  };

  const selectChatModel = (modelId: string) => {
    if (!activeConnection || !models.some((model) => model.id === modelId)) {
      return;
    }
    setModelByConnectionId((currentModels) => ({
      ...currentModels,
      [String(activeConnection.id)]: modelId,
    }));
  };

  const openSettings = () => {
    setIsSettingsOpen(true);
    setIsProjectModalOpen(false);
    setError(null);
  };

  const handleLocateFolder = async () => {
    if (!selectedProject) {
      return;
    }
    try {
      const folder = await projectFilesystemService.selectDirectory();
      if (folder) {
        handleProjectUpdated(await api.updateProject(selectedProject.id, { path: folder }));
      }
    } catch (locateError) {
      setError(locateError instanceof Error ? locateError.message : "Could not change the project's folder.");
    }
  };

  const isThinking = isSending && sendingProjectId === selectedProject?.id;
  const hasUnsavedInstructions = useInstructionsDraft(selectedProject?.id ?? "").dirty;
  const readingCount = documents.documents.filter(isIndexing).length
    + documents.uploads.filter((upload) => upload.state === "uploading").length;
  const failedCount = documents.documents.filter((document) => document.indexStatus === "failed").length;
  const tabStatus: Partial<Record<ProjectView, TabStatus>> = {};
  if (readingCount > 0) {
    tabStatus.documents = { tone: "running", count: readingCount, label: SIDEBAR_TEXT.reading(readingCount) };
  } else if (failedCount > 0) {
    tabStatus.documents = { tone: "failed", count: failedCount, label: SIDEBAR_TEXT.failed(failedCount) };
  }
  if (isThinking) {
    tabStatus.chat = { tone: "running", label: SIDEBAR_TEXT.replying };
  }
  if (hasUnsavedInstructions) {
    tabStatus.instructions = { tone: "unsaved", label: SIDEBAR_TEXT.unsaved };
  }
  const sidebarModel = activeConnection && selectedModelId
    ? {
        id: selectedModelId,
        name: selectedModelId.split("/").pop() || selectedModelId,
        local: activeConnection.providerId === "ollama",
        noTools: models.some((model) => model.id === selectedModelId && !canUseTools(model)),
      }
    : null;

  // Ctrl/Cmd+\ shows or hides the sidebar; Ctrl/Cmd+1…5 open a tab; Ctrl/Cmd+N starts a new
  // project and Ctrl/Cmd+, opens Settings, from the start screen or inside one. Not while a dialog is open.
  const shortcutStateRef = useRef({
    enabled: false, noDialog: false, toggle: sidebar.toggle, newProject: () => {}, settings: () => {},
  });
  shortcutStateRef.current = {
    enabled: selectedProject !== null && !isSettingsOpen && !isProjectModalOpen,
    noDialog: !isSettingsOpen && !isProjectModalOpen,
    toggle: sidebar.toggle,
    newProject: openNewProject,
    settings: openSettings,
  };
  useEffect(() => {
    const onKeyDown = (event: KeyboardEvent) => {
      const state = shortcutStateRef.current;
      if (!(event.ctrlKey || event.metaKey) || event.altKey || event.shiftKey) {
        return;
      }
      const noDialog = state.noDialog && !document.querySelector("[aria-modal='true']");
      if (event.key.toLowerCase() === "n" && noDialog) {
        event.preventDefault();
        state.newProject();
        return;
      }
      if (event.key === "," && noDialog) {
        event.preventDefault();
        state.settings();
        return;
      }
      if (!state.enabled) {
        return;
      }
      if (event.key === "\\") {
        event.preventDefault();
        state.toggle();
        return;
      }
      const index = Number(event.key) - 1;
      if (Number.isInteger(index) && index >= 0 && index < PROJECT_VIEWS.length) {
        event.preventDefault();
        setActiveView(PROJECT_VIEWS[index].id);
      }
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, []);

  const proofreadTarget = activeConnection && selectedModelId && !isModelsLoading
    ? { connectionId: activeConnection.id, provider: activeConnection.providerId, model: selectedModelId }
    : null;

  return (
    <div className="app-shell">
      <WindowControls />
      {selectedProject === null ? (
        <Landing
          projects={projects}
          isProjectsLoading={isProjectsLoading}
          projectsError={projectsError}
          isServerDown={isServerDown}
          model={sidebarModel}
          isModelLoading={providerState.isLoading || isModelsLoading}
          isRetrying={isRetryingProjects}
          onRetry={retryProjects}
          error={error}
          onNewProject={openNewProject}
          onSelectProject={handleSelectProject}
          onOpenSettings={openSettings}
        />
      ) : (
      <>
      <Sidebar
        collapsed={sidebar.collapsed}
        project={selectedProject}
        recentProjects={projects.filter((project) => project.id !== selectedProject.id).slice(0, 6)}
        activeView={activeView}
        settingsActive={isSettingsOpen}
        tabStatus={tabStatus}
        model={sidebarModel}
        canLocateFolder={projectFilesystemService.directorySelectionAvailable}
        onLocateFolder={() => void handleLocateFolder()}
        onNewProject={openNewProject}
        onShowAllProjects={() => {
          setSelectedProjectId(null);
          setError(null);
        }}
        onSelectProject={handleSelectProject}
        onOpenSettings={() => openSettings()}
        onChooseModel={openSettings}
        onSelectView={setActiveView}
        onToggleCollapsed={sidebar.toggle}
      />
      <Workspace
        api={api}
        project={selectedProject}
        activeView={activeView}
        isSending={isSending}
        isThinking={isThinking}
        documents={documents}
        error={error}
        providers={connectedProviders.map((connection) => ({
          id: connection.id,
          name: providerState.providers.find((provider) => provider.id === connection.providerId)?.name ?? connection.providerId,
          detail: connection.accountLabel,
          local: connection.providerId === "ollama",
        }))}
        activeProviderId={activeConnectionId}
        onSelectView={setActiveView}
        models={models}
        selectedModelId={selectedModelId}
        isModelsLoading={isModelsLoading}
        modelsError={modelsError}
        proofreadTarget={proofreadTarget}
        onSelectProvider={(connectionId) => {
          setModels([]);
          setModelsConnectionId(null);
          setActiveConnectionId(connectionId);
        }}
        onSelectModel={selectChatModel}
        onSendMessage={handleSendMessage}
        onStopMessage={handleStopMessage}
        onDeleteChat={handleDeleteChat}
        onDraftChange={handleDraftChange}
        onProjectUpdated={handleProjectUpdated}
        otherProjects={projects.filter((other) => other.id !== selectedProject.id)}
        onOpenSettings={() => openSettings()}
        onChooseModel={openSettings}
        chatStats={chatStats}
      />
      </>
      )}
      {isProjectModalOpen && (
        <ProjectModal
          filesystemService={projectFilesystemService}
          onCreateProject={handleCreateProject}
          modelTarget={proofreadTarget}
          onSuggestSettings={(input, signal) => api.suggestProjectSettings(input, signal)}
          onClose={() => setIsProjectModalOpen(false)}
        />
      )}
      {isSettingsOpen && (
        <SettingsModal
          providerState={providerState}
          activeConnectionId={activeConnectionId}
          selectionDisabled={isSending}
          onSelectActiveConnection={(connectionId) => {
            setModels([]);
            setModelsConnectionId(null);
            setActiveConnectionId(connectionId);
          }}
          chatModel={{
            models,
            selectedModelId,
            isLoading: isModelsLoading,
            error: modelsError,
            onSelectModel: selectChatModel,
          }}
          onClose={() => setIsSettingsOpen(false)}
        />
      )}
    </div>
  );
}
