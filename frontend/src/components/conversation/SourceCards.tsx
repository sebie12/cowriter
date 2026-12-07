import { useState } from "react";
import type { ToolCall } from "../../types";
import { MarkdownContent } from "../MarkdownContent";
import { useSourceLinks } from "../documents/SourceLinks";
import { sourceCitation } from "../documents/sourceFormat";

/** The document tools whose results are shown as cards instead of raw JSON. */
export const SOURCE_TOOLS = new Set(["find_in_documents", "search_documents", "read_document"]);

const VISIBLE_HITS = 3;
// Longer passages start folded so a search doesn't push the answer off screen.
const FOLD_CHARS = 700;

export type CardKind = "table" | "formula" | "passage" | "reading";

export interface SourceCard {
  key: string;
  kind: CardKind;
  /** The project document it came from, when the tool result says (older results only name the file). */
  documentId: number | null;
  filename: string;
  pages: string | null;
  /** The first page it is on, to open the source there. */
  page: number | null;
  text: string;
  continues: boolean;
}

export interface SourceResult {
  search: string | null;
  cards: SourceCard[];
  note: string | null;
}

function asRecord(value: unknown): Record<string, unknown> | null {
  if (typeof value === "string") {
    try {
      return asRecord(JSON.parse(value));
    } catch {
      return null;
    }
  }
  return typeof value === "object" && value !== null && !Array.isArray(value)
    ? value as Record<string, unknown>
    : null;
}

function text(value: unknown): string | null {
  return typeof value === "string" && value.trim() ? value : null;
}

function firstPage(pages: unknown): number | null {
  const value = typeof pages === "number" ? pages : Number.parseInt(String(pages ?? ""), 10);
  return Number.isInteger(value) && value > 0 ? value : null;
}

function documentIdOf(value: unknown): number | null {
  return typeof value === "number" && Number.isInteger(value) ? value : null;
}

function pageLabel(pages: unknown): string | null {
  const value = typeof pages === "number" ? String(pages) : text(pages);
  if (!value) {
    return null;
  }
  const [first, last] = value.split("-");
  return last && last !== first ? `pp. ${first}–${last}` : `p. ${first}`;
}

/** A passage that is only display math (OCR'd formulas are stored as `$$ … $$`). */
function isFormula(content: string): boolean {
  const trimmed = content.trim();
  return /^\$\$[\s\S]+\$\$(\s*\(\d+\))?$/.test(trimmed) && trimmed.indexOf("$$", 2) === trimmed.lastIndexOf("$$");
}

function searchLabel(toolCall: ToolCall): string | null {
  const input = asRecord(toolCall.input);
  if (toolCall.toolName === "find_in_documents") {
    const query = text(input?.text);
    return query ? `Exact words: “${query}”` : null;
  }
  if (toolCall.toolName === "search_documents") {
    const query = text(input?.query);
    return query ? `By meaning: “${query}”` : null;
  }
  return null;
}

/** The cards for a finished document tool call, or null when it isn't one or can't be read. */
export function sourceResult(toolCall: ToolCall): SourceResult | null {
  if (!SOURCE_TOOLS.has(toolCall.toolName) || toolCall.status !== "completed") {
    return null;
  }
  const output = asRecord(toolCall.output);
  if (!output) {
    return null;
  }
  const note = text(output.note);
  const search = searchLabel(toolCall);

  if (toolCall.toolName === "read_document") {
    const content = text(output.content);
    const filename = text(output.filename);
    if (!content || !filename) {
      return null;
    }
    return {
      search,
      note,
      cards: [{
        key: `${filename}-${String(output.offset ?? 0)}`,
        kind: "reading",
        documentId: documentIdOf(output.document_id),
        filename,
        pages: pageLabel(output.page),
        page: firstPage(output.page),
        text: content,
        continues: output.truncated === true,
      }],
    };
  }

  if (!Array.isArray(output.results)) {
    return null;
  }
  const cards = output.results.flatMap((item, index): SourceCard[] => {
    const hit = asRecord(item);
    const content = text(hit?.text);
    const filename = text(hit?.filename);
    if (!hit || !content || !filename) {
      return [];
    }
    return [{
      key: `${String(hit.document_id ?? filename)}-${String(hit.offset ?? index)}`,
      kind: hit.kind === "table" ? "table" : isFormula(content) ? "formula" : "passage",
      documentId: documentIdOf(hit.document_id),
      filename,
      pages: pageLabel(hit.pages),
      page: firstPage(hit.pages),
      text: content,
      continues: false,
    }];
  });
  return { search, note, cards };
}

const KIND_LABELS: Record<CardKind, string> = {
  table: "Table",
  formula: "Formula",
  passage: "Passage",
  reading: "Reading",
};

/** How a card names its source: "Flores et al. 2021" once the source's details are known. */
export function useSourceName() {
  const links = useSourceLinks();
  return (documentId: number | null, filename: string) => {
    const document = links?.find(documentId, filename);
    return document ? sourceCitation(document) : filename;
  };
}

function Card({ card }: { card: SourceCard }) {
  const foldable = card.kind !== "formula" && card.text.length > FOLD_CHARS;
  const [open, setOpen] = useState(false);
  const folded = foldable && !open;
  const links = useSourceLinks();
  const source = links?.find(card.documentId, card.filename) ?? null;
  const name = source ? sourceCitation(source) : card.filename;
  const where = [name, card.pages].filter(Boolean).join(", ");

  return (
    <figure className={`source-card source-card--${card.kind}`}>
      <figcaption className="source-card-label">
        <span className="source-card-kind">{KIND_LABELS[card.kind]}</span>
        {source && links ? (
          <button
            type="button"
            className="source-card-file source-card-open"
            title={`${source.title ?? card.filename}\nOpen in Documents${card.page ? ` at page ${card.page}` : ""}`}
            aria-label={`Open ${where} in Documents`}
            onClick={() => links.open(source.id, card.page)}
          >
            {name}
          </button>
        ) : (
          <span className="source-card-file" title={card.filename}>{name}</span>
        )}
        {card.pages && <span className="source-card-pages">{card.pages}</span>}
      </figcaption>
      <div className={`source-card-body${folded ? " source-card-body--folded" : ""}`}>
        <MarkdownContent content={card.text} className={card.kind === "passage" || card.kind === "reading" ? "source-quote" : undefined} />
      </div>
      {(foldable || card.continues) && (
        <div className="source-card-footer">
          {foldable && (
            <button type="button" className="source-card-toggle squircle" aria-expanded={open} onClick={() => setOpen((value) => !value)}>
              {open ? "Show less" : "Show more"}
            </button>
          )}
          {card.continues && <span className="source-card-continues">Continues in the document</span>}
        </div>
      )}
    </figure>
  );
}

export function SourceCards({ result }: { result: SourceResult }) {
  const [showAll, setShowAll] = useState(false);
  const visible = showAll ? result.cards : result.cards.slice(0, VISIBLE_HITS);
  const hidden = result.cards.length - visible.length;

  return (
    <div className="source-cards">
      {result.search && <p className="source-cards-search">{result.search}</p>}
      {result.note && <p className="source-cards-note" role="note">{result.note}</p>}
      {result.cards.length === 0
        ? !result.note && <p className="source-cards-empty">No matching passages.</p>
        : visible.map((card) => <Card key={card.key} card={card} />)}
      {hidden > 0 && (
        <button type="button" className="source-cards-more squircle" onClick={() => setShowAll(true)}>
          Show {hidden} more {hidden === 1 ? "result" : "results"}
        </button>
      )}
    </div>
  );
}
