import { useLayoutEffect, useRef, type TextareaHTMLAttributes } from "react";

interface AutoTextareaProps extends TextareaHTMLAttributes<HTMLTextAreaElement> {
  value: string;
  /** Height cap in pixels; past it the text scrolls. */
  maxHeight?: number;
}

/**
 * A textarea that grows with its text, so nothing hides behind a scrollbar until it is long.
 * (CSS `field-sizing` would do this, but the Linux webview doesn't support it.)
 */
export function AutoTextarea({ value, maxHeight = 480, style, ...props }: AutoTextareaProps) {
  const ref = useRef<HTMLTextAreaElement | null>(null);
  useLayoutEffect(() => {
    const element = ref.current;
    if (!element) {
      return;
    }
    element.style.height = "auto";
    const borders = element.offsetHeight - element.clientHeight;
    element.style.height = `${Math.min(element.scrollHeight + borders, maxHeight)}px`;
  }, [value, maxHeight]);
  return <textarea ref={ref} value={value} style={{ ...style, overflowY: "auto" }} {...props} />;
}
