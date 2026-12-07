import { useEffect, useState } from "react";

const STORAGE_KEY = "cowriter.sidebar-collapsed.v1";
/** Below this window width the sidebar starts collapsed, so the draft keeps its room. */
const NARROW_QUERY = "(max-width: 900px)";

function loadCollapsed() {
  try {
    return window.localStorage.getItem(STORAGE_KEY) === "true";
  } catch {
    return false;
  }
}

/**
 * Whether the sidebar is collapsed. Wide windows remember the user's choice between
 * sessions; narrow ones collapse it until the user opens it again, and going back to
 * a wide window restores the remembered choice.
 */
export function useSidebarCollapse() {
  const [preferred, setPreferred] = useState(loadCollapsed);
  const [isNarrow, setIsNarrow] = useState(() => window.matchMedia(NARROW_QUERY).matches);
  // The user's choice while the window is narrow; cleared whenever the width class changes.
  const [narrowChoice, setNarrowChoice] = useState<boolean | null>(null);

  useEffect(() => {
    const query = window.matchMedia(NARROW_QUERY);
    const onChange = () => {
      setIsNarrow(query.matches);
      setNarrowChoice(null);
    };
    query.addEventListener("change", onChange);
    return () => query.removeEventListener("change", onChange);
  }, []);

  const collapsed = isNarrow ? narrowChoice ?? true : preferred;

  const toggle = () => {
    if (isNarrow) {
      setNarrowChoice(!collapsed);
      return;
    }
    const next = !collapsed;
    setPreferred(next);
    try {
      window.localStorage.setItem(STORAGE_KEY, String(next));
    } catch {
      // Not remembered across sessions; the toggle still works.
    }
  };

  return { collapsed, toggle };
}
