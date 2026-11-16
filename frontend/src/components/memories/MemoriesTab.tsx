import { useMemo, useState, type FormEvent } from "react";
import type { MemoriesState } from "../../hooks/useMemories";
import type { Memory } from "../../types";

// Mirrors MAX_TOPIC_LENGTH / MAX_CONTENT_LENGTH in backend/services/memory_service.py.
const MAX_TOPIC_LENGTH = 100;
const MAX_CONTENT_LENGTH = 1000;

function formatDate(value: string) {
  const date = new Date(value.endsWith("Z") || value.includes("+") ? value : `${value}Z`);
  return Number.isNaN(date.getTime())
    ? ""
    : date.toLocaleDateString(undefined, { year: "numeric", month: "short", day: "numeric" });
}

interface MemoryFormProps {
  initialTopic?: string;
  initialContent?: string;
  submitLabel: string;
  isPending?: boolean;
  onSubmit: (topic: string, content: string) => Promise<boolean>;
  onCancel: () => void;
}

function MemoryForm({
  initialTopic = "",
  initialContent = "",
  submitLabel,
  isPending = false,
  onSubmit,
  onCancel,
}: MemoryFormProps) {
  const [topic, setTopic] = useState(initialTopic);
  const [content, setContent] = useState(initialContent);
  const [isSaving, setIsSaving] = useState(false);
  const canSubmit = Boolean(topic.trim() && content.trim()) && !isSaving && !isPending;

  const handleSubmit = async (event: FormEvent) => {
    event.preventDefault();
    if (!canSubmit) {
      return;
    }
    setIsSaving(true);
    const saved = await onSubmit(topic.trim(), content.trim());
    setIsSaving(false);
    if (saved) {
      onCancel();
    }
  };

  return (
    <form className="memory-form" onSubmit={handleSubmit}>
      <input
        type="text"
        className="memory-topic-input"
        placeholder="Topic, e.g. essay file"
        aria-label="Memory topic"
        value={topic}
        maxLength={MAX_TOPIC_LENGTH}
        autoFocus
        onChange={(event) => setTopic(event.target.value)}
      />
      <textarea
        className="memory-content-input"
        placeholder="What the model should remember, e.g. The essay is main.tex in the project root."
        aria-label="Memory content"
        value={content}
        maxLength={MAX_CONTENT_LENGTH}
        rows={3}
        onChange={(event) => setContent(event.target.value)}
        onKeyDown={(event) => {
          if (event.key === "Escape") {
            onCancel();
          }
        }}
      />
      <div className="memory-form-actions">
        <span className="memory-char-count">{content.length}/{MAX_CONTENT_LENGTH}</span>
        <button className="provider-secondary-button" type="button" onClick={onCancel}>
          Cancel
        </button>
        <button className="provider-primary-button" type="submit" disabled={!canSubmit}>
          {isSaving ? "Saving…" : submitLabel}
        </button>
      </div>
    </form>
  );
}

interface MemoryCardProps {
  memory: Memory;
  isPending: boolean;
  memories: MemoriesState;
}

function MemoryCard({ memory, isPending, memories }: MemoryCardProps) {
  const [isEditing, setIsEditing] = useState(false);
  const [isConfirmingDelete, setIsConfirmingDelete] = useState(false);

  if (isEditing) {
    return (
      <li className="memory-card editing">
        <MemoryForm
          initialTopic={memory.topic}
          initialContent={memory.content}
          submitLabel="Save"
          isPending={isPending}
          onSubmit={(topic, content) => memories.update(memory, { topic, content })}
          onCancel={() => setIsEditing(false)}
        />
      </li>
    );
  }

  return (
    <li className={`memory-card${memory.hidden ? " hidden-memory" : ""}`}>
      <div className="memory-card-header">
        <h3 className="memory-topic">{memory.topic}</h3>
        {memory.hidden && <span className="memory-hidden-badge">Hidden from model</span>}
        <span className="memory-date">{formatDate(memory.updatedAt)}</span>
      </div>
      <p className="memory-content">{memory.content}</p>
      <div className="memory-card-actions">
        <label className="memory-hide-toggle">
          <input
            type="checkbox"
            checked={memory.hidden}
            disabled={isPending}
            onChange={(event) => void memories.update(memory, { hidden: event.target.checked })}
          />
          Hide from model
        </label>
        {isConfirmingDelete ? (
          <>
            <span className="memory-confirm-label">Delete this memory?</span>
            <button
              className="provider-secondary-button"
              type="button"
              onClick={() => setIsConfirmingDelete(false)}
            >
              Keep
            </button>
            <button
              className="provider-danger-button"
              type="button"
              disabled={isPending}
              onClick={() => void memories.remove(memory)}
            >
              Delete
            </button>
          </>
        ) : (
          <>
            <button
              className="provider-secondary-button"
              type="button"
              disabled={isPending}
              onClick={() => setIsEditing(true)}
            >
              Edit
            </button>
            <button
              className="provider-danger-button"
              type="button"
              disabled={isPending}
              onClick={() => setIsConfirmingDelete(true)}
            >
              Delete
            </button>
          </>
        )}
      </div>
    </li>
  );
}

interface MemoriesTabProps {
  isActive: boolean;
  memories: MemoriesState;
}

export function MemoriesTab({ isActive, memories }: MemoriesTabProps) {
  const [isCreating, setIsCreating] = useState(false);
  const [query, setQuery] = useState("");

  const visibleCount = memories.memories.filter((memory) => !memory.hidden).length;
  const rows = useMemo(() => {
    const needle = query.trim().toLowerCase();
    const filtered = needle
      ? memories.memories.filter((memory) => (
          memory.topic.toLowerCase().includes(needle) || memory.content.toLowerCase().includes(needle)
        ))
      : memories.memories;
    return [...filtered].sort((first, second) => second.updatedAt.localeCompare(first.updatedAt));
  }, [memories.memories, query]);

  return (
    <div
      id="project-memories-panel"
      className="workspace-body memories-body"
      role="tabpanel"
      aria-labelledby="project-memories-tab"
      hidden={!isActive}
    >
      <div className="research-toolbar">
        <span className="reference-count">
          {memories.memories.length} {memories.memories.length === 1 ? "memory" : "memories"}
          {memories.memories.length > visibleCount && ` · ${visibleCount} visible to the model`}
        </span>
        <input
          type="search"
          className="reference-filter"
          placeholder="Filter memories…"
          aria-label="Filter memories"
          value={query}
          onChange={(event) => setQuery(event.target.value)}
        />
        <button
          className="provider-primary-button memory-new-button"
          type="button"
          disabled={isCreating}
          onClick={() => setIsCreating(true)}
        >
          New memory
        </button>
      </div>

      {memories.error && <p className="research-error" role="alert">{memories.error}</p>}

      <div className="memories-scroll">
        {isCreating && (
          <div className="memory-card editing memory-new">
            <MemoryForm
              submitLabel="Add memory"
              onSubmit={(topic, content) => memories.create({ topic, content })}
              onCancel={() => setIsCreating(false)}
            />
          </div>
        )}
        {memories.isLoading && memories.memories.length === 0 ? (
          <p className="research-empty">Loading memories…</p>
        ) : memories.memories.length === 0 ? (
          !isCreating && (
            <div className="research-empty">
              <h2>No memories yet</h2>
              <p>
                As the chat learns about this project, such as which file is the essay, it saves
                what it found here and uses it in later chats. You can also add memories yourself.
              </p>
            </div>
          )
        ) : (
          <ul className="memory-list">
            {rows.map((memory) => (
              <MemoryCard
                key={memory.id}
                memory={memory}
                isPending={memories.pendingIds.has(memory.id)}
                memories={memories}
              />
            ))}
            {rows.length === 0 && (
              <li className="memory-no-match">No memories match “{query}”.</li>
            )}
          </ul>
        )}
      </div>
    </div>
  );
}
