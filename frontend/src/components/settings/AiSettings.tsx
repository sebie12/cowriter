import { useId } from "react";
import { canUseTools, type ProviderConnection, type ProviderModel, type ProviderSummary } from "../../types/providers";
import type { ReactNode } from "react";
import { CheckIcon, ChevronRightIcon, CloudIcon, LocalIcon, RefreshIcon, WarningIcon } from "../ui/Icons";

export interface ChatModelChoice {
  models: ProviderModel[];
  selectedModelId: string | null;
  isLoading: boolean;
  error: string | null;
  onSelectModel: (modelId: string) => void;
}

interface AiSettingsProps {
  providers: ProviderSummary[];
  connections: ProviderConnection[];
  activeConnectionId: number | null;
  selectionDisabled: boolean;
  providersError: string | null;
  isProvidersLoading: boolean;
  /** Reloads the providers, connections and the model list. */
  onRetry: () => void;
  isRetrying: boolean;
  chatModel: ChatModelChoice;
  onSelectActiveConnection: (connectionId: number) => void;
  /** Opens the connect/configure panel for a provider. */
  onOpenProvider: (provider: ProviderSummary) => void;
}

/** Where each provider runs and what that means for the student's text. */
const PROVIDER_PLACES: Record<string, { local: boolean; privacy: string }> = {
  ollama: { local: true, privacy: "Nothing you write leaves this computer." },
  openai: { local: false, privacy: "Your messages and sources are sent to OpenAI and billed to your account." },
};

function placeOf(provider: ProviderSummary) {
  return PROVIDER_PLACES[provider.id] ?? {
    local: false,
    privacy: `Your messages and sources are sent to ${provider.name}.`,
  };
}

/** One problem, what it means, and the next step. */
function Problem({ title, children, onRetry, isRetrying }: {
  title: string;
  children: ReactNode;
  onRetry?: () => void;
  isRetrying?: boolean;
}) {
  return (
    <div className="settings-callout" role="alert">
      <WarningIcon size={16} />
      <div>
        <p><strong>{title}</strong> {children}</p>
        {onRetry && (
          <button className="settings-callout-action" type="button" disabled={isRetrying} onClick={onRetry}>
            <RefreshIcon size={14} />
            {isRetrying ? "Checking…" : "Try again"}
          </button>
        )}
      </div>
    </div>
  );
}

/** Ollama names Hugging Face models "hf.co/<org>/<repo>:<tag>"; the org adds nothing here. */
function displayModelName(model: ProviderModel): string {
  const name = model.name ?? model.id;
  return name.replace(/^hf\.co\/[^/]+\//, "");
}

/**
 * The one settings page: where the AI runs (a card per provider, chosen like a radio button once
 * connected) and which of that provider's models answers in the chat and proofreads.
 */
export function AiSettings({
  providers,
  connections,
  activeConnectionId,
  selectionDisabled,
  providersError,
  isProvidersLoading,
  onRetry,
  isRetrying,
  chatModel,
  onSelectActiveConnection,
  onOpenProvider,
}: AiSettingsProps) {
  const descriptionId = useId();
  const titleId = useId();
  const chatProviders = providers.filter((provider) => provider.chatSupported);
  const connectionFor = (provider: ProviderSummary) => connections
    .filter((connection) => connection.providerId === provider.id && connection.status === "connected")
    .sort((first, second) => first.id - second.id)[0];
  const activeConnection = connections.find((connection) => connection.id === activeConnectionId) ?? null;
  const activeProvider = activeConnection
    ? providers.find((provider) => provider.id === activeConnection.providerId) ?? null
    : null;

  const { models, selectedModelId } = chatModel;
  const usable = models.filter(canUseTools);
  const selectedNoTools = models.find((model) => model.id === selectedModelId && !canUseTools(model));
  // A chosen model that can't use tools stays in view, with its warning; the rest fold away.
  const shown = selectedNoTools ? [selectedNoTools, ...usable] : usable;
  const folded = models.filter((model) => !canUseTools(model) && model !== selectedNoTools);

  const modelRow = (model: ProviderModel) => {
    const selected = model.id === selectedModelId;
    const noTools = !canUseTools(model);
    return (
      <label key={model.id} className="ai-model" data-selected={selected} title={model.id}>
        <input
          type="radio"
          name="chat-model"
          value={model.id}
          checked={selected}
          onChange={() => chatModel.onSelectModel(model.id)}
        />
        <span className="ai-model-name">{displayModelName(model)}</span>
        {noTools && <span className="ai-model-no-tools">can't use tools</span>}
        {model.parameterSize && <span className="ai-model-size">{model.parameterSize} parameters</span>}
        <span className="ai-model-check" aria-hidden="true">{selected && <CheckIcon size={14} />}</span>
      </label>
    );
  };

  return (
    <section className="ai-settings" aria-labelledby={titleId} aria-describedby={descriptionId}>
      {/* tabIndex -1: switching to this section moves focus here. */}
      <h2 id={titleId} tabIndex={-1}>Which AI writes with you</h2>
      <p id={descriptionId} className="ai-settings-lede">
        It answers your questions in the chat and proofreads your drafts. The writing stays yours.
      </p>

      {providersError ? (
        // Nothing below can be trusted without the providers: say so once, with a way forward.
        <div className="ai-settings-problem">
          <Problem title="Can't load your AI settings." onRetry={onRetry} isRetrying={isRetrying}>
            {providersError}
          </Problem>
        </div>
      ) : (
        <>
          <fieldset className="ai-places" disabled={selectionDisabled}>
            <legend>Where it runs</legend>
            {isProvidersLoading ? (
              <p className="ai-settings-status" role="status">Loading…</p>
            ) : (
              <div className="ai-place-grid">
                {chatProviders.map((provider) => {
                  const place = placeOf(provider);
                  const connection = connectionFor(provider);
                  const chosen = connection !== undefined && connection.id === activeConnectionId;
                  const PlaceIcon = place.local ? LocalIcon : CloudIcon;
                  const manageLabel = provider.authMethods.includes("local")
                    ? "Configure"
                    : connection?.authType === "api_key" ? "Change key" : "Manage";
                  const body = (
                    <>
                      <span className="ai-place-name">
                        <PlaceIcon size={16} />
                        {provider.name}
                      </span>
                      <span className="ai-place-where">{place.local ? "On this computer" : "Cloud service"}</span>
                      <span className="ai-place-privacy">{place.privacy}</span>
                    </>
                  );
                  return (
                    <div key={provider.id} className="ai-place" data-chosen={chosen} data-connected={connection !== undefined}>
                      {connection ? (
                        <label className="ai-place-choice">
                          <input
                            type="radio"
                            name="chat-provider"
                            value={connection.id}
                            checked={chosen}
                            onChange={() => onSelectActiveConnection(connection.id)}
                          />
                          {body}
                        </label>
                      ) : (
                        <div className="ai-place-choice">{body}</div>
                      )}
                      <div className="ai-place-actions">
                        {connection ? (
                          <>
                            <span className="ai-place-status">{chosen ? "In use" : "Connected"}</span>
                            <button className="ai-place-link" type="button" onClick={() => onOpenProvider(provider)}>
                              {manageLabel}
                            </button>
                          </>
                        ) : (
                          <>
                            <span className="ai-place-status">Not connected</span>
                            <button
                              className="ai-place-connect"
                              type="button"
                              disabled={provider.status === "connecting"}
                              onClick={() => onOpenProvider(provider)}
                            >
                              {provider.status === "connecting" ? "Connecting…" : "Connect"}
                            </button>
                          </>
                        )}
                      </div>
                    </div>
                  );
                })}
              </div>
            )}
          </fieldset>

          {!isProvidersLoading && (
            <fieldset className="ai-models" disabled={selectionDisabled}>
              <legend>Model</legend>
              {chatModel.error && (
                <Problem
                  title={activeProvider?.id === "ollama" ? "Can't reach Ollama." : `Can't load ${activeProvider?.name ?? "the"} models.`}
                  onRetry={onRetry}
                  isRetrying={isRetrying}
                >
                  {activeProvider?.id === "ollama"
                    ? <>Check that it's running: open the Ollama app, or run <code>ollama serve</code> in a terminal.</>
                    : chatModel.error}
                </Problem>
              )}
              {selectedNoTools && (
                <div className="settings-callout" role="status">
                  <WarningIcon size={16} />
                  <p>
                    <strong>This model can't use tools, so chat and proofreading won't work with it.</strong>{" "}
                    Cowriter uses tools to search your sources and read your project's files. Choose another model.
                  </p>
                </div>
              )}
              {!activeConnection ? (
                <p className="ai-settings-status">Connect where it runs, above, to choose a model.</p>
              ) : chatModel.isLoading ? (
                <p className="ai-settings-status" role="status">Loading models…</p>
              ) : models.length === 0 ? (
                !chatModel.error && (
                  <p className="ai-settings-status">
                    {activeProvider?.id === "ollama"
                      ? <>Ollama has no chat models yet. Download one in a terminal, for example <code>ollama pull qwen3.5:4b</code>.</>
                      : `${activeProvider?.name ?? "This provider"} offers no chat models.`}
                  </p>
                )
              ) : (
                <>
                  {shown.length > 0 && <div className="ai-model-list">{shown.map(modelRow)}</div>}
                  {usable.length === 0 && !selectedNoTools && (
                    <p className="ai-settings-status">None of these models can use tools, which chat and proofreading need.</p>
                  )}
                  {folded.length > 0 && (
                    <details className="ai-model-more" open={usable.length === 0}>
                      <summary>
                        <ChevronRightIcon size={14} />
                        {folded.length === 1 ? "1 model can't use tools" : `${folded.length} models can't use tools`}
                      </summary>
                      <div className="ai-model-list">{folded.map(modelRow)}</div>
                    </details>
                  )}
                </>
              )}
              {selectionDisabled && <p className="ai-settings-status">Wait for the reply to finish to change these.</p>}
            </fieldset>
          )}
        </>
      )}
    </section>
  );
}
