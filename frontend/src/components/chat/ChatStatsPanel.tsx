import { useId, useState, type ReactNode } from "react";
import type { ConversationItem, ConversationStats, ToolCall } from "../../types";
import { ToolCallItem } from "../conversation/ToolCallItem";
import { ChevronDownIcon, ChevronRightIcon, CloseIcon } from "../ui/Icons";
import { IconSwap } from "../ui/IconSwap";

interface ChatStatsPanelProps {
  stats: ConversationStats | null;
  error: string | null;
  items: ConversationItem[];
  onClose: () => void;
}

interface ModelRow {
  key: string;
  provider: string | null;
  model: string | null;
  promptTokens: number;
  completionTokens: number;
  totalTokens: number;
  calls: number;
  tools: [string, number][];
}

const DISCLOSURE_ICONS = { closed: <ChevronRightIcon size={14} />, open: <ChevronDownIcon size={14} /> };
const numberFormat = new Intl.NumberFormat();
const compactFormat = new Intl.NumberFormat(undefined, { notation: "compact", maximumFractionDigits: 1 });

const modelKey = (provider: string | null, model: string | null) => `${provider ?? ""}|${model ?? ""}`;

function countTools(toolCalls: ToolCall[]): [string, number][] {
  const counts = new Map<string, number>();
  for (const toolCall of toolCalls) {
    counts.set(toolCall.toolName, (counts.get(toolCall.toolName) ?? 0) + 1);
  }
  return [...counts].sort((a, b) => b[1] - a[1] || a[0].localeCompare(b[0]));
}

/**
 * Tokens come from the backend's recorded model calls (plus live usage events); tool counts
 * come from the chat's own tool calls, so they update as calls stream in.
 */
function modelRows(stats: ConversationStats | null, toolCalls: ToolCall[]): ModelRow[] {
  const rows = new Map<string, ModelRow>();
  for (const entry of stats?.models ?? []) {
    if (entry.model === null && entry.calls === 0) {
      continue;
    }
    rows.set(modelKey(entry.provider, entry.model), {
      key: modelKey(entry.provider, entry.model),
      provider: entry.provider,
      model: entry.model,
      promptTokens: entry.promptTokens,
      completionTokens: entry.completionTokens,
      totalTokens: entry.totalTokens,
      calls: entry.calls,
      tools: [],
    });
  }
  const byModel = new Map<string, ToolCall[]>();
  for (const toolCall of toolCalls) {
    const key = modelKey(toolCall.provider, toolCall.model);
    byModel.set(key, [...(byModel.get(key) ?? []), toolCall]);
  }
  for (const [key, calls] of byModel) {
    const row = rows.get(key) ?? {
      key,
      provider: calls[0].provider,
      model: calls[0].model,
      promptTokens: 0,
      completionTokens: 0,
      totalTokens: 0,
      calls: 0,
      tools: [],
    };
    row.tools = countTools(calls);
    rows.set(key, row);
  }
  return [...rows.values()].sort((a, b) => (
    Number(a.model === null) - Number(b.model === null) || b.totalTokens - a.totalTokens
  ));
}

function Disclosure({ label, detail, children }: { label: ReactNode; detail: ReactNode; children: ReactNode }) {
  const [open, setOpen] = useState(false);
  const bodyId = `stats-${useId().replace(/:/g, "")}`;
  return (
    <li className="chat-stats-entry" data-open={open}>
      <button
        className="chat-stats-row squircle"
        type="button"
        aria-expanded={open}
        aria-controls={bodyId}
        onClick={() => setOpen((value) => !value)}
      >
        <IconSwap className="chat-stats-chevron" active={open ? "open" : "closed"} icons={DISCLOSURE_ICONS} />
        <span className="chat-stats-row-label">{label}</span>
        <span className="chat-stats-row-detail">{detail}</span>
      </button>
      <div id={bodyId} className="chat-stats-entry-body" hidden={!open}>
        {open && children}
      </div>
    </li>
  );
}

export function ChatStatsPanel({ stats, error, items, onClose }: ChatStatsPanelProps) {
  const toolCalls = items.filter((item): item is ToolCall => item.kind === "tool-call");
  const rows = modelRows(stats, toolCalls);
  const tools = countTools(toolCalls);

  return (
    <aside className="chat-stats" aria-labelledby="chat-stats-title">
      <header className="chat-stats-header">
        <h2 id="chat-stats-title">This chat</h2>
        <button className="chat-stats-close squircle" type="button" aria-label="Close chat statistics" onClick={onClose}>
          <CloseIcon size={14} />
        </button>
      </header>
      <div className="chat-stats-scroll">
        {error && <p className="chat-stats-error" role="alert">{error}</p>}
        <section className="chat-stats-total" aria-live="polite">
          <p className="eyebrow">Tokens used</p>
          {stats ? (
            <>
              <p className="chat-stats-total-value" title={numberFormat.format(stats.totalTokens)}>
                {numberFormat.format(stats.totalTokens)}
              </p>
              <p className="chat-stats-total-split">
                {numberFormat.format(stats.promptTokens)} in · {numberFormat.format(stats.completionTokens)} out
              </p>
              {stats.untrackedReplies > 0 && (
                <p className="chat-stats-note">
                  Not counted for {stats.untrackedReplies} earlier {stats.untrackedReplies === 1 ? "reply" : "replies"},
                  sent before token use was recorded.
                </p>
              )}
            </>
          ) : !error && <p className="chat-stats-total-value chat-stats-loading">…</p>}
        </section>

        <section className="chat-stats-section" aria-labelledby="chat-stats-models">
          <h3 id="chat-stats-models" className="eyebrow">By model</h3>
          {rows.length === 0 ? (
            <p className="chat-stats-empty">No replies yet.</p>
          ) : (
            <ul className="chat-stats-list">
              {rows.map((row) => (
                <Disclosure
                  key={row.key}
                  label={row.model
                    ? <>{row.model}{row.provider && <small>{row.provider}</small>}</>
                    : <>Earlier replies<small>model not recorded</small></>}
                  detail={row.calls > 0 ? `${compactFormat.format(row.totalTokens)} tokens` : "—"}
                >
                  {row.calls > 0 && (
                    <p className="chat-stats-subtle">
                      {numberFormat.format(row.promptTokens)} in · {numberFormat.format(row.completionTokens)} out
                      · {row.calls} {row.calls === 1 ? "call" : "calls"}
                    </p>
                  )}
                  {row.tools.length === 0 ? (
                    <p className="chat-stats-subtle">No tools used.</p>
                  ) : (
                    <ul className="chat-stats-counts">
                      {row.tools.map(([name, count]) => (
                        <li key={name}><code>{name}</code><span>{count}×</span></li>
                      ))}
                    </ul>
                  )}
                </Disclosure>
              ))}
            </ul>
          )}
        </section>

        <section className="chat-stats-section" aria-labelledby="chat-stats-tools">
          <h3 id="chat-stats-tools" className="eyebrow">Tools used</h3>
          {tools.length === 0 ? (
            <p className="chat-stats-empty">No tools used yet.</p>
          ) : (
            <ul className="chat-stats-list">
              {tools.map(([name, count]) => (
                <Disclosure key={name} label={<code>{name}</code>} detail={`${count}×`}>
                  <div className="chat-stats-calls">
                    {toolCalls
                      .filter((toolCall) => toolCall.toolName === name)
                      .map((toolCall) => <ToolCallItem key={toolCall.id} toolCall={toolCall} showSources={false} />)}
                  </div>
                </Disclosure>
              ))}
            </ul>
          )}
        </section>
      </div>
    </aside>
  );
}
