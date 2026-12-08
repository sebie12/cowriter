/**
 * Every string the sidebar shows or announces, in one place, so a translation
 * only has to replace this object. Keep entries short: the sidebar is 220px wide
 * at its narrowest.
 */
export const SIDEBAR_TEXT = {
  sidebar: "Sidebar",
  projectNav: "Project",
  views: "Project views",
  brand: "Cowriter, all projects",
  allProjects: "All projects",
  newProject: "New project",
  switchProject: "Switch project",
  recentProjects: "Recent projects",
  noOtherProjects: "No other projects yet",
  folderMissing: "Folder not found",
  locateFolder: "Locate folder…",
  locateFolderDesktopOnly: "Open the desktop app to choose its new location.",
  collapse: "Collapse sidebar",
  expand: "Expand sidebar",
  settings: "Settings",
  help: "Help & shortcuts",
  close: "Close",
  shortcuts: "Shortcuts",
  tabsHeading: "Tabs",
  shortcutToggle: "Show or hide the sidebar",
  shortcutTab: "Go to a tab",
  model: "Chat model",
  noModel: "No chat model chosen",
  chooseModel: "Choose a chat model",
  local: "On this computer",
  cloud: "Online service",
  noTools: "Can't use tools: choose another",
  reading: (count: number) => `${count} reading`,
  failed: (count: number) => (count === 1 ? "1 couldn't be read" : `${count} couldn't be read`),
  replying: "replying",
  unsaved: "unsaved changes",
} as const;
