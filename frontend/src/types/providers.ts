export type ProviderConnectionStatus = "disconnected" | "connecting" | "connected" | "error";
export type ConnectableAuthMethod = "api_key" | "oauth" | "local";

export interface ProviderConnection {
  id: number;
  providerId: string;
  authType: string;
  accountLabel: string;
  endpointUrl?: string;
  createdAt?: string;
  updatedAt?: string;
  status: ProviderConnectionStatus;
}

export interface SupportedProvider {
  id: string;
  name: string;
  description?: string;
  authMethods: string[];
  chatSupported: boolean;
}

export interface ProviderSummary extends SupportedProvider {
  status: ProviderConnectionStatus;
  connection?: ProviderConnection;
}

export interface ProviderModel {
  id: string;
  name?: string;
  providerId: string;
  /** What the provider says the model can do ("completion", "tools", "vision"…); null when it doesn't say. */
  capabilities: string[] | null;
  /** e.g. "4.2B"; null when unknown. */
  parameterSize: string | null;
}

/**
 * Cowriter's chat and proofreading hand the model tools (search sources, read files), so a model
 * without them fails there. Unknown capabilities (cloud providers) count as able.
 */
export function canUseTools(model: Pick<ProviderModel, "capabilities">): boolean {
  return model.capabilities === null || model.capabilities.includes("tools");
}

export interface ConnectProviderInput {
  providerId: string;
  authMethod: ConnectableAuthMethod;
  apiKey?: string;
  accountLabel?: string;
  serverUrl?: string;
}

export interface ProviderAuthorization {
  providerId: string;
  status: "connecting";
  attemptId: string;
  authorizationUrl: string;
}

export interface OAuthConnectionStatus {
  providerId: string;
  status: "connecting" | "connected" | "error";
  error?: string;
}
