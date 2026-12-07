import { createContext, useContext } from "react";
import type { ProjectDocument } from "../../types";

/** What chat's source cards need from the Documents tab: names for sources and a way to open one. */
export interface SourceLinks {
  /** The project's document for a card, by id when the tool result has one, else by filename. */
  find: (documentId: number | null, filename: string) => ProjectDocument | null;
  /** Switches to the Documents tab with the source's pages open at `page`. */
  open: (documentId: number, page: number | null) => void;
}

export const SourceLinksContext = createContext<SourceLinks | null>(null);

export function useSourceLinks() {
  return useContext(SourceLinksContext);
}

/** A request from elsewhere (a chat card) to show a source; `nonce` repeats the same request. */
export interface SourceOpenRequest {
  documentId: number;
  page: number | null;
  nonce: number;
}
