import { useEffect, useRef, useState } from "react";
import type { UseProvidersState } from "../../hooks/useProviders";
import type { ProviderSummary } from "../../types/providers";
import { ProviderAuthPanel } from "../providers/ProviderAuthPanel";
import { CloseIcon } from "../ui/Icons";
import { AiSettings, type ChatModelChoice } from "./AiSettings";
import { SettingsSidebar, type SettingsSection } from "./SettingsSidebar";
import { useDialogFocus } from "../../hooks/useDialogFocus";

interface SettingsModalProps {
  providerState: UseProvidersState;
  activeConnectionId: number | null;
  selectionDisabled: boolean;
  onSelectActiveConnection: (connectionId: number) => void;
  chatModel: ChatModelChoice;
  initialSection?: SettingsSection;
  onClose: () => void;
}

export function SettingsModal({
  providerState,
  activeConnectionId,
  selectionDisabled,
  onSelectActiveConnection,
  chatModel,
  initialSection = "ai-model",
  onClose,
}: SettingsModalProps) {
  const [selectedSection, setSelectedSection] = useState<SettingsSection>(initialSection);
  const activeSectionRef = useRef<HTMLButtonElement | null>(null);
  const contentRef = useRef<HTMLDivElement | null>(null);
  const shownSectionRef = useRef(initialSection);

  // Switching sections moves focus to the new section's heading, so it is read out.
  useEffect(() => {
    if (shownSectionRef.current === selectedSection) {
      return;
    }
    shownSectionRef.current = selectedSection;
    contentRef.current?.querySelector<HTMLElement>("h2")?.focus();
  }, [selectedSection]);
  const [editingProviderId, setEditingProviderId] = useState<string | null>(null);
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
    disconnectProvider,
    disconnectingConnectionId,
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

  // Focus starts on the current section in the sidebar, first in the tab order.
  useDialogFocus(dialogRef, activeSectionRef);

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
      {/* With the connect panel open, a stray click outside must not throw away a half-typed key
          or URL: it closes through Cancel, × or Escape instead. */}
      <div className="settings-mask" aria-hidden="true" onMouseDown={editingProviderId ? undefined : closeSettings} />
      <div
        ref={dialogRef}
        className={`settings-stage ${selectedProvider ? "provider-open" : ""}`}
        role="dialog"
        aria-modal="true"
        aria-labelledby="settings-title"
        tabIndex={-1}
      >
        <section className="settings-panel">
          <SettingsSidebar
            selectedSection={selectedSection}
            onSelectSection={setSelectedSection}
            activeButtonRef={activeSectionRef}
          />
          <div ref={contentRef} className="settings-content">
            {/* One close button at a time: with the connect panel open, its own × (or Escape) comes first. */}
            {!selectedProvider && (
              <button className="settings-close-button" type="button" onClick={closeSettings} aria-label="Close settings">
                <CloseIcon />
              </button>
            )}
            {selectedSection === "ai-model" && (
              <AiSettings
                providers={providers}
                connections={connections}
                activeConnectionId={activeConnectionId}
                selectionDisabled={selectionDisabled}
                providersError={error}
                isProvidersLoading={isLoading}
                onRetry={() => void refreshProviders()}
                isRetrying={isRefreshing}
                chatModel={chatModel}
                onSelectActiveConnection={onSelectActiveConnection}
                onOpenProvider={selectProvider}
              />
            )}
          </div>
        </section>

        {selectedProvider && (
          <ProviderAuthPanel
            key={selectedProvider.id}
            provider={selectedProvider}
            isConnecting={connectingProviderId === selectedProvider.id}
            isDisconnecting={disconnectingConnectionId !== null}
            authorizationUrl={authorizationUrls[selectedProvider.id] ?? null}
            error={actionError}
            onConnect={connectProvider}
            onDisconnect={disconnectProvider}
            onClearError={clearActionError}
            onReopenAuthorization={() => void reopenAuthorization(selectedProvider.id)}
            onClose={closeProviderPanel}
          />
        )}
      </div>
    </div>
  );
}
