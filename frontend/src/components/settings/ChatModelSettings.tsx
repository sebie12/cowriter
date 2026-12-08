import { canUseTools, type ProviderModel } from "../../types/providers";
import type { ProviderOption } from "../composer/ModelSelector";
import { CheckIcon, WarningIcon } from "../ui/Icons";

export interface ChatModelChoice {
  providers: ProviderOption[];
  models: ProviderModel[];
  selectedModelId: string | null;
  isLoading: boolean;
  error: string | null;
  onSelectModel: (modelId: string) => void;
}

interface ChatModelSettingsProps extends ChatModelChoice {
  activeConnectionId: number | null;
  selectionDisabled: boolean;
  onSelectActiveConnection: (connectionId: number) => void;
  onOpenProviders: () => void;
}

/** Which provider connection and model the chat (and proofreading) use. */
export function ChatModelSettings({
  providers,
  models,
  selectedModelId,
  isLoading,
  error,
  onSelectModel,
  activeConnectionId,
  selectionDisabled,
  onSelectActiveConnection,
  onOpenProviders,
}: ChatModelSettingsProps) {
  const selectedModel = models.find((model) => model.id === selectedModelId);
  const selectedCantUseTools = selectedModel !== undefined && !canUseTools(selectedModel);

  return (
    <section className="providers-settings chat-model-settings" aria-labelledby="chat-model-settings-title">
      <div className="settings-content-header">
        <div>
          <p className="eyebrow">Chat</p>
          <h2 id="chat-model-settings-title">Chat Model</h2>
          <p>The model that answers in the chat and proofreads your draft. You can switch it during a chat.</p>
        </div>
      </div>

      {providers.length === 0 ? (
        <div className="chat-model-empty">
          <p>No chat provider is connected yet.</p>
          <button className="provider-secondary-button" type="button" onClick={onOpenProviders}>Connect a provider</button>
        </div>
      ) : (
        <>
          <div className="active-provider-setting">
            <div>
              <label htmlFor="chat-model-provider">Provider</label>
              <p>Messages and project context are sent to this provider.</p>
            </div>
            <select
              id="chat-model-provider"
              value={activeConnectionId ?? ""}
              disabled={selectionDisabled}
              onChange={(event) => onSelectActiveConnection(Number(event.target.value))}
            >
              {activeConnectionId === null && <option value="" disabled>Select a provider</option>}
              {providers.map((provider) => (
                <option key={provider.id} value={provider.id}>{provider.name} - {provider.detail}</option>
              ))}
            </select>
          </div>

          <fieldset className="chat-model-list" disabled={selectionDisabled}>
            <legend>Model</legend>
            {error && <p className="settings-error" role="alert">{error}</p>}
            {selectedCantUseTools && (
              <div className="chat-model-warning" role="status">
                <WarningIcon size={16} />
                <p>
                  <strong>This model can't use tools, so chat and proofreading won't work with it.</strong>{" "}
                  Cowriter uses tools to search your sources and read your project's files. Choose a model
                  that isn't marked "can't use tools".
                </p>
              </div>
            )}
            {isLoading ? (
              <p className="chat-model-status" role="status">Loading models…</p>
            ) : models.length === 0 ? (
              !error && <p className="chat-model-status">This provider has no chat models.</p>
            ) : (
              models.map((model) => {
                const selected = model.id === selectedModelId;
                const noTools = !canUseTools(model);
                return (
                  <label key={model.id} className="chat-model-option squircle" data-selected={selected} data-no-tools={noTools}>
                    <input
                      type="radio"
                      name="chat-model"
                      value={model.id}
                      checked={selected}
                      onChange={() => onSelectModel(model.id)}
                    />
                    <span className="chat-model-name">{model.name ?? model.id}</span>
                    {(model.parameterSize || noTools) && (
                      <span className="chat-model-facts">
                        {model.parameterSize && <span>{model.parameterSize} parameters</span>}
                        {noTools && <span className="chat-model-no-tools">can't use tools</span>}
                      </span>
                    )}
                    {selected && <CheckIcon size={14} className="chat-model-check" />}
                  </label>
                );
              })
            )}
            {selectionDisabled && <p className="chat-model-status">Wait for the reply to finish to switch models.</p>}
          </fieldset>
        </>
      )}
    </section>
  );
}
