interface OAuthStepProps {
  providerName: string;
  isConnecting: boolean;
  isWaiting: boolean;
  canReopenBrowser: boolean;
  onBack?: () => void;
  /** "Step 2 of 2" when there was a method to choose first; otherwise nothing. */
  stepLabel: string | null;
  onCancel: () => void;
  onReopenBrowser: () => void;
  onSignIn: () => Promise<boolean>;
}

function oauthProviderName(providerName: string): string {
  return /google|gemini/i.test(providerName) ? "Google" : providerName;
}

export function OAuthStep({
  providerName,
  isConnecting,
  isWaiting,
  canReopenBrowser,
  onBack,
  stepLabel,
  onCancel,
  onReopenBrowser,
  onSignIn,
}: OAuthStepProps) {
  const signInProviderName = oauthProviderName(providerName);

  if (isWaiting) {
    return (
      <div className="auth-step oauth-browser-step">
        <div className="oauth-browser-visual oauth-browser-visual-waiting" aria-hidden="true">
          <span className="oauth-spinner" />
        </div>
        <div className="auth-step-heading oauth-browser-copy">
          <h3>Waiting for you to sign in</h3>
          <p>Finish signing in in your browser. This panel updates by itself when you're done.</p>
        </div>
        <div className="oauth-waiting-message" role="status">
          <span>Don't see the sign-in page? Open it again below.</span>
        </div>
        <div className="auth-panel-actions oauth-browser-actions">
          {canReopenBrowser && (
            <button className="provider-secondary-button" type="button" onClick={onReopenBrowser}>
              Open browser again
            </button>
          )}
          <button className="provider-secondary-button" type="button" onClick={onCancel}>Cancel</button>
        </div>
      </div>
    );
  }

  return (
    <div className="auth-step oauth-browser-step">
      <div className="oauth-browser-visual" aria-hidden="true">
        <span className="oauth-browser-ring" />
      </div>
      <div className="auth-step-heading oauth-browser-copy">
        {stepLabel && <span>{stepLabel}</span>}
        <h3>Sign in using your browser</h3>
        <p>You'll be redirected to your browser to sign in with {signInProviderName} and authorize Cowriter.</p>
      </div>
      <p className="oauth-security-note">You sign in on {signInProviderName}'s own page. Cowriter never sees your password.</p>
      <div className="auth-panel-actions oauth-browser-actions">
        <button className="provider-secondary-button" type="button" disabled={isConnecting} onClick={onBack ?? onCancel}>
          {onBack ? "Back" : "Cancel"}
        </button>
        <button
          className="provider-primary-button"
          type="button"
          disabled={isConnecting}
          onClick={() => void onSignIn()}
        >
          {isConnecting ? "Opening browser..." : `Sign in with ${signInProviderName}`}
        </button>
      </div>
    </div>
  );
}
