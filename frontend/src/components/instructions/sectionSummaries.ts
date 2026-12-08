/**
 * What each chat prompt section's default text makes the chat do, in the student's words.
 * Keep in step with CHAT_PROMPT_SECTIONS in backend/prompts/System.py: a summary describes
 * the default only, so a section with the user's own text shows that text instead.
 */
export const SECTION_SUMMARIES: Record<string, string[]> = {
  assistant: [
    "Is helpful and curious, and answers concisely.",
    "Writes plain text rather than Markdown formatting.",
  ],
  project: [
    "Answers from what it remembers about the project first.",
    "Otherwise finds and reads your essay in the project folder.",
    "Saves lasting facts, like which file is your essay, as memories.",
  ],
  sources: [
    "Searches your sources before answering questions about them, or claims that need evidence.",
    "Cites each source as (file name, p. N).",
    "Says so when your sources don't answer the question, instead of guessing.",
  ],
  semantic_search: [
    "Searches by meaning for ideas, arguments, definitions and methods, even across languages.",
    "Searches for the exact words when it needs numbers, names, terms or quotes.",
  ],
  settings: [
    "Changes the title and writing settings when you ask it to.",
    "Suggests a fix when a setting looks wrong, and asks before changing it.",
    "Only says a setting changed once it really has.",
  ],
  rules: [
    "Checks its memories, the project files and the conversation before saying it doesn't know.",
    "Doesn't make up answers.",
    "Stays kind and respectful.",
  ],
};
