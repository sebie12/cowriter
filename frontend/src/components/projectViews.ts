export type ProjectView = "work" | "documents" | "chat" | "memories" | "instructions";

export const PROJECT_VIEWS: Array<{ id: ProjectView; label: string }> = [
  { id: "work", label: "Work" },
  { id: "documents", label: "Documents" },
  { id: "chat", label: "Chat" },
  { id: "memories", label: "Memories" },
  { id: "instructions", label: "Instructions" },
];
