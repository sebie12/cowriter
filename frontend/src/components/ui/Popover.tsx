import { useEffect, useLayoutEffect, useRef, useState, type CSSProperties, type KeyboardEvent, type ReactNode } from "react";
import { createPortal } from "react-dom";

/** Where the popover opens, relative to the control that opened it. */
export type PopoverPlacement = "below" | "below-end" | "right-top" | "right-bottom";

interface PopoverProps {
  anchor: HTMLElement;
  placement: PopoverPlacement;
  /** "menu" gets arrow-key movement between its `[role=menuitem]` children. */
  role: "menu" | "dialog";
  label: string;
  className?: string;
  onClose: () => void;
  children: ReactNode;
}

const GAP = 6;

function placementStyle(anchor: HTMLElement, placement: PopoverPlacement): CSSProperties {
  const rect = anchor.getBoundingClientRect();
  // Beside the sidebar rather than over it, wherever in the sidebar the control sits.
  const right = Math.max(rect.right, anchor.closest(".sidebar")?.getBoundingClientRect().right ?? 0);
  switch (placement) {
    case "below":
      return { left: rect.left, top: rect.bottom + GAP, minWidth: rect.width };
    case "below-end":
      return { right: window.innerWidth - rect.right, top: rect.bottom + GAP, minWidth: rect.width };
    case "right-top":
      return { left: right + GAP, top: rect.top };
    case "right-bottom":
      return { left: right + GAP, bottom: window.innerHeight - rect.bottom };
  }
}

/**
 * A small non-modal panel anchored to a sidebar control. Escape or a click elsewhere
 * closes it and gives focus back to the control.
 */
export function Popover({ anchor, placement, role, label, className = "", onClose, children }: PopoverProps) {
  const panelRef = useRef<HTMLDivElement | null>(null);
  const [style, setStyle] = useState<CSSProperties>(() => placementStyle(anchor, placement));

  useLayoutEffect(() => {
    const items = panelRef.current?.querySelectorAll<HTMLElement>(role === "menu" ? "[role=menuitem]:not([disabled])" : "button, a[href]");
    (items?.[0] ?? panelRef.current)?.focus();
  }, [role]);

  useEffect(() => {
    const close = (returnFocus: boolean) => {
      onClose();
      if (returnFocus) {
        anchor.focus();
      }
    };
    const onPointerDown = (event: PointerEvent) => {
      const target = event.target as Node;
      if (!panelRef.current?.contains(target) && !anchor.contains(target)) {
        close(false);
      }
    };
    const onKeyDown = (event: globalThis.KeyboardEvent) => {
      if (event.key === "Escape") {
        event.stopPropagation();
        close(true);
      }
    };
    const onResize = () => setStyle(placementStyle(anchor, placement));
    document.addEventListener("pointerdown", onPointerDown, true);
    document.addEventListener("keydown", onKeyDown, true);
    window.addEventListener("resize", onResize);
    return () => {
      document.removeEventListener("pointerdown", onPointerDown, true);
      document.removeEventListener("keydown", onKeyDown, true);
      window.removeEventListener("resize", onResize);
    };
  }, [anchor, onClose, placement]);

  const onMenuKeyDown = (event: KeyboardEvent<HTMLDivElement>) => {
    if (role !== "menu") {
      return;
    }
    const items = Array.from(panelRef.current?.querySelectorAll<HTMLElement>("[role=menuitem]:not([disabled])") ?? []);
    const index = items.indexOf(document.activeElement as HTMLElement);
    let next: number | null = null;
    if (event.key === "ArrowDown") next = (index + 1) % items.length;
    if (event.key === "ArrowUp") next = (index - 1 + items.length) % items.length;
    if (event.key === "Home") next = 0;
    if (event.key === "End") next = items.length - 1;
    if (event.key === "Tab") {
      onClose();
      return;
    }
    if (next !== null && items.length > 0) {
      event.preventDefault();
      items[next].focus();
    }
  };

  return createPortal(
    <div
      ref={panelRef}
      className={`sidebar-popover ${className}`}
      style={style}
      role={role}
      aria-label={label}
      tabIndex={-1}
      onKeyDown={onMenuKeyDown}
    >
      {children}
    </div>,
    document.body,
  );
}
