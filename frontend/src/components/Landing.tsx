import { useState } from "react";
import type { Project } from "../types";
import { PlusIcon, SearchIcon, SettingsIcon } from "./ui/Icons";
import { AsciiQuill } from "./ui/AsciiQuill";
import { displayPath } from "../utils/paths";
import { handleWindowDragMouseDown } from "../services/appWindow";

interface LandingProps {
  projects: Project[];
  isProjectsLoading: boolean;
  projectsError: string | null;
  error: string | null;
  onNewProject: () => void;
  onSelectProject: (projectId: string) => void;
  onOpenSettings: () => void;
}

// Past this many projects the menu gets a filter box.
const FILTER_THRESHOLD = 6;

function projectTime(project: Project): string {
  const date = new Date(project.updatedAt);
  const today = new Date();
  if (date.toDateString() === today.toDateString()) {
    return date.toLocaleTimeString([], { hour: "2-digit", minute: "2-digit" });
  }
  return date.toLocaleDateString([], { month: "short", day: "numeric" });
}

export function Landing({
  projects,
  isProjectsLoading,
  projectsError,
  error,
  onNewProject,
  onSelectProject,
  onOpenSettings,
}: LandingProps) {
  const [query, setQuery] = useState("");
  const normalizedQuery = query.trim().toLowerCase();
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

      <section
        className={`landing-menu ${isFirstRun ? "first-run" : ""}`}
        aria-labelledby={isFirstRun ? undefined : "landing-menu-title"}
        aria-label={isFirstRun ? "Projects" : undefined}
      >
        {!isFirstRun && (
          <header className="landing-menu-header">
            <h2 id="landing-menu-title">Recent projects</h2>
            {projects.length > FILTER_THRESHOLD && (
              <label className="landing-filter">
                <SearchIcon size={14} aria-hidden="true" />
                <input
                  type="search"
                  value={query}
                  placeholder="Filter"
                  aria-label="Filter projects"
                  onChange={(event) => setQuery(event.target.value)}
                />
              </label>
            )}
          </header>
        )}

        <nav className="landing-projects" aria-label="Recent projects" aria-busy={isProjectsLoading}>
          {isProjectsLoading ? (
            <p className="landing-empty" role="status">Loading projects…</p>
          ) : projectsError ? (
            <p className="landing-empty" role="alert">{projectsError}</p>
          ) : projects.length === 0 ? (
            <p className="landing-empty">No projects yet. Create one to start writing.</p>
          ) : visibleProjects.length === 0 ? (
            <p className="landing-empty" role="status">No matching projects</p>
          ) : (
            visibleProjects.map((project) => (
              <button
                className="landing-project"
                key={project.id}
                type="button"
                title={project.path ? displayPath(project.path) : project.title}
                onClick={() => onSelectProject(project.id)}
              >
                <span className="landing-project-title">{project.title}</span>
                {/* Every row has a second line, so rows keep one rhythm. */}
                <span className={`landing-project-path ${project.path ? "" : "none"}`}>
                  {project.path ? displayPath(project.path) : "No project folder"}
                </span>
                <time className="landing-project-time" dateTime={project.updatedAt}>{projectTime(project)}</time>
              </button>
            ))
          )}
        </nav>

        <button className={`landing-new-project ${isFirstRun ? "primary" : ""}`} type="button" onClick={onNewProject}>
          <PlusIcon size={16} aria-hidden="true" />
          <span>New project</span>
        </button>
      </section>

      <button className="landing-settings" type="button" aria-label="Settings" title="Settings" onClick={onOpenSettings}>
        <SettingsIcon size={18} aria-hidden="true" />
      </button>
    </main>
  );
}
