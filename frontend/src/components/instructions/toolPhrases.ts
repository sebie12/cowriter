/** What each chat tool lets the model do, in the student's words. */
const TOOL_PHRASES: Record<string, string> = {
  find_in_documents: "search your sources for exact words",
  search_documents: "search your sources by meaning",
  read_document: "read a source",
  list_documents: "list your sources",
  read_file: "read the files in the project folder",
  list_files: "list the files in the project folder",
  save_memory: "save memories",
  update_project_settings: "change the title and writing settings",
};

export function toolPhrase(tool: string) {
  return TOOL_PHRASES[tool] ?? tool;
}

/** The section's tools that `text` no longer mentions by name, so the model may stop using them. */
export function droppedTools(tools: string[], text: string) {
  return tools.filter((tool) => !new RegExp(`\\b${tool}\\b`).test(text));
}
