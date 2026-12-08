import { useRef, useState, type KeyboardEvent } from "react";
import type { Project } from "../types";
import { ChevronRightIcon, CloudIcon, LocalIcon, PlusIcon, RefreshIcon, SearchIcon, SettingsIcon, WarningIcon } from "./ui/Icons";
import type { SidebarModel } from "./Sidebar";
import { AsciiQuill } from "./ui/AsciiQuill";
import { displayPath } from "../utils/paths";
import { MOD_KEY, Shortcut } from "./ui/Tooltip";
import { handleWindowDragMouseDown } from "../services/appWindow";

interface LandingProps {
  projects: Project[];
  isProjectsLoading: boolean;
  projectsError: string | null;
  /** The local server didn't answer; the list retries on its own. */
  isServerDown: boolean;
  isRetrying: boolean;
  onRetry: () => void;
  error: string | null;
  /** The chat model, or null when none is set up. */
  model: SidebarModel | null;
  isModelLoading: boolean;
  onNewProject: () => void;
  onSelectProject: (projectId: string) => void;
  onOpenSettings: () => void;
}

// Past this many projects the menu gets a filter box.
const FILTER_THRESHOLD = 6;

/** "Today, 10:46", "Yesterday", or a date, so a bare clock time never leaves the day unclear. */
function projectTime(project: Project): string {
  const date = new Date(project.updatedAt);
  const today = new Date();
  const yesterday = new Date(today);
  yesterday.setDate(today.getDate() - 1);
  if (date.toDateString() === today.toDateString()) {
    return `Today, ${date.toLocaleTimeString([], { hour: "2-digit", minute: "2-digit" })}`;
  }
  if (date.toDateString() === yesterday.toDateString()) {
    return "Yesterday";
  }
  return date.toLocaleDateString([], {
    month: "short",
    day: "numeric",
    ...(date.getFullYear() === today.getFullYear() ? {} : { year: "numeric" }),
  });
}

export function Landing({
  projects,
  isProjectsLoading,
  projectsError,
  isServerDown,
  isRetrying,
  onRetry,
  error,
  model,
  isModelLoading,
  onNewProject,
  onSelectProject,
  onOpenSettings,
}: LandingProps) {
  const [query, setQuery] = useState("");
  const normalizedQuery = query.trim().toLowerCase();
  const listRef = useRef<HTMLUListElement | null>(null);
  const projectButtons = () => [...(listRef.current?.querySelectorAll<HTMLButtonElement>(".landing-project") ?? [])];

  // Up/Down, Home/End move between projects; Tab still leaves the list.
  const handleListKeyDown = (event: KeyboardEvent<HTMLUListElement>) => {
    if (!["ArrowUp", "ArrowDown", "Home", "End"].includes(event.key)) {
      return;
    }
    const buttons = projectButtons();
    const index = buttons.indexOf(document.activeElement as HTMLButtonElement);
    if (index === -1) {
      return;
    }
    event.preventDefault();
    const next = event.key === "Home"
      ? 0
      : event.key === "End"
        ? buttons.length - 1
        : event.key === "ArrowUp"
          ? Math.max(0, index - 1)
          : Math.min(buttons.length - 1, index + 1);
    buttons[next]?.focus();
  };

  // First run: no list to show, so the card is just the way in.
  const isFirstRun = !isProjectsLoading && !projectsError && projects.length === 0;
  const visibleProjects = normalizedQuery
    ? projects.filter((project) => project.title.toLowerCase().includes(normalizedQuery))
    : projects;

  return (
    <main className="landing" data-dialog-fallback-focus tabIndex={-1}>
      <div className="window-drag-strip" aria-hidden="true" onMouseDown={handleWindowDragMouseDown} />
      {error && (
        <div className="error-banner" role="alert">
          <span>{error}</span>
        </div>
      )}

      <div className="landing-hero">
        <AsciiQuill className="hero-quill" />
        <h1 className="landing-wordmark">Cowriter</h1>
      </div>

      <div className="landing-side">
        <section
          className={`landing-menu ${isFirstRun ? "first-run" : ""}`}
          aria-labelledby={isFirstRun ? undefined : "landing-menu-title"}
          aria-label={isFirstRun ? "Projects" : undefined}
        >
          {!isFirstRun && (
            <header className="landing-menu-header">
              <h2 id="landing-menu-title">Your projects</h2>
              {projects.length > FILTER_THRESHOLD && (
                <label className="landing-filter">
                  <SearchIcon size={14} aria-hidden="true" />
                  <input
                    type="search"
                    value={query}
                    placeholder="Filter"
                    aria-label="Filter projects"
                    onChange={(event) => setQuery(event.target.value)}
                    onKeyDown={(event) => {
                      // Enter opens the top match; Down moves into the list.
                      if (event.key === "Enter" && visibleProjects.length > 0) {
                        event.preventDefault();
                        onSelectProject(visibleProjects[0].id);
                      } else if (event.key === "ArrowDown") {
                        event.preventDefault();
                        projectButtons()[0]?.focus();
                      }
                    }}
                  />
                </label>
              )}
            </header>
          )}

          <nav
            className="landing-projects"
            aria-labelledby={isFirstRun ? undefined : "landing-menu-title"}
            aria-label={isFirstRun ? "Projects" : undefined}
            aria-busy={isProjectsLoading}
          >
            {isProjectsLoading ? (
              <p className="landing-empty" role="status">Loading projects…</p>
            ) : projectsError ? (
              <div className="landing-problem" role="alert">
                <WarningIcon size={18} />
                <div>
                  <p className="landing-problem-title">
                    {isServerDown ? "Can't reach Cowriter's local server" : "Couldn't load your projects"}
                  </p>
                  <p>
                    {isServerDown
                      ? "Your projects, chats and AI help all run through a server on this computer. Start it, and this page reconnects on its own."
                      : projectsError}
                  </p>
                </div>
              </div>
            ) : projects.length === 0 ? (
              // First run: say what Cowriter is for before asking for a project.
              <div className="landing-intro">
                <h2>Write your thesis from your own sources</h2>
                <p>
                  Cowriter searches and cites the papers you add, and checks your draft against them.
                  The writing stays yours. Start with a project for your essay.
                </p>
              </div>
            ) : visibleProjects.length === 0 ? (
              <p className="landing-empty" role="status">No matching projects</p>
            ) : (
              <ul className="landing-project-list" ref={listRef} onKeyDown={handleListKeyDown}>
                {visibleProjects.map((project) => (
                  <li key={project.id}>
                    <button
                      className="landing-project"
                      type="button"
                      title={project.path ? `${project.title}\n${displayPath(project.path)}` : project.title}
                      onClick={() => onSelectProject(project.id)}
                    >
                      <span className="landing-project-title">{project.title}</span>
                      {/* Every row has a second line, so rows keep one rhythm. */}
                      {project.pathMissing ? (
                        <span className="landing-project-path missing">
                          <WarningIcon size={12} />
                          Folder not found: {displayPath(project.path ?? "")}
                        </span>
                      ) : (
                        <span className={`landing-project-path ${project.path ? "" : "none"}`}>
                          {project.path ? displayPath(project.path) : "No project folder"}
                        </span>
                      )}
                      <time className="landing-project-time" dateTime={project.updatedAt}>{projectTime(project)}</time>
                    </button>
                  </li>
                ))}
              </ul>
            )}
          </nav>

          {/* A new project can't be saved while the server is unreachable, so retrying takes its place. */}
          {projectsError ? (
            <button className="landing-new-project" type="button" disabled={isRetrying} onClick={onRetry}>
              <RefreshIcon size={16} aria-hidden="true" />
              <span>{isRetrying ? "Checking…" : "Try again"}</span>
            </button>
          ) : (
            <button
              className={`landing-new-project ${isFirstRun ? "primary" : ""}`}
              type="button"
              aria-keyshortcuts={MOD_KEY === "Ctrl" ? "Control+N" : "Meta+N"}
              onClick={onNewProject}
            >
              <PlusIcon size={16} aria-hidden="true" />
              <span>New project</span>
              <span className="landing-shortcut" aria-hidden="true"><Shortcut keys={[MOD_KEY, "N"]} /></span>
            </button>
          )}
        </section>

        {/* Whether AI help is ready, and where it runs, before a project is opened. */}
        {!projectsError && !isModelLoading && (
          model ? (
            <button
              className={`landing-model ${model.noTools ? "no-tools" : ""}`}
              type="button"
              aria-label={`Chat model: ${model.name}, ${model.noTools ? "can't use tools, so chat and proofreading won't work. Choose another" : model.local ? "runs on this computer" : "runs with a cloud provider"}. Change it in Settings.`}
              onClick={() => onOpenSettings()}
            >
              {model.noTools ? <WarningIcon size={15} /> : model.local ? <LocalIcon size={15} /> : <CloudIcon size={15} />}
              <span>Chat model: <strong>{model.name}</strong></span>
              <span className="landing-model-where">· {model.noTools ? "can't use tools, choose another" : model.local ? "on this computer" : "cloud provider"}</span>
            </button>
          ) : (
            <button className="landing-model missing" type="button" onClick={() => onOpenSettings()}>
              <WarningIcon size={15} />
              <span>Connect a model to use AI help</span>
              <ChevronRightIcon size={14} />
            </button>
          )
        )}
      </div>

      <button
        className="landing-settings"
        type="button"
        aria-keyshortcuts={MOD_KEY === "Ctrl" ? "Control+," : "Meta+,"}
        title={`Settings (${MOD_KEY}+,)`}
        onClick={() => onOpenSettings()}
      >
        <SettingsIcon size={18} aria-hidden="true" />
        <span>Settings</span>
      </button>
    </main>
  );
}
