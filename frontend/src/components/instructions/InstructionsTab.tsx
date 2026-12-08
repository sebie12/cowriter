import { useEffect, useRef, useState, type FormEvent } from "react";
import type { CowriterApi } from "../../services/backend/types";
import type { Project, ProjectContextValue, PromptSection } from "../../types";
import { DEFAULT_PROJECT_CONTEXT, ProjectContextFields } from "../projects/ProjectContextFields";
import { MAX_ADDITIONAL_INSTRUCTIONS_LENGTH, MAX_SECTION_LENGTH, MAX_TITLE_LENGTH } from "../projects/projectLimits";
import { CharacterCount, isOverLimit } from "../ui/CharacterCount";
import { ConfirmDialog } from "../ui/ConfirmDialog";
import { Popover } from "../ui/Popover";
import { AutoTextarea } from "../ui/AutoTextarea";
import { ChevronDownIcon, ChevronRightIcon, CopyIcon, WarningIcon } from "../ui/Icons";
import { clearDraft, updateDraft, useInstructionsDraft } from "./instructionDrafts";
import { SECTION_SUMMARIES } from "./sectionSummaries";
import { droppedTools, toolPhrase } from "./toolPhrases";

function sameSettings(first: ProjectContextValue, second: ProjectContextValue) {
  return first.tone === second.tone
    && first.writingStyle === second.writingStyle
    && first.academicLevel === second.academicLevel
    && first.language === second.language
    && first.essayType === second.essayType
    && (first.additionalInstructions ?? "").trim() === (second.additionalInstructions ?? "").trim();
}

interface InstructionsTabProps {
  api: CowriterApi;
  project: Project;
  isActive: boolean;
  /** Whether the chat gets the "Source documents" section (the project has documents). */
  hasDocuments: boolean;
  /** Whether it also gets "Searching sources by meaning" (an embedding model is set). */
  hasSemanticSearch: boolean;
  onProjectUpdated: (project: Project) => void;
  /** Projects whose writing settings and chat instructions can be copied into this one. */
  otherProjects: Project[];
}

/** Why a section that only applies sometimes is, or isn't, in this project's prompt. */
function sectionUse(key: string, hasDocuments: boolean, hasSemanticSearch: boolean) {
  if (key === "sources") {
    return hasDocuments
      ? { active: true, label: "In use" }
      : { active: false, label: "Not in use: no documents yet" };
  }
  if (key === "semantic_search") {
    if (!hasDocuments) {
      return { active: false, label: "Not in use: no documents yet" };
    }
    return hasSemanticSearch
      ? { active: true, label: "In use" }
      : { active: false, label: "Not in use: no search-by-meaning model set" };
  }
  return null;
}

/**
 * Edits the project's title and writing context, plus (behind "Advanced settings") the chat
 * model's system prompt sections. Unsaved edits live in a store outside the tab, so they
 * survive switching tabs or projects, and sit on top of the project, so changes made
 * elsewhere (e.g. the chat renaming the project) show up in fields the user hasn't touched.
 */
export function InstructionsTab({
  api,
  project,
  isActive,
  hasDocuments,
  hasSemanticSearch,
  onProjectUpdated,
  otherProjects,
}: InstructionsTabProps) {
  const draft = useInstructionsDraft(project.id);
  const [isAdvancedOpen, setIsAdvancedOpen] = useState(false);
  // Sections whose raw text is shown for editing; the rest show a plain summary.
  const [rawOpen, setRawOpen] = useState<Set<string>>(() => new Set());
  const [sections, setSections] = useState<PromptSection[] | null>(null);
  const [sectionsError, setSectionsError] = useState<string | null>(null);
  const [isSaving, setIsSaving] = useState(false);
  const [error, setError] = useState<string | null>(null);
  // Problems with the title, shown under it rather than in the footer.
  const [titleError, setTitleError] = useState<string | null>(null);
  // What the last save changed, so "Saved" can say where it applies. Cleared by the next edit.
  const [saved, setSaved] = useState<"chat" | "both" | null>(null);
  const [sectionsAttempt, setSectionsAttempt] = useState(0);
  // Sections whose edits drop tool instructions, waiting for "Save anyway".
  const [toolWarning, setToolWarning] = useState<Array<{ label: string; tools: string[] }> | null>(null);
  const titleRef = useRef<HTMLInputElement | null>(null);
  const [copyAnchor, setCopyAnchor] = useState<HTMLElement | null>(null);
  // The project the unsaved edits were copied from, until they are saved or discarded.
  const [copiedFrom, setCopiedFrom] = useState<string | null>(null);
  const [copyError, setCopyError] = useState<string | null>(null);
  const [confirmRestore, setConfirmRestore] = useState(false);

  // Prompt sections are needed once the advanced settings are opened, or to check
  // unsaved section edits kept from an earlier visit.
  const hasSectionEdits = Object.keys(draft.sections).length > 0;
  useEffect(() => {
    if (!isActive || !(isAdvancedOpen || hasSectionEdits) || sections !== null || sectionsError !== null) {
      return;
    }
    const controller = new AbortController();
    api.listPromptSections(controller.signal)
      .then((loaded) => {
        setSections(loaded);
        setSectionsError(null);
      })
      .catch((loadError) => {
        if (loadError instanceof Error && loadError.name === "AbortError") {
          return;
        }
        setSectionsError(loadError instanceof Error ? loadError.message : "Could not load the prompt.");
      });
    return () => controller.abort();
  }, [api, isActive, isAdvancedOpen, hasSectionEdits, sections, sectionsError, sectionsAttempt]);

  useEffect(() => {
    setError(null);
    setTitleError(null);
    setSaved(null);
    setToolWarning(null);
    setRawOpen(new Set());
    setCopiedFrom(null);
    setCopyError(null);
  }, [project.id]);

  const savedSettings = project.settings ?? DEFAULT_PROJECT_CONTEXT;
  const title = draft.title ?? project.title;
  const settings = draft.settings ?? savedSettings;
  const savedSectionText = (section: PromptSection) => project.promptOverrides[section.key] ?? section.defaultText;
  const sectionText = (section: PromptSection) => draft.sections[section.key] ?? savedSectionText(section);
  const isCustom = (section: PromptSection) => sectionText(section).trim() !== section.defaultText.trim();
  const isSavedCustom = (section: PromptSection) => project.promptOverrides[section.key] !== undefined;
  const customCount = Object.keys(project.promptOverrides).length;

  const titleChanged = draft.title !== null && draft.title.trim() !== project.title;
  const settingsChanged = draft.settings !== null && (
    project.settings === null || !sameSettings(draft.settings, project.settings)
  );
  const changedSections = (sections ?? []).filter((section) => (
    draft.sections[section.key] !== undefined
    && draft.sections[section.key].trim() !== savedSectionText(section).trim()
  ));
  const sectionsChanged = changedSections.length > 0;
  const isDirty = titleChanged || settingsChanged || sectionsChanged;

  // Any new edit replaces the last "Saved".
  useEffect(() => {
    if (isDirty) {
      setSaved(null);
    }
  }, [isDirty]);

  // Tell the store, so closing the window can warn about these edits.
  useEffect(() => {
    if (draft.dirty !== isDirty) {
      updateDraft(project.id, (current) => ({ ...current, dirty: isDirty }));
    }
  }, [draft.dirty, isDirty, project.id]);

  const tooLong = [
    isOverLimit(title, MAX_TITLE_LENGTH) && "the title",
    isOverLimit(settings.additionalInstructions ?? "", MAX_ADDITIONAL_INSTRUCTIONS_LENGTH) && "the additional instructions",
    ...(sections ?? [])
      .filter((section) => isOverLimit(sectionText(section), MAX_SECTION_LENGTH))
      .map((section) => `“${section.label}”`),
  ].filter((name): name is string => Boolean(name));
  const canSave = isDirty && !isSaving && tooLong.length === 0;

  // Copying and restoring only change the unsaved edits: Discard takes them back.
  const copyFrom = async (source: Project) => {
    setCopyAnchor(null);
    setCopyError(null);
    let known = sections;
    if (known === null) {
      try {
        known = await api.listPromptSections();
        setSections(known);
      } catch (loadError) {
        setCopyError(`Couldn't copy from “${source.title}”. ${loadError instanceof Error ? loadError.message : ""}`.trim());
        return;
      }
    }
    const copiedSections = Object.fromEntries(
      known.map((section) => [section.key, source.promptOverrides[section.key] ?? section.defaultText]),
    );
    updateDraft(project.id, (current) => ({
      ...current,
      settings: source.settings ?? DEFAULT_PROJECT_CONTEXT,
      sections: copiedSections,
    }));
    setCopiedFrom(source.title.length > 48 ? `${source.title.slice(0, 46).trimEnd()}…` : source.title);
    setSaved(null);
  };

  const customSections = (sections ?? []).filter(isCustom);
  const restoreDefaults = () => {
    setConfirmRestore(false);
    updateDraft(project.id, (current) => ({
      ...current,
      sections: {
        ...current.sections,
        ...Object.fromEntries(customSections.map((section) => [section.key, section.defaultText])),
      },
    }));
  };

  const discard = () => {
    clearDraft(project.id);
    setCopiedFrom(null);
    setCopyError(null);
    setError(null);
    setTitleError(null);
    setToolWarning(null);
  };

  const save = async () => {
    setToolWarning(null);
    setIsSaving(true);
    setError(null);
    try {
      const updated = await api.updateProject(project.id, {
        ...(titleChanged ? { title: title.trim() } : {}),
        ...(settingsChanged ? { settings } : {}),
        // Blank or default text clears a section on the backend.
        ...(sectionsChanged ? { promptOverrides: { ...project.promptOverrides, ...draft.sections } } : {}),
      });
      onProjectUpdated(updated);
      clearDraft(project.id);
      setCopiedFrom(null);
      setSaved(titleChanged || settingsChanged ? "both" : "chat");
    } catch (saveError) {
      const message = saveError instanceof Error ? saveError.message : "Could not save the changes.";
      // The backend's duplicate-name error belongs to the title.
      if (titleChanged && /\bname\b/i.test(message)) {
        setTitleError("Another project already has this title. Choose a different one.");
        titleRef.current?.focus();
      } else {
        setError(message);
      }
    } finally {
      setIsSaving(false);
    }
  };

  const requestSave = () => {
    if (!canSave) {
      return;
    }
    if (!title.trim()) {
      setTitleError("Enter a title. It can't be empty.");
      titleRef.current?.focus();
      return;
    }
    // Blank text means "use the default", which keeps every tool.
    const dropped = changedSections
      .filter((section) => sectionText(section).trim() !== "")
      .map((section) => ({ label: section.label, tools: droppedTools(section.tools, sectionText(section)) }))
      .filter((section) => section.tools.length > 0);
    if (dropped.length > 0) {
      setToolWarning(dropped);
      return;
    }
    void save();
  };

  const handleSubmit = (event: FormEvent) => {
    event.preventDefault();
    requestSave();
  };

  // Ctrl/Cmd+S saves while the tab is open.
  const requestSaveRef = useRef(requestSave);
  requestSaveRef.current = requestSave;
  useEffect(() => {
    if (!isActive) {
      return;
    }
    const onKeyDown = (event: KeyboardEvent) => {
      if ((event.ctrlKey || event.metaKey) && !event.altKey && event.key.toLowerCase() === "s") {
        event.preventDefault();
        requestSaveRef.current();
      }
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [isActive]);

  const titleCountId = `instructions-title-count-${project.id}`;

  return (
    <div
      id="project-instructions-panel"
      className="workspace-body instructions-body"
      role="tabpanel"
      aria-labelledby="project-instructions-tab"
      hidden={!isActive}
    >
      <form className="instructions-form" onSubmit={handleSubmit}>
        <div className="instructions-content">
          {otherProjects.length > 0 && (
            <div className="instructions-toolbar">
              <button
                type="button"
                className="provider-secondary-button instructions-copy-button"
                aria-haspopup="menu"
                aria-expanded={copyAnchor !== null}
                disabled={isSaving}
                onClick={(event) => {
                  const button = event.currentTarget;
                  setCopyAnchor((open) => (open ? null : button));
                }}
              >
                <CopyIcon size={15} />
                Copy from another project
              </button>
            </div>
          )}
          <label className="project-name-field">
            <span className="field-label-row">
              Title
              <CharacterCount id={titleCountId} length={title.length} max={MAX_TITLE_LENGTH} />
            </span>
            <input
              ref={titleRef}
              value={title}
              disabled={isSaving}
              aria-describedby={[`${titleCountId}-hint`, title.length >= MAX_TITLE_LENGTH * 0.8 ? titleCountId : null].filter(Boolean).join(" ")}
              aria-invalid={isOverLimit(title, MAX_TITLE_LENGTH) || titleError !== null || undefined}
              aria-errormessage={titleError ? `${titleCountId}-error` : undefined}
              // Enter here would save every pending edit on the page, including ones out of view.
              onKeyDown={(event) => {
                if (event.key === "Enter") {
                  event.preventDefault();
                }
              }}
              onChange={(event) => {
                const value = event.target.value;
                setTitleError(null);
                updateDraft(project.id, (current) => ({ ...current, title: value }));
              }}
            />
            {titleError && (
              <span id={`${titleCountId}-error`} className="field-error" role="alert">{titleError}</span>
            )}
            <span id={`${titleCountId}-hint`} className="field-hint">
              Shown in the sidebar, and given to the chat and the proofreader as your essay&apos;s title.
            </span>
          </label>

          <ProjectContextFields
            value={settings}
            disabled={isSaving}
            onChange={(value) => updateDraft(project.id, (current) => ({ ...current, settings: value }))}
            description="How the chat and the proofreader should write for this project."
          />

          <section className="instructions-advanced">
              <h2 className="instructions-advanced-heading">
              <button
                type="button"
                className="instructions-advanced-toggle"
                aria-expanded={isAdvancedOpen}
                aria-controls={isAdvancedOpen ? "instructions-advanced-panel" : undefined}
                onClick={() => setIsAdvancedOpen((open) => !open)}
              >
                {isAdvancedOpen ? <ChevronDownIcon /> : <ChevronRightIcon />}
                <span>Advanced settings</span>
                <span className="instructions-advanced-hint">How the chat works</span>
                {customCount > 0 && (
                  <span className="instructions-custom-badge">
                    {customCount} custom {customCount === 1 ? "section" : "sections"}
                  </span>
                )}
            </button>
            </h2>

            {isAdvancedOpen && (
              <div id="instructions-advanced-panel" className="instructions-advanced-panel">
                <div className="instructions-warning" role="note">
                  <WarningIcon size={18} />
                  <div>
                    <p className="instructions-warning-title">Edit these only if the chat misbehaves</p>
                    <p>
                      These instructions tell the chat how to work, section by section. They
                      change only the chat; the proofreader doesn&apos;t use them. Your
                      title, writing context and memories are always added, whatever you write
                      here. Removing what a section says about a tool can stop the chat from
                      searching your sources or saving memories.
                    </p>
                  </div>
                </div>
                {customSections.length > 0 && (
                  <div className="instructions-restore">
                    <p>
                      {customSections.length === 1
                        ? "1 section uses your own text."
                        : `${customSections.length} sections use your own text.`}
                    </p>
                    <button
                      type="button"
                      className="provider-secondary-button"
                      disabled={isSaving}
                      onClick={() => setConfirmRestore(true)}
                    >
                      Restore all defaults
                    </button>
                  </div>
                )}
                {sectionsError && (
                  <div className="instructions-load-error" role="alert">
                    <p>Couldn&apos;t load the chat&apos;s instructions. {sectionsError}</p>
                    <button
                      type="button"
                      className="provider-secondary-button"
                      onClick={() => {
                        setSectionsError(null);
                        setSectionsAttempt((attempt) => attempt + 1);
                      }}
                    >
                      Try again
                    </button>
                  </div>
                )}
                {sections === null && !sectionsError && (
                  <div className="instructions-skeleton" role="status" aria-label="Loading the chat's instructions">
                    {[0, 1, 2].map((index) => (
                      <div key={index} className="instructions-skeleton-section" aria-hidden="true">
                        <span />
                        <span />
                        <span />
                      </div>
                    ))}
                  </div>
                )}
                {sections?.map((section) => {
                  const text = sectionText(section);
                  const fieldId = `prompt-section-${section.key}`;
                  const countId = `${fieldId}-count`;
                  const usesId = `${fieldId}-uses`;
                  const use = sectionUse(section.key, hasDocuments, hasSemanticSearch);
                  const dropped = text.trim() ? droppedTools(section.tools, text) : [];
                  const hasDraft = draft.sections[section.key] !== undefined;
                  const showRaw = rawOpen.has(section.key) || hasDraft;
                  const summary = SECTION_SUMMARIES[section.key];
                  return (
                    <div key={section.key} className="instructions-section">
                      <div className="instructions-section-header">
                        <h3>{showRaw ? <label htmlFor={fieldId}>{section.label}</label> : section.label}</h3>
                        {use && (
                          <span className={`instructions-use ${use.active ? "active" : "inactive"}`}>{use.label}</span>
                        )}
                        {changedSections.includes(section) ? (
                          <span className="instructions-edited-badge">Edited, not saved</span>
                        ) : isSavedCustom(section) && (
                          <span className="instructions-custom-badge">Custom</span>
                        )}
                        <CharacterCount id={countId} length={text.length} max={MAX_SECTION_LENGTH} />
                        {isCustom(section) && (
                          <button
                            type="button"
                            className="provider-secondary-button"
                            disabled={isSaving}
                            onClick={() => updateDraft(project.id, (current) => ({
                              ...current,
                              sections: { ...current.sections, [section.key]: section.defaultText },
                            }))}
                          >
                            Reset to default
                          </button>
                        )}
                      </div>
                      {showRaw && section.description && (
                        <p className="instructions-section-description">{section.description}</p>
                      )}
                      {!showRaw && (isCustom(section) || !summary ? (
                        <p className="instructions-section-summary custom">
                          {isCustom(section) ? "Uses your own text instead of the default." : null}
                          <span className="instructions-section-excerpt">{text.trim() || "(empty: the default is used)"}</span>
                        </p>
                      ) : (
                        <ul className="instructions-section-summary" aria-label={`What ${section.label.toLowerCase()} makes the chat do`}>
                          {summary.map((line) => <li key={line}>{line}</li>)}
                        </ul>
                      ))}
                      {section.tools.length > 0 && (showRaw || dropped.length > 0) && (
                        <p id={usesId} className={`instructions-section-tools ${dropped.length > 0 ? "dropped" : ""}`}>
                          {dropped.length > 0
                            ? `No longer tells the chat how to ${dropped.map(toolPhrase).join(", ")}.`
                            : `Tells the chat how to ${section.tools.map(toolPhrase).join(", ")}.`}
                        </p>
                      )}
                      {!showRaw ? (
                        <button
                          type="button"
                          className="instructions-raw-toggle"
                          aria-controls={fieldId}
                          aria-expanded={false}
                          onClick={() => {
                            setRawOpen((open) => new Set(open).add(section.key));
                            window.requestAnimationFrame(() => document.getElementById(fieldId)?.focus());
                          }}
                        >
                          Edit raw text
                        </button>
                      ) : (
                      <AutoTextarea
                        id={fieldId}
                        className="instructions-section-input"
                        value={text}
                        disabled={isSaving}
                        aria-describedby={[
                          section.tools.length > 0 && (showRaw || dropped.length > 0) ? usesId : null,
                          text.length >= MAX_SECTION_LENGTH * 0.8 ? countId : null,
                        ].filter(Boolean).join(" ") || undefined}
                        aria-invalid={isOverLimit(text, MAX_SECTION_LENGTH) || undefined}
                        rows={4}
                        onChange={(event) => {
                          const value = event.target.value;
                          updateDraft(project.id, (current) => ({
                            ...current,
                            sections: { ...current.sections, [section.key]: value },
                          }));
                        }}
                      />
                      )}
                      {showRaw && !hasDraft && (
                        <button
                          type="button"
                          className="instructions-raw-toggle"
                          aria-controls={fieldId}
                          aria-expanded
                          onClick={() => setRawOpen((open) => {
                            const next = new Set(open);
                            next.delete(section.key);
                            return next;
                          })}
                        >
                          Hide raw text
                        </button>
                      )}
                    </div>
                  );
                })}
              </div>
            )}
          </section>
        </div>

        <footer className="instructions-footer">
          <div className="instructions-footer-message">
            {error && <p className="research-error" role="alert">{error}</p>}
            {!error && copyError && <p className="research-error" role="alert">{copyError}</p>}
            {!error && tooLong.length > 0 && isDirty && (
              <p className="research-error" role="status">Shorten {tooLong.join(", ")} to save.</p>
            )}
            <span className="instructions-footer-status" role="status">
              {isDirty && !error && tooLong.length === 0 && (
                <span className="instructions-unsaved">
                  <span className="tab-status-unsaved" aria-hidden="true" />
                  {copiedFrom ? `Copied from “${copiedFrom}”. Check it, then save.` : "Unsaved changes"}
                </span>
              )}
              {!isDirty && copiedFrom && !saved && (
                <span className="instructions-saved">“{copiedFrom}” has the same settings and instructions.</span>
              )}
              {!isDirty && saved && (
                <span className="instructions-saved">
                  {saved === "both"
                    ? "Saved. The chat and the proofreader use the changes from your next request."
                    : "Saved. The chat uses the changes from your next message."}
                </span>
              )}
            </span>
          </div>
          <button
            type="button"
            className="provider-secondary-button"
            disabled={!isDirty || isSaving}
            onClick={discard}
          >
            Discard
          </button>
          <button className="provider-primary-button" type="submit" disabled={!canSave}>
            {isSaving ? "Saving…" : "Save changes"}
          </button>
        </footer>
      </form>

      {copyAnchor && (
        <Popover
          anchor={copyAnchor}
          placement="below-end"
          role="menu"
          label="Copy settings from"
          className="instructions-copy-menu"
          onClose={() => setCopyAnchor(null)}
        >
          <p className="switcher-hint">
            Copies its writing settings and chat instructions, not its title. Nothing is saved until you save.
          </p>
          {otherProjects.map((other) => (
            <button
              key={other.id}
              type="button"
              role="menuitem"
              className="switcher-project"
              title={other.title}
              onClick={() => void copyFrom(other)}
            >
              <span>{other.title}</span>
            </button>
          ))}
        </Popover>
      )}

      {confirmRestore && (
        <ConfirmDialog
          title="Restore the default instructions?"
          confirmLabel="Restore defaults"
          cancelLabel="Keep my text"
          onConfirm={restoreDefaults}
          onCancel={() => setConfirmRestore(false)}
        >
          <p>
            {customSections.map((section) => `“${section.label}”`).join(", ")}
            {customSections.length === 1 ? " goes" : " go"} back to Cowriter&apos;s text, including edits you haven&apos;t saved.
          </p>
          <p>Nothing changes for the chat until you save.</p>
        </ConfirmDialog>
      )}

      {toolWarning && (
        <ConfirmDialog
          title="Save without these instructions?"
          confirmLabel="Save anyway"
          cancelLabel="Keep editing"
          onConfirm={() => void save()}
          onCancel={() => setToolWarning(null)}
        >
          <p>Your edits remove what tells the chat how to:</p>
          <ul>
            {toolWarning.flatMap((section) => section.tools.map((tool) => (
              <li key={`${section.label}-${tool}`}>
                {toolPhrase(tool)} <span className="confirm-dialog-detail">({section.label})</span>
              </li>
            )))}
          </ul>
          <p>The chat may stop doing these, for example stop citing your sources. Reset a section to get its instructions back.</p>
        </ConfirmDialog>
      )}
    </div>
  );
}
