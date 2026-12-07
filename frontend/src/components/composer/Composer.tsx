import { KeyboardEvent, useEffect, useRef, useState } from "react";
import { SendIcon } from "../ui/Icons";

export interface ComposerProps {
  isSending: boolean;
  canSend: boolean;
  /** No chat model is chosen; the composer points to Settings, where it is picked. */
  needsModel: boolean;
  onSend: (message: string) => void;
  onStop: () => void;
  onOpenSettings: () => void;
}

export function Composer({
  isSending,
  canSend,
  needsModel,
  onSend,
  onStop,
  onOpenSettings,
}: ComposerProps) {
  const [value, setValue] = useState("");
  const textareaRef = useRef<HTMLTextAreaElement | null>(null);

  useEffect(() => {
    const textarea = textareaRef.current;
    if (!textarea) {
      return;
    }

    textarea.style.height = "auto";
    textarea.style.height = `${Math.min(textarea.scrollHeight, 180)}px`;
  }, [value]);

  const send = () => {
    const message = value.trim();
    if (!message || isSending || !canSend) {
      return;
    }

    onSend(message);
    setValue("");
  };

  const handleKeyDown = (event: KeyboardEvent<HTMLTextAreaElement>) => {
    if (event.key === "Enter" && !event.shiftKey && !event.nativeEvent.isComposing) {
      event.preventDefault();
      send();
    }
  };

  return (
    <form
      className="composer-wrap"
      onSubmit={(event) => {
        event.preventDefault();
        send();
      }}
    >
      {needsModel && (
        <p className="composer-hint">
          <button type="button" onClick={onOpenSettings}>Choose a chat model in Settings</button>
          {" "}to start chatting.
        </p>
      )}
      <div className="composer" data-composer-card>
        <textarea
          ref={textareaRef}
          value={value}
          rows={1}
          aria-label="Message"
          placeholder="Ask Cowriter anything..."
          onChange={(event) => setValue(event.target.value)}
          onKeyDown={handleKeyDown}
        />
        {isSending ? (
          <button className="send-button stop-button" type="button" onClick={onStop} aria-label="Stop response">
            <span aria-hidden="true" />
          </button>
        ) : (
          <button className="send-button" type="submit" disabled={!canSend || !value.trim()} aria-label="Send message">
            <SendIcon />
          </button>
        )}
      </div>
    </form>
  );
}
