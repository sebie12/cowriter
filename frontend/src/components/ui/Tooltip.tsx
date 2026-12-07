import { cloneElement, useEffect, useId, useRef, useState, type FocusEvent, type ReactElement, type ReactNode } from "react";
import { createPortal } from "react-dom";

/** How long the pointer rests on a control before its tooltip shows. Keyboard focus shows it at once. */
const HOVER_DELAY_MS = 450;

interface TooltipProps {
  /** Shown beside the control. Screen readers get `description` instead, through aria-describedby. */
  content: ReactNode;
  /** Plain text read as the control's description; omit when the control's name already says it all. */
  description?: string;
  /** Hide the tooltip, e.g. while the control's own menu is open. */
  disabled?: boolean;
  children: ReactElement<Record<string, unknown>>;
}

/**
 * A tooltip to the right of a sidebar control. Unlike `title`, it also shows on keyboard
 * focus, can hold a shortcut, and never covers the control itself.
 */
export function Tooltip({ content, description, disabled = false, children }: TooltipProps) {
  const descriptionId = useId();
  const triggerRef = useRef<HTMLElement | null>(null);
  const timerRef = useRef<number | null>(null);
  const [position, setPosition] = useState<{ left: number; top: number } | null>(null);

  const clearTimer = () => {
    if (timerRef.current !== null) {
      window.clearTimeout(timerRef.current);
      timerRef.current = null;
    }
  };
  const show = () => {
    const trigger = triggerRef.current;
    if (!trigger || disabled) {
      return;
    }
    const rect = trigger.getBoundingClientRect();
    const sidebar = trigger.closest(".sidebar")?.getBoundingClientRect();
    // Past the sidebar's edge, so the tooltip never sits on top of the next control.
    setPosition({ left: Math.max(rect.right, sidebar?.right ?? 0) + 8, top: rect.top + rect.height / 2 });
  };
  const hide = () => {
    clearTimer();
    setPosition(null);
  };

  useEffect(() => {
    if (disabled) {
      hide();
    }
  }, [disabled]);
  useEffect(() => () => clearTimer(), []);
  useEffect(() => {
    if (!position) {
      return;
    }
    const onKeyDown = (event: KeyboardEvent) => {
      if (event.key === "Escape") {
        hide();
      }
    };
    window.addEventListener("keydown", onKeyDown);
    window.addEventListener("resize", hide);
    return () => {
      window.removeEventListener("keydown", onKeyDown);
      window.removeEventListener("resize", hide);
    };
  }, [position]);

  const props = children.props;
  const chain = (name: string, handler: (event: never) => void) => (event: never) => {
    handler(event);
    (props[name] as ((event: never) => void) | undefined)?.(event);
  };
  const existingDescription = props["aria-describedby"] as string | undefined;

  const trigger = cloneElement(children, {
    ref: (element: HTMLElement | null) => {
      triggerRef.current = element;
      const ref = (children as unknown as { props: { ref?: unknown } }).props.ref;
      if (typeof ref === "function") {
        ref(element);
      }
    },
    "aria-describedby": description
      ? [existingDescription, descriptionId].filter(Boolean).join(" ")
      : existingDescription,
    onPointerEnter: chain("onPointerEnter", () => {
      clearTimer();
      timerRef.current = window.setTimeout(show, HOVER_DELAY_MS);
    }),
    onPointerLeave: chain("onPointerLeave", hide),
    onPointerDown: chain("onPointerDown", hide),
    onFocus: chain("onFocus", (event: FocusEvent<HTMLElement>) => {
      if (event.currentTarget.matches(":focus-visible")) {
        show();
      }
    }),
    onBlur: chain("onBlur", hide),
  });

  return (
    <>
      {trigger}
      {description && <span id={descriptionId} className="sr-only">{description}</span>}
      {position && createPortal(
        <div className="sidebar-tooltip" style={{ left: position.left, top: position.top }} aria-hidden="true">
          {content}
        </div>,
        document.body,
      )}
    </>
  );
}

/** A key combination, drawn the way the platform writes it. */
export function Shortcut({ keys }: { keys: string[] }) {
  return (
    <span className="shortcut">
      {keys.map((key) => <kbd key={key}>{key}</kbd>)}
    </span>
  );
}

export const MOD_KEY = typeof navigator !== "undefined" && /Mac|iPhone|iPad/.test(navigator.platform) ? "⌘" : "Ctrl";
