import { ChatIcon, DataIcon } from "../ui/Icons";

export type SettingsSection = "model-providers" | "chat-model";

interface SettingsSidebarProps {
  selectedSection: SettingsSection;
  onSelectSection: (section: SettingsSection) => void;
}

const SECTIONS: { id: SettingsSection; label: string; Icon: typeof DataIcon }[] = [
  { id: "model-providers", label: "Model Providers", Icon: DataIcon },
  { id: "chat-model", label: "Chat Model", Icon: ChatIcon },
];

export function SettingsSidebar({ selectedSection, onSelectSection }: SettingsSidebarProps) {
  return (
    <nav className="settings-sidebar" aria-label="Settings sections">
      <h1 id="settings-title">Settings</h1>
      {SECTIONS.map(({ id, label, Icon }) => (
        <button
          key={id}
          className={selectedSection === id ? "active" : ""}
          type="button"
          aria-current={selectedSection === id ? "page" : undefined}
          onClick={() => onSelectSection(id)}
        >
          <Icon className="settings-nav-icon" />
          <span>{label}</span>
        </button>
      ))}
    </nav>
  );
}
