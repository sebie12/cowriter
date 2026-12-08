import { useState } from "react";
import { openExternalUrl } from "../../services/externalLinks";
import type { ConnectableAuthMethod, ConnectProviderInput, ProviderSummary } from "../../types/providers";
import { isConnectableAuthMethod } from "../../utils/providerAuth";
import { ApiKeyStep } from "./auth/ApiKeyStep";
import { AuthMethodStep } from "./auth/AuthMethodStep";
import { OAuthStep } from "./auth/OAuthStep";
import { ServerUrlStep } from "./auth/ServerUrlStep";
import { CloseIcon } from "../ui/Icons";

interface ProviderAuthPanelProps {
  provider: ProviderSummary;
  isConnecting: boolean;
  isDisconnecting: boolean;
  authorizationUrl: string | null;
  error: string | null;
  onConnect: (input: ConnectProviderInput) => Promise<boolean>;
  onDisconnect: (connectionId: number) => Promise<boolean>;
  onClearError: () => void;
  onClose: () => void;
  onReopenAuthorization: () => void;
}

type AuthStep = "method" | "credentials";

/** Where to create a key, for providers Cowriter knows. */
const KEY_HELP: Record<string, { url: string; label: string }> = {
  openai: { url: "https://platform.openai.com/api-keys", label: "platform.openai.com/api-keys" },
};

/** What disconnecting means, for the confirm. */
function disconnectConsequence(provider: ProviderSummary, local: boolean): string {
  return local
    ? `Cowriter stops using this ${provider.name} server. Your models stay installed in ${provider.name}.`
    : `Cowriter deletes your ${provider.name} key from this computer and stops sending anything to ${provider.name}.`;
}

export function ProviderAuthPanel({
  provider,
  isConnecting,
  isDisconnecting,
  authorizationUrl,
  error,
  onConnect,
  onDisconnect,
  onClearError,
  onClose,
  onReopenAuthorization,
}: ProviderAuthPanelProps) {
  const connectable = provider.authMethods.filter((method): method is ConnectableAuthMethod => (
    isConnectableAuthMethod(method) && (method !== "local" || provider.id === "ollama")
  ));
  // With one way to connect there is nothing to choose: go straight to it.
  const onlyMethod = connectable.length === 1 ? connectable[0] : null;
  const [step, setStep] = useState<AuthStep>(onlyMethod ? "credentials" : "method");
  const [authMethod, setAuthMethod] = useState<ConnectableAuthMethod | null>(onlyMethod);
  const [isOAuthWaiting, setIsOAuthWaiting] = useState(false);
  const [confirmingDisconnect, setConfirmingDisconnect] = useState(false);

  const connection = provider.status === "connected" ? provider.connection : undefined;
  const local = provider.authMethods.includes("local");
  const title = !connection
    ? `Connect ${provider.name}`
    : authMethod === "api_key" || connection.authType === "api_key"
      ? `${provider.name} API key`
      : local
        ? `${provider.name} server`
        : `${provider.name} account`;
  const stepLabel = onlyMethod ? null : "Step 2 of 2";

  const submitConnection = async (input: Omit<ConnectProviderInput, "providerId" | "authMethod">) => {
    if (!authMethod) {
      return false;
    }

    const connected = await onConnect({ providerId: provider.id, authMethod, ...input });
    if (connected) {
      onClose();
    }
    return connected;
  };

  const startOAuth = async () => {
    setIsOAuthWaiting(true);
    const connected = await submitConnection({});
    if (!connected) {
      setIsOAuthWaiting(false);
    }
    return connected;
  };

  const goBack = onlyMethod ? undefined : () => {
    onClearError();
    setIsOAuthWaiting(false);
    setStep("method");
  };

  const openLink = (url: string) => {
    void openExternalUrl(url).catch(() => undefined);
  };

  return (
    <aside className="provider-auth-panel" aria-labelledby="provider-auth-title">
      <header className="provider-auth-header">
        <h2 id="provider-auth-title">{title}</h2>
        <button autoFocus className="settings-close-button" type="button" onClick={onClose} aria-label={`Close ${provider.name} panel`}>
          <CloseIcon />
        </button>
      </header>

      {error && (
        <div className="settings-error auth-error" role="alert">
          <strong>{confirmingDisconnect ? "Couldn't disconnect." : "Couldn't connect."}</strong> {error}
        </div>
      )}

      {step === "method" ? (
        <AuthMethodStep
          providerId={provider.id}
          authMethods={provider.authMethods}
          selectedMethod={authMethod}
          onSelectMethod={(method) => {
            onClearError();
            setAuthMethod(method);
          }}
          onContinue={() => authMethod && setStep("credentials")}
          onCancel={onClose}
        />
      ) : authMethod === "api_key" ? (
        <ApiKeyStep
          providerName={provider.name}
          keyHelp={KEY_HELP[provider.id]}
          isConnecting={isConnecting}
          replacing={connection !== undefined}
          stepLabel={stepLabel}
          onBack={goBack}
          onCancel={onClose}
          onOpenLink={openLink}
          onSubmit={async (apiKey) => {
            await submitConnection({ apiKey });
          }}
        />
      ) : authMethod === "oauth" ? (
        <OAuthStep
          providerName={provider.name}
          isConnecting={isConnecting}
          isWaiting={isOAuthWaiting}
          canReopenBrowser={Boolean(authorizationUrl)}
          stepLabel={stepLabel}
          onBack={goBack}
          onCancel={onClose}
          onReopenBrowser={onReopenAuthorization}
          onSignIn={startOAuth}
        />
      ) : authMethod === "local" ? (
        <ServerUrlStep
          isConnecting={isConnecting}
          initialServerUrl={connection?.endpointUrl}
          stepLabel={stepLabel}
          onBack={goBack}
          onCancel={onClose}
          onSubmit={async (serverUrl) => {
            await submitConnection({ serverUrl });
          }}
        />
      ) : null}

      {connection && (
        <section className="auth-disconnect" aria-label={`Disconnect ${provider.name}`}>
          {confirmingDisconnect ? (
            <>
              <p>
                <strong>Disconnect {provider.name}?</strong> {disconnectConsequence(provider, local)} Projects that
                search their documents with it will need a search model chosen again.
              </p>
              <div className="auth-disconnect-actions">
                <button
                  autoFocus
                  className="provider-secondary-button"
                  type="button"
                  disabled={isDisconnecting}
                  onClick={() => {
                    onClearError();
                    setConfirmingDisconnect(false);
                  }}
                >
                  Keep it
                </button>
                <button
                  className="provider-danger-button"
                  type="button"
                  disabled={isDisconnecting}
                  onClick={async () => {
                    if (await onDisconnect(connection.id)) {
                      onClose();
                    }
                  }}
                >
                  {isDisconnecting ? "Disconnecting…" : "Disconnect"}
                </button>
              </div>
            </>
          ) : (
            <button
              className="auth-disconnect-start"
              type="button"
              onClick={() => {
                onClearError();
                setConfirmingDisconnect(true);
              }}
            >
              Disconnect {provider.name}…
            </button>
          )}
        </section>
      )}
    </aside>
  );
}
