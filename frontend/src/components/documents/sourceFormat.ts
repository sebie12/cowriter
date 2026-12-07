import type { ProjectDocument } from "../../types";

/** The local OCR model that reads tables, formulas and scans (backend/documents/vision.py). */
export const OCR_MODEL = "hf.co/PaddlePaddle/PaddleOCR-VL-1.5-GGUF";

export const LANGUAGE_NAMES: Record<string, string> = {
  en: "English",
  pt: "Portuguese",
  es: "Spanish",
};

/** PDFs read without the OCR model: searchable, but tables and formulas may be flattened. */
export function isFlattened(document: ProjectDocument) {
  return document.indexStatus === "ready"
    && document.extension === "pdf"
    && (document.extraction === "layout" || document.extraction === "text-layer");
}

/** "Flores" from "Maria Assunção Flores" or "Flores, Maria A.". */
export function surname(author: string): string {
  const trimmed = author.trim();
  if (trimmed.includes(",")) {
    return trimmed.split(",")[0].trim();
  }
  const words = trimmed.split(/\s+/);
  return words[words.length - 1] ?? trimmed;
}

/** "Flores", "Flores & Simão" or "Flores et al.", or null without authors. */
export function authorsShort(authors: string[]): string | null {
  if (authors.length === 0) {
    return null;
  }
  if (authors.length === 1) {
    return surname(authors[0]);
  }
  if (authors.length === 2) {
    return `${surname(authors[0])} & ${surname(authors[1])}`;
  }
  return `${surname(authors[0])} et al.`;
}

/** How a source is named in short, like a citation: "Flores et al. 2021", else its title or filename. */
export function sourceCitation(document: ProjectDocument): string {
  const authors = authorsShort(document.authors);
  if (authors) {
    return document.year ? `${authors} ${document.year}` : authors;
  }
  if (document.title) {
    return document.year ? `${document.title} (${document.year})` : document.title;
  }
  return document.filename;
}

/** The row's two lines: who and when (strong), then what. */
export function sourceHeading(document: ProjectDocument): { lead: string; title: string | null } {
  const authors = authorsShort(document.authors);
  if (authors) {
    return {
      lead: document.year ? `${authors} (${document.year})` : authors,
      title: document.title,
    };
  }
  if (document.title) {
    return { lead: document.title, title: document.year ? String(document.year) : null };
  }
  return { lead: document.filename, title: null };
}

export type StatusTone = "running" | "ready" | "warning" | "failed";

export interface SourceStatus {
  tone: StatusTone;
  label: string;
  /** Pages read so far, 0–1, while reading. */
  progress: number | null;
}

export function sourceStatus(document: ProjectDocument, queuePosition: number | null): SourceStatus {
  switch (document.indexStatus) {
    case "pending":
      return {
        tone: "running",
        label: queuePosition && queuePosition > 1 ? `Queued, ${ordinal(queuePosition)} in line` : "Queued",
        progress: null,
      };
    case "extracting":
      return document.pageCount
        ? {
          tone: "running",
          label: `Reading p. ${Math.min(document.pagesDone + 1, document.pageCount)} of ${document.pageCount}`,
          progress: document.pagesDone / document.pageCount,
        }
        : { tone: "running", label: "Reading…", progress: null };
    case "failed":
      return { tone: "failed", label: "Couldn’t be read", progress: null };
    case "ready":
      return isFlattened(document)
        ? { tone: "warning", label: "Ready, tables flattened", progress: null }
        : { tone: "ready", label: "Ready", progress: null };
  }
}

function ordinal(value: number) {
  const tens = value % 100;
  if (tens >= 11 && tens <= 13) {
    return `${value}th`;
  }
  return `${value}${["th", "st", "nd", "rd"][value % 10] ?? "th"}`;
}

/** Why a document failed, in plain words with what to do, from the backend's message. */
export function failureHelp(document: ProjectDocument): string {
  const message = document.indexError ?? "";
  if (/password/i.test(message)) {
    return "The PDF is password-protected. Save a copy without the password and add that instead.";
  }
  if (/no text/i.test(message)) {
    return "No text was found in it. If it is a scan, install the OCR model (see below) and read it again.";
  }
  if (/could not be read|not a valid/i.test(message)) {
    return "The file looks damaged or isn’t really this type. Try exporting it again, then add the new copy.";
  }
  return message ? `${message} Try reading it again; if it keeps failing, export a fresh copy.` : "Reading stopped unexpectedly. Try reading it again.";
}

export function formatSize(bytes: number) {
  if (bytes < 1024) {
    return `${bytes} B`;
  }
  const units = ["KB", "MB", "GB"];
  let value = bytes / 1024;
  let unit = 0;
  while (value >= 1024 && unit < units.length - 1) {
    value /= 1024;
    unit += 1;
  }
  return `${value < 10 ? value.toFixed(1) : Math.round(value)} ${units[unit]}`;
}

export function formatAdded(value: string) {
  const date = new Date(value.endsWith("Z") || value.includes("+") ? value : `${value}Z`);
  return Number.isNaN(date.getTime())
    ? ""
    : date.toLocaleDateString(undefined, { year: "numeric", month: "short", day: "numeric" });
}

export function extractionLabel(document: ProjectDocument): string | null {
  switch (document.extraction) {
    case "layout-ocr":
      return "Text layer, with tables, formulas and scans read by the OCR model";
    case "layout":
      return "Text layer with page layout; the OCR model wasn’t available";
    case "text-layer":
      return "The PDF’s text layer only";
    case "pandoc":
      return "Converted from the document’s own structure";
    case "raw":
      return "Read as plain text";
    default:
      return null;
  }
}

/** "about 4 min left" from pages remaining and measured seconds per page. */
export function timeLeft(pagesLeft: number, secondsPerPage: number | null): string | null {
  if (!secondsPerPage || pagesLeft <= 0) {
    return null;
  }
  const seconds = pagesLeft * secondsPerPage;
  if (seconds < 60) {
    return "less than a minute left";
  }
  const minutes = Math.round(seconds / 60);
  return minutes < 90 ? `about ${minutes} min left` : `about ${Math.round(minutes / 60)} h left`;
}
