import { useRef, useState, type ReactNode } from "react";
import type { Project } from "../types";
import { handleWindowDragMouseDown } from "../services/appWindow";
import { displayPath } from "../utils/paths";
import { PROJECT_VIEWS, type ProjectView } from "./projectViews";
import {
  BriefIcon,
  ChatIcon,
  ChevronUpDownIcon,
  CloudIcon,
  FileIcon,
  FolderIcon,
  FolderPlusIcon,
  HelpIcon,
  LocalIcon,
  NotebookIcon,
  PanelIcon,
  PenIcon,
  ProjectsIcon,
  SettingsIcon,
  WarningIcon,
} from "./ui/Icons";
import { QuillMark } from "./ui/QuillMark";
import { MOD_KEY, Shortcut, Tooltip } from "./ui/Tooltip";
import { Popover } from "./ui/Popover";
import { StatusGlyph } from "./documents/StatusGlyph";
import { SIDEBAR_TEXT as T } from "./sidebar/sidebarText";

const VIEW_ICONS: Record<ProjectView, (size: number) => ReactNode> = {
  work: (size) => <PenIcon size={size} />,
  documents: (size) => <FileIcon size={size} />,
  chat: (size) => <ChatIcon size={size} />,
  memories: (size) => <NotebookIcon size={size} />,
  instructions: (size) => <BriefIcon size={size} />,
};

/** Live work behind a tab, so it shows while another tab is open. */
export interface TabStatus {
  tone: "running" | "failed" | "unsaved";
  /** Shown beside the label; omitted for states without a count, like a chat reply. */
  count?: number;
  /** Read out with the tab's name, e.g. "2 reading". */
  label: string;
}

export interface SidebarModel {
  name: string;
  /** The full model id, for the tooltip. */
  id: string;
  local: boolean;
  /** The model can't use tools, so chat and proofreading won't work with it. */
  noTools: boolean;
}

interface SidebarProps {
  collapsed: boolean;
  project: Project;
  /** Other projects, most recent first, for the switcher. */
  recentProjects: Project[];
  activeView: ProjectView;
  settingsActive: boolean;
  tabStatus: Partial<Record<ProjectView, TabStatus>>;
  model: SidebarModel | null;
  /** The desktop app can choose a new folder; the browser can't. */
  canLocateFolder: boolean;
  onLocateFolder: () => void;
  onNewProject: () => void;
  onShowAllProjects: () => void;
  onSelectProject: (projectId: string) => void;
  onOpenSettings: () => void;
  onChooseModel: () => void;
  onSelectView: (view: ProjectView) => void;
  onToggleCollapsed: () => void;
}

export const SIDEBAR_TOGGLE_KEYS = [MOD_KEY, "\\"];
const NEW_PROJECT_KEYS = [MOD_KEY, "N"];
const SETTINGS_KEYS = [MOD_KEY, ","];

export function Sidebar({
  collapsed,
  project,
  recentProjects,
  activeView,
  settingsActive,
  tabStatus,
  model,
  canLocateFolder,
  onLocateFolder,
  onNewProject,
  onShowAllProjects,
  onSelectProject,
  onOpenSettings,
  onChooseModel,
  onSelectView,
  onToggleCollapsed,
}: SidebarProps) {
  const viewRefs = useRef<Array<HTMLButtonElement | null>>([]);
  const [switcherAnchor, setSwitcherAnchor] = useState<HTMLElement | null>(null);
  const [helpAnchor, setHelpAnchor] = useState<HTMLElement | null>(null);
  const iconSize = collapsed ? 18 : 16;
  const path = project.path ? displayPath(project.path) : null;

  const viewNav = (
    <nav className="project-view-nav-wrap" aria-label={T.projectNav}>
      <div
        className={`project-view-nav ${collapsed ? "rail" : ""}`}
        role="tablist"
        aria-label={T.views}
        aria-orientation="vertical"
      >
        {PROJECT_VIEWS.map((view, index) => {
          const isActive = activeView === view.id;
          const status = tabStatus[view.id];
          const name = status ? `${view.label}, ${status.label}` : view.label;
          return (
            <Tooltip
              key={view.id}
              description={view.description}
              content={(
                <>
                  {collapsed && <strong>{name}</strong>}
                  <span>{view.description}</span>
                  <Shortcut keys={[MOD_KEY, String(index + 1)]} />
                </>
              )}
            >
              <button
                ref={(element) => { viewRefs.current[index] = element; }}
                id={`project-${view.id}-tab`}
                className={isActive ? "active" : ""}
                type="button"
                role="tab"
                aria-label={collapsed || status ? name : undefined}
                tabIndex={isActive ? 0 : -1}
                aria-controls={`project-${view.id}-panel`}
                aria-selected={isActive}
                onClick={() => onSelectView(view.id)}
                onKeyDown={(event) => {
                  // Arrows only move focus; Enter or Space opens the tab, so passing
                  // over Chat or Documents doesn't load them on the way.
                  if (!["ArrowUp", "ArrowDown", "Home", "End"].includes(event.key)) {
                    return;
                  }
                  event.preventDefault();
                  const count = PROJECT_VIEWS.length;
                  const nextIndex = event.key === "Home"
                    ? 0
                    : event.key === "End"
                      ? count - 1
                      : event.key === "ArrowUp"
                        ? (index - 1 + count) % count
                        : (index + 1) % count;
                  viewRefs.current[nextIndex]?.focus();
                }}
              >
                <span className="project-view-icon">
                  {VIEW_ICONS[view.id](iconSize)}
                  {collapsed && status && <span className={`tab-status-dot tab-status--${status.tone}`} aria-hidden="true" />}
                </span>
                {!collapsed && <span className="project-view-label">{view.label}</span>}
                {!collapsed && status && (
                  <span className={`tab-status tab-status--${status.tone}`} aria-hidden="true">
                    {status.tone === "unsaved"
                      ? <span className="tab-status-unsaved" />
                      : <StatusGlyph tone={status.tone} />}
                    {status.count !== undefined && <span>{status.count}</span>}
                  </span>
                )}
              </button>
            </Tooltip>
          );
        })}
      </div>
    </nav>
  );

  const switcherOpen = switcherAnchor !== null;
  const ModelIcon = model?.noTools ? WarningIcon : model?.local === false ? CloudIcon : LocalIcon;
  const modelWhere = model ? (model.noTools ? T.noTools : model.local ? T.local : T.cloud) : T.chooseModel;

  return (
    <aside className={`sidebar ${collapsed ? "collapsed" : ""}`} aria-label={T.sidebar}>
      <div className="sidebar-logo-row" onMouseDown={handleWindowDragMouseDown}>
        <Tooltip content={T.allProjects}>
          <button className="sidebar-brand" type="button" onClick={onShowAllProjects} aria-label={T.brand}>
            <QuillMark />
            {!collapsed && <span className="brand-name">Cowriter</span>}
          </button>
        </Tooltip>
      </div>

      <div className="sidebar-project">
        <Tooltip
          disabled={switcherOpen}
          content={collapsed ? (
            <>
              <strong>{project.title}</strong>
              {project.pathMissing ? <span className="tooltip-warning">{T.folderMissing}</span> : path && <span>{path}</span>}
            </>
          ) : T.switchProject}
        >
          <button
            className={`project-switcher ${project.pathMissing ? "folder-missing" : ""}`}
            type="button"
            aria-haspopup="menu"
            aria-expanded={switcherOpen}
            aria-label={collapsed ? `${T.switchProject}: ${project.title}` : undefined}
            onClick={(event) => setSwitcherAnchor(switcherOpen ? null : event.currentTarget)}
          >
            {collapsed ? (
              <span className="project-view-icon">
                <ProjectsIcon size={18} />
                {project.pathMissing && <span className="tab-status-dot tab-status--warning" aria-hidden="true" />}
              </span>
            ) : (
              <>
                <span className="project-switcher-text">
                  <span className="project-switcher-title">{project.title}</span>
                  {project.pathMissing ? (
                    <span className="project-switcher-meta project-switcher-warning">
                      <StatusGlyph tone="warning" />
                      {T.folderMissing}
                    </span>
                  ) : path && (
                    <span className="project-switcher-meta project-switcher-path" title={path}>
                      <bdi>{path}</bdi>
                    </span>
                  )}
                </span>
                <ChevronUpDownIcon size={14} />
              </>
            )}
          </button>
        </Tooltip>
      </div>

      <div className="sidebar-region">{viewNav}</div>

      <div className="sidebar-foot">
        <Tooltip
          content={(
            <>
              {collapsed && <strong>{model ? model.name : T.noModel}</strong>}
              <span>{model ? `${model.id} · ${modelWhere}` : T.chooseModel}</span>
            </>
          )}
        >
          <button
            className={`sidebar-model ${model ? "" : "empty"} ${model?.noTools ? "no-tools" : ""}`}
            type="button"
            onClick={onChooseModel}
            aria-label={`${T.model}: ${model ? `${model.name}, ${modelWhere}` : T.noModel}`}
          >
            <ModelIcon size={iconSize} />
            {!collapsed && (
              <span className="sidebar-model-text">
                <span className="sidebar-model-name">{model ? model.name : T.noModel}</span>
                <span className="sidebar-model-where">{modelWhere}</span>
              </span>
            )}
          </button>
        </Tooltip>
        <div className="sidebar-foot-row">
          <Tooltip content={<><span>{T.settings}</span><Shortcut keys={SETTINGS_KEYS} /></>}>
            <button
              className={`settings-trigger ${settingsActive ? "active" : ""}`}
              type="button"
              aria-haspopup="dialog"
              aria-expanded={settingsActive}
              aria-label={collapsed ? T.settings : undefined}
              aria-keyshortcuts={MOD_KEY === "Ctrl" ? "Control+," : "Meta+,"}
              onClick={onOpenSettings}
            >
              <SettingsIcon size={iconSize} />
              {!collapsed && <span>{T.settings}</span>}
            </button>
          </Tooltip>
          <Tooltip content={T.help} disabled={helpAnchor !== null}>
            <button
              className="sidebar-icon-button"
              type="button"
              aria-label={T.help}
              aria-haspopup="dialog"
              aria-expanded={helpAnchor !== null}
              onClick={(event) => setHelpAnchor(helpAnchor ? null : event.currentTarget)}
            >
              <HelpIcon size={iconSize} />
            </button>
          </Tooltip>
          <Tooltip content={<><span>{collapsed ? T.expand : T.collapse}</span><Shortcut keys={SIDEBAR_TOGGLE_KEYS} /></>}>
            <button
              className="sidebar-icon-button sidebar-toggle"
              type="button"
              onClick={onToggleCollapsed}
              aria-label={collapsed ? T.expand : T.collapse}
              aria-keyshortcuts="Control+Backslash"
            >
              <PanelIcon size={iconSize} />
            </button>
          </Tooltip>
        </div>
      </div>

      {switcherAnchor && (
        <Popover
          anchor={switcherAnchor}
          placement={collapsed ? "right-top" : "below"}
          role="menu"
          label={T.switchProject}
          className="project-switcher-menu"
          onClose={() => setSwitcherAnchor(null)}
        >
          {project.pathMissing && (
            <div className="switcher-folder-missing">
              <p>
                <StatusGlyph tone="warning" />
                <span>{T.folderMissing}</span>
              </p>
              {path && <p className="switcher-folder-path"><bdi>{path}</bdi></p>}
              {canLocateFolder ? (
                <button type="button" role="menuitem" onClick={() => { setSwitcherAnchor(null); onLocateFolder(); }}>
                  <FolderIcon size={15} />
                  {T.locateFolder}
                </button>
              ) : (
                <p className="switcher-hint">{T.locateFolderDesktopOnly}</p>
              )}
            </div>
          )}
          <p className="switcher-heading" aria-hidden="true">{T.recentProjects}</p>
          {recentProjects.length === 0 && <p className="switcher-hint">{T.noOtherProjects}</p>}
          {recentProjects.map((recent) => (
            <button
              key={recent.id}
              type="button"
              role="menuitem"
              className="switcher-project"
              onClick={() => { setSwitcherAnchor(null); onSelectProject(recent.id); }}
            >
              <span>{recent.title}</span>
            </button>
          ))}
          <div className="switcher-divider" role="separator" />
          <button type="button" role="menuitem" onClick={() => { setSwitcherAnchor(null); onShowAllProjects(); }}>
            <ProjectsIcon size={15} />
            {T.allProjects}
          </button>
          <button type="button" role="menuitem" onClick={() => { setSwitcherAnchor(null); onNewProject(); }}>
            <FolderPlusIcon size={15} />
            {T.newProject}
          </button>
        </Popover>
      )}

      {helpAnchor && (
        <Popover
          anchor={helpAnchor}
          placement="right-bottom"
          role="dialog"
          label={T.help}
          className="sidebar-help"
          onClose={() => setHelpAnchor(null)}
        >
          <h2>{T.tabsHeading}</h2>
          <dl className="sidebar-help-views">
            {PROJECT_VIEWS.map((view, index) => (
              <div key={view.id}>
                <dt>{VIEW_ICONS[view.id](15)}{view.label}</dt>
                <dd>{view.description}</dd>
                <dd className="sidebar-help-keys"><Shortcut keys={[MOD_KEY, String(index + 1)]} /></dd>
              </div>
            ))}
          </dl>
          <h2>{T.shortcuts}</h2>
          <dl className="sidebar-help-shortcuts">
            <div>
              <dt>{T.shortcutToggle}</dt>
              <dd><Shortcut keys={SIDEBAR_TOGGLE_KEYS} /></dd>
            </div>
            <div>
              <dt>{T.shortcutTab}</dt>
              <dd><Shortcut keys={[MOD_KEY, "1–5"]} /></dd>
            </div>
            <div>
              <dt>{T.shortcutNewProject}</dt>
              <dd><Shortcut keys={NEW_PROJECT_KEYS} /></dd>
            </div>
            <div>
              <dt>{T.shortcutSettings}</dt>
              <dd><Shortcut keys={SETTINGS_KEYS} /></dd>
            </div>
          </dl>
          <button type="button" className="sidebar-help-close" onClick={() => { setHelpAnchor(null); helpAnchor.focus(); }}>
            {T.close}
          </button>
        </Popover>
      )}
    </aside>
  );
}
