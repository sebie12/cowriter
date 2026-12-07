import { useEffect, useId, useState } from "react";
import { RECOMMENDED_EMBEDDING_MODEL, type DocumentEmbeddingState } from "../../hooks/useDocumentEmbedding";
import type { ProviderOption } from "../composer/ModelSelector";

interface SemanticSearchBarProps {
  providers: ProviderOption[];
  embedding: DocumentEmbeddingState;
}

const count = (value: number) => value.toLocaleString();

function summary(embedding: DocumentEmbeddingState, providers: ProviderOption[]): string {
  const status = embedding.status;
  if (!status) {
    return "";
  }
  const provider = providers.find((item) => item.id === status.connectionId);
  const where = provider ? (provider.local ? "on this computer" : `with ${provider.name}`) : "";
  switch (status.state) {
    case "off":
      return "Off. Chat finds passages by their exact words only.";
    case "embedding":
      return status.embedded < status.total
        ? `Preparing ${count(status.embedded)} of ${count(status.total)} passages ${where}…`
        : "Waiting for sources to be read…";
    case "ready":
      return `On, ${where}, for ${count(status.total)} ${status.total === 1 ? "passage" : "passages"}.`;
    case "failed":
      return status.error ?? "Preparing the search failed.";
  }
}

/** One line saying whether chat can search the sources by meaning; its settings open on demand. */
export function SemanticSearchBar({ providers, embedding }: SemanticSearchBarProps) {
  const { status, models, loadModels } = embedding;
  const [isOpen, setIsOpen] = useState(false);
  const [connectionId, setConnectionId] = useState<number | null>(null);
  const [model, setModel] = useState("");
  const [confirmingCloud, setConfirmingCloud] = useState(false);
  const panelId = `semantic-${useId().replace(/:/g, "")}`;

  const isLoaded = status !== null;
  const savedConnectionId = status?.connectionId ?? null;
  const savedModel = status?.model ?? "";

  // Start from the saved choice, else a connection on this computer, so nothing leaves it by default.
  useEffect(() => {
    if (!isLoaded) {
      return;
    }
    const known = savedConnectionId !== null && providers.some((provider) => provider.id === savedConnectionId);
    const local = providers.find((provider) => provider.local);
    setConnectionId(known ? savedConnectionId : (local ?? providers[0])?.id ?? null);
    setModel(savedModel);
  }, [isLoaded, savedConnectionId, savedModel, providers]);

  useEffect(() => {
    if (isOpen && connectionId !== null) {
      loadModels(connectionId);
    }
  }, [isOpen, connectionId, loadModels]);

  // Suggest the recommended model (or the only one) when nothing valid is picked.
  useEffect(() => {
    if (!models || models.some((item) => item.id === model)) {
      return;
    }
    const recommended = models.find((item) => item.id.startsWith(RECOMMENDED_EMBEDDING_MODEL));
    setModel((recommended ?? models[0])?.id ?? "");
  }, [models, model]);

  useEffect(() => setConfirmingCloud(false), [connectionId, model, isOpen]);

  // A failure needs attention: show the settings.
  useEffect(() => {
    if (status?.state === "failed") {
      setIsOpen(true);
    }
  }, [status?.state]);

  if (!status) {
    return null;
  }

  const isOn = status.state !== "off";
  const chosen = providers.find((provider) => provider.id === connectionId) ?? null;
  const isSaved = isOn && status.connectionId === connectionId && status.model === model;
  const canSave = connectionId !== null && Boolean(model) && !embedding.isSaving;
  const noModels = models !== null && models.length === 0 && !embedding.modelsError;

  const save = () => {
    if (chosen && !chosen.local && !confirmingCloud) {
      setConfirmingCloud(true);
      return;
    }
    setConfirmingCloud(false);
    void embedding.save({ connectionId: connectionId!, model }).then(() => setIsOpen(false));
  };

  return (
    <section className={`semantic-bar semantic-bar--${status.state}`} aria-label="Search by meaning">
      <div className="semantic-bar-line">
        <span className="semantic-bar-label">Search by meaning</span>
        <span className="semantic-bar-summary" role="status">
          {providers.length === 0 ? "Connect Ollama in Settings to turn it on." : summary(embedding, providers)}
        </span>
        {providers.length > 0 && (
          <button
            className="semantic-bar-toggle"
            type="button"
            aria-expanded={isOpen}
            aria-controls={panelId}
            onClick={() => setIsOpen((value) => !value)}
          >
            {isOpen ? "Close" : isOn ? "Change" : "Set up"}
          </button>
        )}
      </div>

      {isOpen && providers.length > 0 && (
        <div id={panelId} className="semantic-bar-panel">
          <p className="semantic-bar-why">
            Finds passages that say the same thing in other words, or in another language, such as an
            English question about a Portuguese paper. Each passage is prepared once by an embedding model.
          </p>
          <div className="semantic-bar-controls">
            <label>
              <span>Run it with</span>
              <select value={connectionId ?? ""} onChange={(event) => setConnectionId(Number(event.target.value))}>
                {providers.map((provider) => (
                  <option key={provider.id} value={provider.id}>
                    {provider.name} ({provider.local ? "on this computer" : "online"})
                  </option>
                ))}
              </select>
            </label>
            <label>
              <span>Model</span>
              <select value={model} disabled={!models || models.length === 0} onChange={(event) => setModel(event.target.value)}>
                {models === null && <option value="">Loading models…</option>}
                {noModels && <option value="">No embedding models</option>}
                {models?.map((item) => (
                  <option key={item.id} value={item.id}>
                    {item.name ?? item.id}{item.id.startsWith(RECOMMENDED_EMBEDDING_MODEL) ? " (recommended)" : ""}
                  </option>
                ))}
              </select>
            </label>
          </div>
          {noModels && (
            <p className="semantic-bar-note">
              This connection has no embedding models. In Ollama, run <code>ollama pull {RECOMMENDED_EMBEDDING_MODEL}</code>, then reopen this.
            </p>
          )}
          {embedding.modelsError && <p className="semantic-bar-note" role="alert">{embedding.modelsError}</p>}
          {chosen && !chosen.local && (
            <p className={`semantic-bar-note${confirmingCloud ? " is-confirming" : ""}`} role={confirmingCloud ? "alert" : undefined}>
              The text of every source in this project will be sent to {chosen.name} to prepare the search.
              {" "}Choose a connection on this computer to keep it local.
            </p>
          )}
          <div className="semantic-bar-actions">
            {(!isSaved || status.state === "failed") && (
              <button className="provider-primary-button" type="button" disabled={!canSave} onClick={save}>
                {confirmingCloud
                  ? `Send to ${chosen?.name ?? "the provider"} and turn on`
                  : status.state === "failed" && isSaved ? "Try again" : isOn ? "Use this model" : "Turn on"}
              </button>
            )}
            {isOn && (
              <button
                className="provider-secondary-button"
                type="button"
                disabled={embedding.isSaving}
                onClick={() => void embedding.save(null).then(() => setIsOpen(false))}
              >
                Turn off
              </button>
            )}
          </div>
        </div>
      )}
      {embedding.error && <p className="semantic-bar-note" role="alert">{embedding.error}</p>}
    </section>
  );
}
