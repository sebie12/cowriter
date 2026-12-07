import { useEffect, useRef, useState } from "react";
import type { UseProvidersState } from "../../hooks/useProviders";
import type { ProviderSummary } from "../../types/providers";
import { ProviderAuthPanel } from "../providers/ProviderAuthPanel";
import { ProvidersSettings } from "../providers/ProvidersSettings";
import { CloseIcon } from "../ui/Icons";
import { ChatModelSettings, type ChatModelChoice } from "./ChatModelSettings";
import { SettingsSidebar, type SettingsSection } from "./SettingsSidebar";
import { useDialogFocus } from "../../hooks/useDialogFocus";

interface SettingsModalProps {
  providerState: UseProvidersState;
  activeConnectionId: number | null;
  selectionDisabled: boolean;
  onSelectActiveConnection: (connectionId: number) => void;
  initialSection?: SettingsSection;
  chatModel: ChatModelChoice;
  onClose: () => void;
}

export function SettingsModal({
  providerState,
  activeConnectionId,
  selectionDisabled,
  onSelectActiveConnection,
  initialSection = "model-providers",
  chatModel,
  onClose,
}: SettingsModalProps) {
  const [selectedSection, setSelectedSection] = useState<SettingsSection>(initialSection);
  const [editingProviderId, setEditingProviderId] = useState<string | null>(null);
  const closeButtonRef = useRef<HTMLButtonElement | null>(null);
  const dialogRef = useRef<HTMLDivElement | null>(null);
  const providerTriggerRef = useRef<HTMLElement | null>(null);
  const {
    providers,
    connections,
    error,
    actionError,
    isLoading,
    isRefreshing,
    connectingProviderId,
    authorizationUrls,
    connectProvider,
    refreshProviders,
    cancelConnection,
    clearActionError,
    reopenAuthorization,
  } = providerState;
  const selectedProvider = providers.find((provider) => provider.id === editingProviderId) ?? null;

  const closeProviderPanel = () => {
    cancelConnection();
    clearActionError();
    setEditingProviderId(null);
    requestAnimationFrame(() => providerTriggerRef.current?.focus());
  };

  const closeSettings = () => {
    cancelConnection();
    onClose();
  };

  useDialogFocus(dialogRef, closeButtonRef);

  useEffect(() => {
    const handleKeyDown = (event: KeyboardEvent) => {
      if (event.key !== "Escape") {
        return;
      }

      if (editingProviderId) {
        closeProviderPanel();
      } else {
        closeSettings();
      }
    };

    window.addEventListener("keydown", handleKeyDown);
    return () => window.removeEventListener("keydown", handleKeyDown);
  }, [editingProviderId]);

  const selectProvider = (provider: ProviderSummary) => {
    providerTriggerRef.current = document.activeElement instanceof HTMLElement ? document.activeElement : null;
    clearActionError();
    setEditingProviderId(provider.id);
  };

  return (
    <div className="settings-overlay">
      <div className="settings-mask" aria-hidden="true" onMouseDown={closeSettings} />
      <div
        ref={dialogRef}
        className={`settings-stage ${selectedProvider ? "provider-open" : ""}`}
        role="dialog"
        aria-modal="true"
        aria-labelledby="settings-title"
        tabIndex={-1}
      >
        <section className="settings-panel">
          <div className="settings-layout">
            <SettingsSidebar selectedSection={selectedSection} onSelectSection={setSelectedSection} />
            <div className="settings-content">
              <header className="settings-header">
                <button ref={closeButtonRef} className="settings-close-button" type="button" onClick={closeSettings} aria-label="Close settings">
                  <CloseIcon />
                </button>
              </header>
              {selectedSection === "model-providers" && (
                <ProvidersSettings
                  providers={providers}
                  connections={connections}
                  activeConnectionId={activeConnectionId}
                  selectionDisabled={selectionDisabled}
                  error={error}
                  isLoading={isLoading}
                  isRefreshing={isRefreshing}
                  selectedProviderId={editingProviderId}
                  onRefresh={() => void refreshProviders()}
                  onSelectActiveConnection={onSelectActiveConnection}
                  onSelectProvider={selectProvider}
                />
              )}
              {selectedSection === "chat-model" && (
                <ChatModelSettings
                  {...chatModel}
                  activeConnectionId={activeConnectionId}
                  selectionDisabled={selectionDisabled}
                  onSelectActiveConnection={onSelectActiveConnection}
                  onOpenProviders={() => setSelectedSection("model-providers")}
                />
              )}
            </div>
          </div>
        </section>

        {selectedProvider && (
          <ProviderAuthPanel
            key={selectedProvider.id}
            provider={selectedProvider}
            isConnecting={connectingProviderId === selectedProvider.id}
            authorizationUrl={authorizationUrls[selectedProvider.id] ?? null}
            error={actionError}
            onConnect={connectProvider}
            onClearError={clearActionError}
            onReopenAuthorization={() => void reopenAuthorization(selectedProvider.id)}
            onClose={closeProviderPanel}
          />
        )}
      </div>
    </div>
  );
}
