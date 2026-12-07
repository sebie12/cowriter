/**
 * What the chat says while a tool runs, by tool name. Edit the phrases here; a tool that
 * isn't listed shows the fallback. The tools are defined in the backend
 * (`services/document_tools.py`, `services/project_settings.py`, `services/memory_service.py`,
 * `tools/files.py`).
 */
export const TOOL_ACTIVITY: Record<string, string> = {
  find_in_documents: "Looking through your documents…",
  search_documents: "Searching your sources for related ideas…",
  read_document: "Reading the source…",
  list_documents: "Checking which sources you've uploaded…",
  read_file: "Reading your project files…",
  list_files: "Looking at your project's folder…",
  save_memory: "Saving this to the project's memories…",
  update_project_settings: "Updating the project settings…",
};

export const TOOL_ACTIVITY_FALLBACK = "Working on it…";

export function toolActivity(toolName: string): string {
  return TOOL_ACTIVITY[toolName] ?? TOOL_ACTIVITY_FALLBACK;
}
