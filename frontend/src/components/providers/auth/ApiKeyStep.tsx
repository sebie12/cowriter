import { FormEvent, useState } from "react";

interface ApiKeyStepProps {
  providerName: string;
  /** Where to create a key, when Cowriter knows it. */
  keyHelp?: { url: string; label: string };
  isConnecting: boolean;
  /** The provider already has a key: this one replaces it. */
  replacing: boolean;
  /** "Step 2 of 2" when there was a method to choose first; otherwise nothing. */
  stepLabel: string | null;
  onBack?: () => void;
  onCancel: () => void;
  onOpenLink: (url: string) => void;
  onSubmit: (apiKey: string) => Promise<void>;
}

export function ApiKeyStep({
  providerName,
  keyHelp,
  isConnecting,
  replacing,
  stepLabel,
  onBack,
  onCancel,
  onOpenLink,
  onSubmit,
}: ApiKeyStepProps) {
  const [apiKey, setApiKey] = useState("");

  const submit = (event: FormEvent<HTMLFormElement>) => {
    event.preventDefault();
    const submittedKey = apiKey.trim();
    if (!submittedKey || isConnecting) {
      return;
    }

    setApiKey("");
    void onSubmit(submittedKey);
  };

  return (
    <form className="auth-step auth-form" onSubmit={submit}>
      <div className="auth-step-heading">
        {stepLabel && <span>{stepLabel}</span>}
        <h3>{replacing ? `Paste a new ${providerName} API key` : `Paste your ${providerName} API key`}</h3>
        <p>
          {keyHelp ? (
            <>
              Create one at{" "}
              <button className="auth-inline-link" type="button" onClick={() => onOpenLink(keyHelp.url)}>
                {keyHelp.label}
              </button>
              , which opens in your browser.{" "}
            </>
          ) : `Create one in your ${providerName} account. `}
          Using {providerName} is billed to that account.
        </p>
      </div>

      <label>
        <span>API key</span>
        <input
          autoFocus
          autoComplete="off"
          type="password"
          value={apiKey}
          placeholder={`Paste your ${providerName} API key`}
          disabled={isConnecting}
          spellCheck={false}
          onChange={(event) => setApiKey(event.target.value)}
        />
      </label>
      <p className="auth-field-note">
        Cowriter keeps the key in your system's keychain on this computer, not in its own files.
        {replacing && " The old key is removed once the new one works."}
      </p>

      <div className="auth-panel-actions">
        <button className="provider-secondary-button" type="button" disabled={isConnecting} onClick={onBack ?? onCancel}>
          {onBack ? "Back" : "Cancel"}
        </button>
        <button className="provider-primary-button" type="submit" disabled={isConnecting || !apiKey.trim()}>
          {isConnecting ? "Checking key…" : replacing ? "Save key" : "Connect"}
        </button>
      </div>
    </form>
  );
}
