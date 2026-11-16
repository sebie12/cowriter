export type ProjectView = "work" | "research" | "chat" | "memories" | "instructions";

export const PROJECT_VIEWS: Array<{ id: ProjectView; label: string }> = [
  { id: "work", label: "Work" },
  { id: "research", label: "Research" },
  { id: "chat", label: "Chat" },
  { id: "memories", label: "Memories" },
  { id: "instructions", label: "Instructions" },
];
