import type { RefObject } from "react";
import { DataIcon } from "../ui/Icons";

/** Settings sections. Add one here, and render its page in SettingsModal. */
export type SettingsSection = "ai-model";

interface SettingsSidebarProps {
  selectedSection: SettingsSection;
  onSelectSection: (section: SettingsSection) => void;
  /** Gets the selected section's button, where focus starts when Settings opens. */
  activeButtonRef: RefObject<HTMLButtonElement | null>;
}

const SECTIONS: { id: SettingsSection; label: string; Icon: typeof DataIcon }[] = [
  { id: "ai-model", label: "AI model", Icon: DataIcon },
];

export function SettingsSidebar({ selectedSection, onSelectSection, activeButtonRef }: SettingsSidebarProps) {
  return (
    <nav className="settings-sidebar" aria-labelledby="settings-title">
      <h1 id="settings-title">Settings</h1>
      <ul>
        {SECTIONS.map(({ id, label, Icon }) => (
          <li key={id}>
            <button
              ref={selectedSection === id ? activeButtonRef : undefined}
              className={selectedSection === id ? "active" : ""}
              type="button"
              aria-current={selectedSection === id ? "page" : undefined}
              onClick={() => onSelectSection(id)}
            >
              <Icon size={16} />
              <span>{label}</span>
            </button>
          </li>
        ))}
      </ul>
    </nav>
  );
}
