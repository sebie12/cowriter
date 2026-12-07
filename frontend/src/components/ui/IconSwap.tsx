import type { ReactNode } from "react";

interface IconSwapProps<Key extends string> {
  /** Which icon is showing. */
  active: Key;
  icons: Record<Key, ReactNode>;
  className?: string;
}

/**
 * Stacks the icons in one cell and cross-fades between them: the outgoing icon blurs and
 * shrinks away while the incoming one comes into focus (no motion with reduced motion).
 */
export function IconSwap<Key extends string>({ active, icons, className }: IconSwapProps<Key>) {
  return (
    <span className={className ? `icon-swap ${className}` : "icon-swap"} aria-hidden="true">
      {(Object.keys(icons) as Key[]).map((key) => (
        <span key={key} className="icon-swap-item" data-active={key === active}>
          {icons[key]}
        </span>
      ))}
    </span>
  );
}
