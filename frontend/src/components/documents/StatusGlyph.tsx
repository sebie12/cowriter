import type { StatusTone } from "./sourceFormat";

/** A drawn mark per status, so a state never rests on colour alone. */
export function StatusGlyph({ tone }: { tone: StatusTone }) {
  return (
    <svg className="status-glyph" viewBox="0 0 16 16" width="14" height="14" aria-hidden="true" fill="none">
      {tone === "ready" && (
        <>
          <circle cx="8" cy="8" r="6.25" stroke="currentColor" strokeWidth="1.5" />
          <path d="m5.3 8.2 1.8 1.8 3.6-3.8" stroke="currentColor" strokeWidth="1.5" strokeLinecap="round" strokeLinejoin="round" />
        </>
      )}
      {tone === "running" && (
        <>
          <circle cx="8" cy="8" r="6.25" stroke="currentColor" strokeWidth="1.5" strokeOpacity="0.35" />
          <path className="status-glyph-arc" d="M8 1.75a6.25 6.25 0 0 1 6.25 6.25" stroke="currentColor" strokeWidth="1.5" strokeLinecap="round" />
        </>
      )}
      {tone === "warning" && (
        <>
          <path d="M8 1.9 14.6 13.6H1.4Z" stroke="currentColor" strokeWidth="1.4" strokeLinejoin="round" />
          <path d="M8 6.3v3.4" stroke="currentColor" strokeWidth="1.5" strokeLinecap="round" />
          <circle cx="8" cy="11.6" r="0.85" fill="currentColor" />
        </>
      )}
      {tone === "failed" && (
        <>
          <circle cx="8" cy="8" r="6.25" stroke="currentColor" strokeWidth="1.5" />
          <path d="m5.8 5.8 4.4 4.4m0-4.4-4.4 4.4" stroke="currentColor" strokeWidth="1.5" strokeLinecap="round" />
        </>
      )}
    </svg>
  );
}
