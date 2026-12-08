import { useId, useRef, type ReactNode } from "react";
import { useDialogFocus } from "../../hooks/useDialogFocus";

interface ConfirmDialogProps {
  title: string;
  children: ReactNode;
  /** The action that goes ahead, e.g. "Save anyway". */
  confirmLabel: string;
  /** The safe choice, focused first, e.g. "Keep editing". */
  cancelLabel: string;
  onConfirm: () => void;
  onCancel: () => void;
}

/** Asks before something that can't be taken back. The safe choice has focus, and Escape picks it. */
export function ConfirmDialog({ title, children, confirmLabel, cancelLabel, onConfirm, onCancel }: ConfirmDialogProps) {
  const titleId = useId();
  const bodyId = useId();
  const dialogRef = useRef<HTMLElement | null>(null);
  const cancelRef = useRef<HTMLButtonElement | null>(null);
  useDialogFocus(dialogRef, cancelRef);

  return (
    <div className="settings-overlay">
      <div className="settings-mask" aria-hidden="true" onMouseDown={onCancel} />
      <section
        ref={dialogRef}
        className="confirm-dialog"
        role="alertdialog"
        aria-modal="true"
        aria-labelledby={titleId}
        aria-describedby={bodyId}
        tabIndex={-1}
        onKeyDown={(event) => {
          if (event.key === "Escape") {
            event.stopPropagation();
            onCancel();
          }
        }}
      >
        <h2 id={titleId}>{title}</h2>
        <div id={bodyId} className="confirm-dialog-body">{children}</div>
        <div className="confirm-dialog-actions">
          <button ref={cancelRef} type="button" className="confirm-dialog-cancel" onClick={onCancel}>
            {cancelLabel}
          </button>
          <button type="button" className="confirm-dialog-confirm" onClick={onConfirm}>
            {confirmLabel}
          </button>
        </div>
      </section>
    </div>
  );
}
