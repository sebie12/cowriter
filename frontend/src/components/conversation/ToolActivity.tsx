import type { ToolCall } from "../../types";
import { toolActivity } from "./toolActivity";

/** One friendly line saying what the model is doing while a tool runs. */
export function ToolActivity({ toolCall }: { toolCall: ToolCall }) {
  return (
    <div className="message-row assistant-message tool-activity" role="status" aria-live="polite">
      <span className="tool-activity-dot" aria-hidden="true" />
      <span key={toolCall.toolName} className="tool-activity-text">{toolActivity(toolCall.toolName)}</span>
    </div>
  );
}
