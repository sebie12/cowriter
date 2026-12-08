const API_BASE_URL = import.meta.env.VITE_API_BASE_URL ?? "http://127.0.0.1:5000";

/** A non-2xx backend response; `body` is the parsed JSON error body, if any. */
export class HttpError extends Error {
  constructor(message: string, readonly status: number, readonly body: unknown) {
    super(message);
    this.name = "HttpError";
  }
}

async function responseError(response: Response): Promise<Error> {
  const errorBody = await response.json().catch(() => null) as { error?: unknown } | null;
  return new HttpError(
    typeof errorBody?.error === "string"
      ? errorBody.error
      : `Backend request failed with status ${response.status}.`,
    response.status,
    errorBody,
  );
}

export async function request(path: string, options?: RequestInit): Promise<Response> {
  try {
    // FormData bodies need the browser to set the multipart Content-Type with its boundary.
    const isFormData = options?.body instanceof FormData;
    const response = await fetch(`${API_BASE_URL}${path}`, {
      ...options,
      headers: {
        ...(isFormData ? {} : { "Content-Type": "application/json" }),
        ...options?.headers,
      },
    });
    if (!response.ok) {
      throw await responseError(response);
    }
    return response;
  } catch (error) {
    if (error instanceof Error && error.name === "AbortError") {
      throw error;
    }
    if (error instanceof TypeError) {
      throw new ServerUnreachableError();
    }
    throw error;
  }
}

/** Raised when the local Flask server doesn't answer at all (not running, or still starting). */
export const SERVER_UNREACHABLE_MESSAGE = "Can't reach Cowriter's local server. Check that it's running, then try again.";

export class ServerUnreachableError extends Error {
  constructor() {
    super(SERVER_UNREACHABLE_MESSAGE);
    this.name = "ServerUnreachableError";
  }
}

export function isServerUnreachable(error: unknown): boolean {
  return error instanceof Error && error.name === "ServerUnreachableError";
}

export async function requestJson<T>(path: string, options?: RequestInit): Promise<T> {
  const response = await request(path, options);
  return response.json() as Promise<T>;
}
