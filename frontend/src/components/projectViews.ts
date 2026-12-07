export type ProjectView = "work" | "documents" | "chat" | "memories" | "instructions";

/** The project's tabs, in sidebar order; Ctrl+1…5 follow this order too. */
export const PROJECT_VIEWS: Array<{ id: ProjectView; label: string; description: string }> = [
  { id: "work", label: "Work", description: "Your draft, with proofreading" },
  { id: "documents", label: "Documents", description: "The sources you cite, read page by page" },
  { id: "chat", label: "Chat", description: "Ask about your sources and draft" },
  { id: "memories", label: "Memories", description: "What the assistant remembers about this project" },
  { id: "instructions", label: "Instructions", description: "How the chat and proofreader should write" },
];
