import { FormEvent, useState } from "react";

const DEFAULT_OLLAMA_SERVER_URL = "http://127.0.0.1:11434";

interface ServerUrlStepProps {
  isConnecting: boolean;
  /** The connected server's address: the step edits it rather than connecting anew. */
  initialServerUrl?: string;
  /** "Step 2 of 2" when there was a method to choose first; otherwise nothing. */
  stepLabel: string | null;
  onBack?: () => void;
  onCancel: () => void;
  onSubmit: (serverUrl: string) => Promise<void>;
}

function validateServerUrl(value: string): string | null {
  try {
    const url = new URL(value);
    if (url.protocol !== "http:" && url.protocol !== "https:") {
      return "Use an HTTP or HTTPS URL.";
    }
    if (url.username || url.password) {
      return "Do not include credentials in the server URL.";
    }
    const hostname = url.hostname.toLowerCase();
    const ipv4Parts = hostname.split(".");
    const isIpv4Loopback = ipv4Parts.length === 4
      && ipv4Parts[0] === "127"
      && ipv4Parts.every((part) => /^\d{1,3}$/.test(part) && Number(part) <= 255);
    if (hostname !== "localhost" && hostname !== "[::1]" && !isIpv4Loopback) {
      return "Use an Ollama server running on this computer.";
    }
    if (url.pathname !== "/" || url.search || url.hash) {
      return "Enter only the server address, without a path, query, or fragment.";
    }
  } catch {
    return "Enter a valid server URL.";
  }

  return null;
}

export function ServerUrlStep({ isConnecting, initialServerUrl, stepLabel, onBack, onCancel, onSubmit }: ServerUrlStepProps) {
  const editing = initialServerUrl !== undefined;
  const [serverUrl, setServerUrl] = useState(initialServerUrl ?? DEFAULT_OLLAMA_SERVER_URL);
  const [validationError, setValidationError] = useState<string | null>(null);

  const submit = (event: FormEvent<HTMLFormElement>) => {
    event.preventDefault();
    if (isConnecting) {
      return;
    }

    const normalizedInput = serverUrl.trim();
    const nextError = validateServerUrl(normalizedInput);
    setValidationError(nextError);
    if (nextError) {
      return;
    }

    void onSubmit(normalizedInput);
  };

  return (
    <form className="auth-step auth-form" onSubmit={submit}>
      <div className="auth-step-heading">
        {stepLabel && <span>{stepLabel}</span>}
        <h3>Ollama server address</h3>
        <p>
          Ollama runs your models on this computer. If it isn't installed yet, get it from ollama.com, open it,
          and leave the address below as it is unless you changed it.
        </p>
      </div>

      <label>
        <span>Server URL</span>
        <input
          autoFocus
          type="url"
          aria-invalid={validationError ? true : undefined}
          aria-errormessage={validationError ? "server-url-error" : undefined}
          value={serverUrl}
          placeholder={DEFAULT_OLLAMA_SERVER_URL}
          disabled={isConnecting}
          spellCheck={false}
          onChange={(event) => {
            setServerUrl(event.target.value);
            setValidationError(null);
          }}
        />
      </label>
      {validationError && <p id="server-url-error" className="auth-field-error" role="alert">{validationError}</p>}
      <p className="auth-field-note">Cowriter checks that the server answers. No key or password is needed.</p>

      <div className="auth-panel-actions">
        <button className="provider-secondary-button" type="button" disabled={isConnecting} onClick={onBack ?? onCancel}>
          {onBack ? "Back" : "Cancel"}
        </button>
        <button className="provider-primary-button" type="submit" disabled={isConnecting || !serverUrl.trim()}>
          {isConnecting ? "Checking server…" : editing ? "Save" : "Connect"}
        </button>
      </div>
    </form>
  );
}
