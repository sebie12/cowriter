import { useEffect, useState } from "react";
import { RECOMMENDED_EMBEDDING_MODEL, type DocumentEmbeddingState } from "../../hooks/useDocumentEmbedding";
import type { ProviderOption } from "../composer/ModelSelector";

interface SemanticSearchBarProps {
  providers: ProviderOption[];
  embedding: DocumentEmbeddingState;
}

function statusText(embedding: DocumentEmbeddingState): string {
  const status = embedding.status;
  if (!status) {
    return "";
  }
  const count = (value: number) => value.toLocaleString();
  switch (status.state) {
    case "off":
      return "Off: chat finds passages by their exact words only.";
    case "embedding":
      return status.embedded < status.total
        ? `Preparing ${count(status.embedded)} of ${count(status.total)} passages…`
        : "Waiting for documents to be read…";
    case "ready":
      return `On for ${count(status.total)} ${status.total === 1 ? "passage" : "passages"}.`;
    case "failed":
      return status.error ?? "Embedding failed.";
  }
}

/** Picks the embedding model that lets chat search the documents by meaning. */
export function SemanticSearchBar({ providers, embedding }: SemanticSearchBarProps) {
  const { status, models, loadModels } = embedding;
  const [connectionId, setConnectionId] = useState<number | null>(null);
  const [model, setModel] = useState("");

  const isLoaded = status !== null;
  const savedConnectionId = status?.connectionId ?? null;
  const savedModel = status?.model ?? "";

  // Start from the saved choice, else the first connection.
  useEffect(() => {
    if (!isLoaded) {
      return;
    }
    const known = savedConnectionId !== null && providers.some((provider) => provider.id === savedConnectionId);
    setConnectionId(known ? savedConnectionId : providers[0]?.id ?? null);
    setModel(savedModel);
  }, [isLoaded, savedConnectionId, savedModel, providers]);

  useEffect(() => {
    if (connectionId !== null) {
      loadModels(connectionId);
    }
  }, [connectionId, loadModels]);

  // Suggest the recommended model (or the only one) when nothing valid is picked.
  useEffect(() => {
    if (!models || models.some((item) => item.id === model)) {
      return;
    }
    const recommended = models.find((item) => item.id.startsWith(RECOMMENDED_EMBEDDING_MODEL));
    setModel((recommended ?? models[0])?.id ?? "");
  }, [models, model]);

  if (!status) {
    return null;
  }

  const isOn = status.state !== "off";
  const isSaved = isOn && status.connectionId === connectionId && status.model === model;
  const canSave = connectionId !== null && Boolean(model) && !embedding.isSaving;
  const noModels = models !== null && models.length === 0 && !embedding.modelsError;

  return (
    <div className={`semantic-search-bar semantic-search-bar--${status.state}`}>
      <span className="semantic-search-label">Search by meaning</span>
      {providers.length === 0 ? (
        <span className="semantic-search-status">Connect Ollama or OpenAI in Settings to turn it on.</span>
      ) : (
        <>
          <select
            className="semantic-search-select"
            aria-label="Embedding connection"
            value={connectionId ?? ""}
            onChange={(event) => setConnectionId(Number(event.target.value))}
          >
            {providers.map((provider) => (
              <option key={provider.id} value={provider.id}>{provider.name}</option>
            ))}
          </select>
          <select
            className="semantic-search-select"
            aria-label="Embedding model"
            value={model}
            disabled={!models || models.length === 0}
            onChange={(event) => setModel(event.target.value)}
          >
            {models === null && <option value="">Loading models…</option>}
            {noModels && <option value="">No embedding models</option>}
            {models?.map((item) => (
              <option key={item.id} value={item.id}>{item.name ?? item.id}</option>
            ))}
          </select>
          {status.state === "failed" && isSaved ? (
            <button
              className="provider-secondary-button"
              type="button"
              disabled={!canSave}
              onClick={() => void embedding.save({ connectionId: connectionId!, model })}
            >
              Retry
            </button>
          ) : !isSaved && (
            <button
              className="provider-secondary-button"
              type="button"
              disabled={!canSave}
              onClick={() => void embedding.save({ connectionId: connectionId!, model })}
            >
              {isOn ? "Use this model" : "Turn on"}
            </button>
          )}
          {isOn && (
            <button
              className="provider-secondary-button"
              type="button"
              disabled={embedding.isSaving}
              onClick={() => void embedding.save(null)}
            >
              Turn off
            </button>
          )}
          <span className="semantic-search-status" role="status">
            {noModels
              ? `No embedding models here. In Ollama, run: ollama pull ${RECOMMENDED_EMBEDDING_MODEL}`
              : embedding.modelsError ?? statusText(embedding)}
          </span>
        </>
      )}
      {embedding.error && <span className="semantic-search-error" role="alert">{embedding.error}</span>}
    </div>
  );
}
