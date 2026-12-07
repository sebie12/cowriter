import { useId, useState } from "react";
import type { ToolCall } from "../../types";
import { ChevronDownIcon, ChevronRightIcon } from "../ui/Icons";
import { IconSwap } from "../ui/IconSwap";
import { SourceCards, sourceResult, useSourceName, type CardKind, type SourceResult } from "./SourceCards";

const DISCLOSURE_ICONS = { closed: <ChevronRightIcon size={14} />, open: <ChevronDownIcon size={14} /> };

const KIND_NAMES: Record<CardKind, [string, string]> = {
  passage: ["passage", "passages"],
  reading: ["reading", "readings"],
  table: ["table", "tables"],
  formula: ["formula", "formulas"],
};

/** Each document tool's result, with cards an earlier result of the turn already showed removed. */
function dedupedResults(toolCalls: ToolCall[]): SourceResult[] {
  const seen = new Set<string>();
  return toolCalls.flatMap((toolCall) => {
    const result = sourceResult(toolCall);
    if (!result) {
      return [];
    }
    const cards = result.cards.filter((card) => {
      const key = `${card.kind === "reading" ? "r" : "h"}:${card.key}`;
      if (seen.has(key)) {
        return false;
      }
      seen.add(key);
      return true;
    });
    if (cards.length === 0 && result.cards.length > 0 && !result.note) {
      return [];
    }
    return [{ ...result, cards }];
  });
}

function summary(
  results: SourceResult[],
  nameOf: (documentId: number | null, filename: string) => string,
): { counts: string; files: string } {
  const counts = new Map<CardKind, number>();
  const files: string[] = [];
  for (const card of results.flatMap((result) => result.cards)) {
    counts.set(card.kind, (counts.get(card.kind) ?? 0) + 1);
    const name = nameOf(card.documentId, card.filename);
    if (!files.includes(name)) {
      files.push(name);
    }
  }
  const order: CardKind[] = ["passage", "reading", "table", "formula"];
  const parts = order
    .filter((kind) => counts.get(kind))
    .map((kind) => {
      const count = counts.get(kind) ?? 0;
      return `${count} ${KIND_NAMES[kind][count === 1 ? 0 : 1]}`;
    });
  const named = files.slice(0, 2).join(", ");
  return {
    counts: parts.join(", ") || "No matching passages",
    files: files.length > 2 ? `${named} +${files.length - 2}` : named,
  };
}

/** The passages, tables and readings the document tools returned for one reply, folded. */
export function SourcesStrip({ toolCalls }: { toolCalls: ToolCall[] }) {
  const [open, setOpen] = useState(false);
  const panelId = `sources-${useId().replace(/:/g, "")}`;
  const nameOf = useSourceName();
  const results = dedupedResults(toolCalls);
  if (results.length === 0) {
    return null;
  }
  const { counts, files } = summary(results, nameOf);

  return (
    <section className="sources-strip" data-open={open}>
      <button
        className="sources-strip-toggle squircle"
        type="button"
        aria-expanded={open}
        aria-controls={panelId}
        onClick={() => setOpen((value) => !value)}
      >
        <IconSwap className="sources-strip-chevron" active={open ? "open" : "closed"} icons={DISCLOSURE_ICONS} />
        <span className="sources-strip-title">Sources</span>
        <span className="sources-strip-counts">{counts}</span>
        {files && <span className="sources-strip-files" title={files}>{files}</span>}
      </button>
      <div id={panelId} className="sources-strip-body" hidden={!open}>
        {open && results.map((result, index) => <SourceCards key={index} result={result} />)}
      </div>
    </section>
  );
}
