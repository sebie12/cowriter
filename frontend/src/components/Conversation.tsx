import { useEffect, useState } from "react";
import type { ConversationItem, Message, ToolCall } from "../types";
import { MessageItem, TypingIndicator } from "./conversation/MessageItem";
import { SOURCE_TOOLS } from "./conversation/SourceCards";
import { SourcesStrip } from "./conversation/SourcesStrip";
import { ToolActivity } from "./conversation/ToolActivity";

interface ConversationProps {
  items: ConversationItem[];
  isSending: boolean;
}

type Block =
  | { kind: "message"; message: Message; sources: ToolCall[] }
  | { kind: "sources"; id: string; sources: ToolCall[] };

const isRunning = (toolCall: ToolCall) => toolCall.status === "pending" || toolCall.status === "running";
// Local tools finish in milliseconds, often within one batch of stream events; each call's
// phrase stays up at least this long so it can be read.
const MIN_ACTIVITY_MS = 1200;

/** The tool call to describe: the newest one still running, or one that started moments ago. */
function useToolActivity(items: ConversationItem[], isSending: boolean): ToolCall | null {
  const lastUser = items.reduce((last, item, index) => (
    item.kind === "message" && item.role === "user" ? index : last
  ), -1);
  // Only this turn's calls: the previous turn's last call must not flash up on a new message.
  const toolCalls = isSending
    ? items.slice(lastUser + 1).filter((item): item is ToolCall => item.kind === "tool-call")
    : [];
  const newest = toolCalls[toolCalls.length - 1] ?? null;
  const running = toolCalls.filter(isRunning);
  const [recent, setRecent] = useState<ToolCall | null>(null);
  const newestId = newest?.id ?? null;

  useEffect(() => {
    if (!newest) {
      setRecent(null);
      return;
    }
    setRecent(newest);
    const timer = window.setTimeout(() => setRecent(null), MIN_ACTIVITY_MS);
    return () => window.clearTimeout(timer);
    // Restarts only when a new call appears, not on its status updates.
  }, [newestId]);

  if (!isSending) {
    return null;
  }
  return running[running.length - 1] ?? (recent && recent.id === newestId ? recent : null);
}

/**
 * Messages, with the finished document tool calls of each turn folded under the reply that
 * follows them (or the turn's last reply). Tool calls themselves aren't shown: their details
 * are in the chat statistics panel.
 */
function blocks(items: ConversationItem[], isSending: boolean): Block[] {
  const result: Block[] = [];
  let pending: ToolCall[] = [];
  let lastReply: Extract<Block, { kind: "message" }> | null = null;

  const settle = () => {
    if (pending.length === 0) {
      return;
    }
    if (lastReply) {
      lastReply.sources.push(...pending);
    } else {
      result.push({ kind: "sources", id: `sources-${pending[0].id}`, sources: pending });
    }
    pending = [];
  };

  for (const item of items) {
    if (item.kind === "tool-call") {
      if (SOURCE_TOOLS.has(item.toolName) && item.status === "completed") {
        pending.push(item);
      }
    } else if (item.role === "user") {
      settle();
      lastReply = null;
      result.push({ kind: "message", message: item, sources: [] });
    } else {
      const block: Extract<Block, { kind: "message" }> = { kind: "message", message: item, sources: pending };
      pending = [];
      lastReply = block;
      result.push(block);
    }
  }
  // While the reply is on its way, its sources wait for it rather than flashing up on their own.
  if (!isSending) {
    settle();
  }
  return result;
}

export function Conversation({ items, isSending }: ConversationProps) {
  const activity = useToolActivity(items, isSending);
  const isStreaming = items.some((item) => item.kind === "message" && item.status === "streaming");

  if (items.length === 0 && !isSending) {
    return (
      <div className="project-empty-state">
        <h2>Start this project</h2>
        <p>Ask a question, draft a paragraph, or paste notes into the composer below.</p>
      </div>
    );
  }

  return (
    <section
      className="conversation"
      aria-label="Conversation"
      aria-busy={isSending}
    >
      {blocks(items, isSending).map((block) => block.kind === "message"
        ? (
          <div key={block.message.id} className="conversation-turn">
            <MessageItem message={block.message} />
            {block.sources.length > 0 && <SourcesStrip toolCalls={block.sources} />}
          </div>
        )
        : <SourcesStrip key={block.id} toolCalls={block.sources} />)}
      {activity && !isStreaming && <ToolActivity toolCall={activity} />}
      {isSending && !activity && !isStreaming && (
        <div className="message-row assistant-message conversation-progress">
          <TypingIndicator label="Thinking" />
        </div>
      )}
    </section>
  );
}
