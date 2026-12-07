import "katex/dist/katex.min.css";
import ReactMarkdown, { type Components } from "react-markdown";
import rehypeKatex from "rehype-katex";
import remarkGfm from "remark-gfm";
import remarkMath from "remark-math";

const TEX_COMMAND = /\\[A-Za-z]+|[\^_]\{/;
const SEPARATOR_ROW = /^\|[\s:|-]+\|?\s*$/;

/** Inline math for `inner`; `escaped` when it came from markdown that doubled each backslash. */
function inlineMath(inner: string, escaped: boolean): string {
  const tex = escaped ? inner.replace(/\\\\/g, "\\") : inner;
  return `$$${tex.replace(/\s*\n\s*/g, " ").trim()}$$`;
}

/** True for a cell that is only a TeX value: no words once the commands are removed. */
function isBareTex(value: string): boolean {
  if (!value || value.includes("$$") || /\\\\?\(/.test(value) || !TEX_COMMAND.test(value)) {
    return false;
  }
  return !/[A-Za-z]{3,}/.test(value.replace(/\\+[A-Za-z]+/g, "").replace(/\{[^}]*\}/g, ""));
}

/**
 * OCR'd tables write values like `94 \\pm 2` or `166.0^{+5}_{-3}` as bare TeX, without
 * delimiters and with markdown-escaped backslashes: a cell that is only that becomes math.
 */
function tableRowMath(line: string): string {
  if (!line.startsWith("|") || SEPARATOR_ROW.test(line)) {
    return line;
  }
  return line
    .split(/(?<!\\)\|/)
    .map((cell) => (isBareTex(cell.trim()) ? ` ${inlineMath(cell.trim(), cell.includes("\\\\"))} ` : cell))
    .join("|");
}

/**
 * Rewrites the TeX delimiters our sources and models use into the `$$` that remark-math reads.
 *
 * - `\( … \)` (OCR'd PDFs, many models) becomes inline math, and so does `\\( … \\)`: the same
 *   delimiters with markdown-escaped backslashes, as OCR'd table cells store them.
 * - `\[ … \]` becomes display math only when it fills its own lines: LaTeX sources converted by
 *   pandoc also contain escaped brackets (`[\[sec:intro\]](#sec:intro)`) that are not math.
 * - Single `$` is never math, so prices ("$150/hour") and raw TeX that pandoc left in a `.tex`
 *   source stay as they were written.
 * - Pandoc writes converted subscripts as `r_(g)`; those underscores are escaped so two of them
 *   don't turn the text between into emphasis.
 *
 * Code blocks and inline code are left alone.
 */
export function prepareMath(content: string): string {
  return content
    .split(/(```[\s\S]*?(?:```|$)|`[^`\n]*`)/g)
    .map((part, index) => {
      if (index % 2 === 1) {
        return part;
      }
      return part
        .replace(/(?<!\\)_\(/g, "\\_(")
        .replace(/^[ \t]*\\\[([\s\S]+?)\\\][ \t]*$/gm, (_match, math: string) => `\n$$\n${math.trim()}\n$$\n`)
        .split("\n")
        .map(tableRowMath)
        .join("\n")
        .replace(/(\\\\|\\)\(([\s\S]+?)\1\)/g, (_match, slashes: string, math: string) => inlineMath(math, slashes.length === 2));
    })
    .join("");
}

const COMPONENTS: Components = {
  // Cross-references in converted LaTeX (`[eq:trunc](#eq:trunc)`) point nowhere in the chat.
  a: ({ node: _node, href, children, ...props }) => (href?.startsWith("#")
    ? <span className="markdown-reference">{children}</span>
    : <a {...props} href={href} target="_blank" rel="noreferrer noopener">{children}</a>),
  table: ({ node: _node, ...props }) => (
    <div className="markdown-table-scroll">
      <table {...props} />
    </div>
  ),
};

const KATEX_OPTIONS = { throwOnError: false, strict: "ignore" as const, errorColor: "var(--ds-text-3)" };

export function MarkdownContent({ content, className }: { content: string; className?: string }) {
  return (
    <div className={className ? `markdown-content ${className}` : "markdown-content"}>
      <ReactMarkdown
        remarkPlugins={[remarkGfm, [remarkMath, { singleDollarTextMath: false }]]}
        rehypePlugins={[[rehypeKatex, KATEX_OPTIONS]]}
        components={COMPONENTS}
      >
        {prepareMath(content)}
      </ReactMarkdown>
    </div>
  );
}
