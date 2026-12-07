import { useSyncExternalStore } from "react";
import type { ProjectContextValue } from "../../types";

/** A project's unsaved Instructions edits; fields left out are unchanged. */
export interface InstructionsDraft {
  title: string | null;
  settings: ProjectContextValue | null;
  sections: Record<string, string>;
  /** Whether any of it differs from what is saved, as the Instructions tab last worked out. */
  dirty: boolean;
}

const EMPTY: InstructionsDraft = { title: null, settings: null, sections: {}, dirty: false };

// Kept outside the tab so edits survive switching tabs or projects, and so closing the
// window can tell whether something would be lost.
const drafts = new Map<string, InstructionsDraft>();
const listeners = new Set<() => void>();

function emit() {
  listeners.forEach((listener) => listener());
}

function subscribe(listener: () => void) {
  listeners.add(listener);
  return () => listeners.delete(listener);
}

export function getDraft(projectId: string): InstructionsDraft {
  return drafts.get(projectId) ?? EMPTY;
}

export function updateDraft(projectId: string, update: (draft: InstructionsDraft) => InstructionsDraft) {
  drafts.set(projectId, update(getDraft(projectId)));
  emit();
}

export function clearDraft(projectId: string) {
  if (drafts.delete(projectId)) {
    emit();
  }
}

/** Projects with unsaved instructions. */
export function unsavedDraftCount() {
  return [...drafts.values()].filter((draft) => draft.dirty).length;
}

export function useInstructionsDraft(projectId: string) {
  return useSyncExternalStore(subscribe, () => getDraft(projectId));
}

export function useUnsavedDraftCount() {
  return useSyncExternalStore(subscribe, unsavedDraftCount);
}
