import type { SVGProps } from "react";

type IconProps = SVGProps<SVGSVGElement> & { size?: number };

function Icon({ size = 16, children, ...props }: IconProps) {
  return (
    <svg viewBox="0 0 16 16" width={size} height={size} fill="none" aria-hidden="true" {...props}>
      {children}
    </svg>
  );
}

export function PanelIcon(props: IconProps) {
  return <Icon {...props}><rect x="1.5" y="2" width="13" height="12" rx="2" stroke="currentColor" /><path d="M5.5 2v12" stroke="currentColor" /></Icon>;
}


export function PlusIcon(props: IconProps) {
  return <Icon {...props}><path d="M8 3v10M3 8h10" stroke="currentColor" strokeLinecap="round" /></Icon>;
}

export function SearchIcon(props: IconProps) {
  return <Icon {...props}><circle cx="7" cy="7" r="4.5" stroke="currentColor" /><path d="m10.5 10.5 3 3" stroke="currentColor" strokeLinecap="round" /></Icon>;
}

export function SettingsIcon(props: IconProps) {
  return <Icon {...props}><circle cx="8" cy="8" r="2" stroke="currentColor" /><path d="M6.12 3.47 L6.80 1.82 L9.20 1.82 L9.88 3.47 L9.88 3.47 L11.52 2.78 L13.22 4.48 L12.53 6.12 L12.53 6.12 L14.18 6.80 L14.18 9.20 L12.53 9.88 L12.53 9.88 L13.22 11.52 L11.52 13.22 L9.88 12.53 L9.88 12.53 L9.20 14.18 L6.80 14.18 L6.12 12.53 L6.12 12.53 L4.48 13.22 L2.78 11.52 L3.47 9.88 L3.47 9.88 L1.82 9.20 L1.82 6.80 L3.47 6.12 L3.47 6.12 L2.78 4.48 L4.48 2.78 L6.12 3.47Z" stroke="currentColor" strokeLinejoin="round" /></Icon>;
}

export function DataIcon(props: IconProps) {
  return <Icon {...props}><ellipse cx="8" cy="3.5" rx="5.5" ry="2" stroke="currentColor" /><path d="M2.5 3.5v4c0 1.1 2.46 2 5.5 2s5.5-.9 5.5-2v-4M2.5 7.5v4c0 1.1 2.46 2 5.5 2s5.5-.9 5.5-2v-4" stroke="currentColor" /></Icon>;
}

export function ToolIcon(props: IconProps) {
  return <Icon {...props}><path d="M9.7 2.1a3.2 3.2 0 0 0-3.9 4.1L2.2 9.8a1.6 1.6 0 0 0 0 2.3l1.7 1.7a1.6 1.6 0 0 0 2.3 0l3.6-3.6a3.2 3.2 0 0 0 4.1-3.9l-2 2-2.2-.5-.5-2.2 2-2a3.2 3.2 0 0 0-1.5-1.5Z" stroke="currentColor" strokeLinecap="round" strokeLinejoin="round" /></Icon>;
}

export function ChevronDownIcon(props: IconProps) {
  return <Icon {...props}><path d="m4 6 4 4 4-4" stroke="currentColor" strokeWidth="1.4" strokeLinecap="round" strokeLinejoin="round" /></Icon>;
}

export function ChevronRightIcon(props: IconProps) {
  return <Icon {...props}><path d="m6 4 4 4-4 4" stroke="currentColor" strokeWidth="1.4" strokeLinecap="round" strokeLinejoin="round" /></Icon>;
}

export function CheckIcon(props: IconProps) {
  return <Icon {...props}><path d="m3 8.5 3 3 7-7" stroke="currentColor" strokeWidth="1.5" strokeLinecap="round" strokeLinejoin="round" /></Icon>;
}

export function CopyIcon(props: IconProps) {
  return <Icon {...props}><rect x="5" y="5" width="8" height="8" rx="1.5" stroke="currentColor" /><path d="M10.5 5V3.5A1.5 1.5 0 0 0 9 2H3.5A1.5 1.5 0 0 0 2 3.5V9A1.5 1.5 0 0 0 3.5 10.5H5" stroke="currentColor" /></Icon>;
}

export function CloseIcon(props: IconProps) {
  return <Icon {...props}><path d="m4 4 8 8M12 4l-8 8" stroke="currentColor" strokeWidth="1.4" strokeLinecap="round" /></Icon>;
}

export function RefreshIcon(props: IconProps) {
  return <Icon {...props}><path d="M13 5.5A5.5 5.5 0 1 0 13.2 10" stroke="currentColor" strokeLinecap="round" /><path d="M10.5 5.5H13V3" stroke="currentColor" strokeLinecap="round" strokeLinejoin="round" /></Icon>;
}

export function BackIcon(props: IconProps) {
  return <Icon {...props}><path d="m7 3-5 5 5 5M2.5 8H14" stroke="currentColor" strokeWidth="1.4" strokeLinecap="round" strokeLinejoin="round" /></Icon>;
}

export function FolderIcon(props: IconProps) {
  return <Icon {...props}><path d="M1.5 4.5A1.5 1.5 0 0 1 3 3h3l1.5 1.5H13A1.5 1.5 0 0 1 14.5 6v6A1.5 1.5 0 0 1 13 13.5H3A1.5 1.5 0 0 1 1.5 12V4.5Z" stroke="currentColor" strokeLinejoin="round" /></Icon>;
}

export function FileIcon(props: IconProps) {
  return <Icon {...props}><path d="M4 1.5h5l3 3V14H4V1.5Z" stroke="currentColor" strokeLinejoin="round" /><path d="M9 1.5v3h3" stroke="currentColor" strokeLinejoin="round" /></Icon>;
}

export function SendIcon(props: IconProps) {
  return <Icon {...props}><path d="M8 14V2M3.5 6.5 8 2l4.5 4.5" stroke="currentColor" strokeWidth="1.7" strokeLinecap="round" strokeLinejoin="round" /></Icon>;
}

export function PenIcon(props: IconProps) {
  return <Icon {...props}><path d="M10.5 2.5 13.5 5.5 5.5 13.5H2.5v-3l8-8Z" stroke="currentColor" strokeLinejoin="round" /><path d="m9 4 3 3" stroke="currentColor" /></Icon>;
}



export function ChatIcon(props: IconProps) {
  return <Icon {...props}><path d="M3 2.5h10A1.5 1.5 0 0 1 14.5 4v6a1.5 1.5 0 0 1-1.5 1.5H7.5L4 14v-2.5H3A1.5 1.5 0 0 1 1.5 10V4A1.5 1.5 0 0 1 3 2.5Z" stroke="currentColor" strokeLinejoin="round" /></Icon>;
}

export function StatsIcon(props: IconProps) {
  return <Icon {...props}><path d="M2.5 13.5h11" stroke="currentColor" strokeLinecap="round" /><path d="M4.5 11V8M8 11V4M11.5 11V6.5" stroke="currentColor" strokeLinecap="round" /></Icon>;
}

export function FolderPlusIcon(props: IconProps) {
  return <Icon {...props}><path d="M1.5 4.5A1.5 1.5 0 0 1 3 3h3l1.5 1.5H13A1.5 1.5 0 0 1 14.5 6v6A1.5 1.5 0 0 1 13 13.5H3A1.5 1.5 0 0 1 1.5 12V4.5Z" stroke="currentColor" strokeLinejoin="round" /><path d="M8 7v4M6 9h4" stroke="currentColor" strokeLinecap="round" /></Icon>;
}

/** A clipboard with lines: the project's brief for the chat and proofreader. */
export function BriefIcon(props: IconProps) {
  return <Icon {...props}><path d="M5.5 2.5H4A1.5 1.5 0 0 0 2.5 4v8.5A1.5 1.5 0 0 0 4 14h8a1.5 1.5 0 0 0 1.5-1.5V4A1.5 1.5 0 0 0 12 2.5h-1.5" stroke="currentColor" strokeLinejoin="round" /><rect x="5.5" y="1.5" width="5" height="2.5" rx="0.75" stroke="currentColor" /><path d="M5.5 7h5M5.5 9.5h5M5.5 12h3" stroke="currentColor" strokeLinecap="round" /></Icon>;
}

/** A spiral notebook: what the assistant has noted about the project. */
export function NotebookIcon(props: IconProps) {
  return <Icon {...props}><rect x="3.5" y="1.5" width="10" height="13" rx="1.5" stroke="currentColor" /><path d="M2 4.5h3M2 8h3M2 11.5h3" stroke="currentColor" strokeLinecap="round" /><path d="M7.5 5h3.5M7.5 7.5h3.5" stroke="currentColor" strokeLinecap="round" /></Icon>;
}

/** Stacked sheets: the project switcher in the collapsed sidebar. */
export function ProjectsIcon(props: IconProps) {
  return <Icon {...props}><rect x="2" y="4.5" width="10" height="9.5" rx="1.5" stroke="currentColor" /><path d="M4.5 2h8A1.5 1.5 0 0 1 14 3.5V11" stroke="currentColor" strokeLinecap="round" /></Icon>;
}

export function ChevronUpDownIcon(props: IconProps) {
  return <Icon {...props}><path d="m5 6 3-3 3 3M5 10l3 3 3-3" stroke="currentColor" strokeLinecap="round" strokeLinejoin="round" /></Icon>;
}

export function HelpIcon(props: IconProps) {
  return <Icon {...props}><circle cx="8" cy="8" r="6.5" stroke="currentColor" /><path d="M6.2 6.2a1.9 1.9 0 1 1 2.6 1.75c-.5.22-.8.6-.8 1.15v.4" stroke="currentColor" strokeLinecap="round" /><circle cx="8" cy="11.6" r="0.8" fill="currentColor" /></Icon>;
}

/** A laptop: the chat model runs on this computer. */
export function LocalIcon(props: IconProps) {
  return <Icon {...props}><rect x="3" y="3" width="10" height="7.5" rx="1" stroke="currentColor" /><path d="M1.5 13h13" stroke="currentColor" strokeLinecap="round" /></Icon>;
}

/** A cloud: the chat model is an online service. */
export function CloudIcon(props: IconProps) {
  return <Icon {...props}><path d="M4.5 12.5a3 3 0 0 1-.4-5.97A4 4 0 0 1 11.8 6 2.75 2.75 0 0 1 11.75 12.5H4.5Z" stroke="currentColor" strokeLinejoin="round" /></Icon>;
}

export function WarningIcon(props: IconProps) {
  return <Icon {...props}><path d="M8 2 14.5 13.5h-13L8 2Z" stroke="currentColor" strokeLinejoin="round" /><path d="M8 6.5v3" stroke="currentColor" strokeLinecap="round" /><circle cx="8" cy="11.6" r=".7" fill="currentColor" /></Icon>;
}
