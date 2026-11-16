import { useEffect, useState, type FormEvent } from "react";
import type { CowriterApi } from "../../services/backend/types";
import type { Project, ProjectContextValue, PromptSection } from "../../types";
import { DEFAULT_PROJECT_CONTEXT, ProjectContextFields } from "../projects/ProjectContextFields";
import { ChevronDownIcon, ChevronRightIcon } from "../ui/Icons";

// Mirror MAX_TITLE_LENGTH / MAX_PROMPT_SECTION_LENGTH in backend/services/project_settings.py.
const MAX_TITLE_LENGTH = 100;
const MAX_SECTION_LENGTH = 8000;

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
  onProjectUpdated: (project: Project) => void;
}

/**
 * Edits the project's title and writing context, plus (behind "Advanced settings") the chat
 * model's system prompt sections. Unsaved edits sit on top of the project, so changes made
 * elsewhere (e.g. the chat renaming the project) show up in fields the user hasn't touched.
 */
export function InstructionsTab({ api, project, isActive, onProjectUpdated }: InstructionsTabProps) {
  const [titleEdit, setTitleEdit] = useState<string | null>(null);
  const [settingsEdit, setSettingsEdit] = useState<ProjectContextValue | null>(null);
  const [sectionEdits, setSectionEdits] = useState<Record<string, string>>({});
  const [isAdvancedOpen, setIsAdvancedOpen] = useState(false);
  const [sections, setSections] = useState<PromptSection[] | null>(null);
  const [sectionsError, setSectionsError] = useState<string | null>(null);
  const [isSaving, setIsSaving] = useState(false);
  const [error, setError] = useState<string | null>(null);
  const [savedAt, setSavedAt] = useState<number | null>(null);

  // Prompt sections are only needed once the advanced settings are opened.
  useEffect(() => {
    if (!isActive || !isAdvancedOpen || sections !== null) {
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
  }, [api, isActive, isAdvancedOpen, sections]);

  const savedSettings = project.settings ?? DEFAULT_PROJECT_CONTEXT;
  const title = titleEdit ?? project.title;
  const settings = settingsEdit ?? savedSettings;
  const sectionText = (section: PromptSection) => (
    sectionEdits[section.key] ?? project.promptOverrides[section.key] ?? section.defaultText
  );
  const isCustom = (section: PromptSection) => sectionText(section).trim() !== section.defaultText.trim();
  const customCount = Object.keys(project.promptOverrides).length;

  const titleChanged = titleEdit !== null && titleEdit.trim() !== project.title;
  const settingsChanged = settingsEdit !== null && (
    project.settings === null || !sameSettings(settingsEdit, project.settings)
  );
  const sectionsChanged = Object.entries(sectionEdits).some(([key, text]) => {
    const section = sections?.find((item) => item.key === key);
    const saved = project.promptOverrides[key] ?? section?.defaultText ?? "";
    return text.trim() !== saved.trim();
  });
  const isDirty = titleChanged || settingsChanged || sectionsChanged;

  const discard = () => {
    setTitleEdit(null);
    setSettingsEdit(null);
    setSectionEdits({});
    setError(null);
  };

  const handleSubmit = async (event: FormEvent) => {
    event.preventDefault();
    if (!isDirty || isSaving) {
      return;
    }
    if (!title.trim()) {
      setError("Enter a title.");
      return;
    }
    setIsSaving(true);
    setError(null);
    try {
      const updated = await api.updateProject(project.id, {
        ...(titleChanged ? { title: title.trim() } : {}),
        ...(settingsChanged ? { settings } : {}),
        // Blank or default text clears a section on the backend.
        ...(sectionsChanged ? { promptOverrides: { ...project.promptOverrides, ...sectionEdits } } : {}),
      });
      onProjectUpdated(updated);
      discard();
      setSavedAt(Date.now());
    } catch (saveError) {
      setError(saveError instanceof Error ? saveError.message : "Could not save the changes.");
    } finally {
      setIsSaving(false);
    }
  };

  useEffect(() => {
    if (savedAt === null) {
      return;
    }
    const timer = window.setTimeout(() => setSavedAt(null), 2500);
    return () => window.clearTimeout(timer);
  }, [savedAt]);

  return (
    <div
      id="project-instructions-panel"
      className="workspace-body instructions-body"
      role="tabpanel"
      aria-labelledby="project-instructions-tab"
      hidden={!isActive}
    >
      <form className="instructions-form" onSubmit={(event) => void handleSubmit(event)}>
        <div className="instructions-content">
          <label className="project-name-field">
            <span>Essay title</span>
            <input
              value={title}
              maxLength={MAX_TITLE_LENGTH}
              disabled={isSaving}
              onChange={(event) => setTitleEdit(event.target.value)}
            />
          </label>

          <ProjectContextFields
            value={settings}
            disabled={isSaving}
            onChange={setSettingsEdit}
            description="How the chat and the proofreader should write for this project."
          />

          <section className="instructions-advanced">
            <button
              type="button"
              className="instructions-advanced-toggle"
              aria-expanded={isAdvancedOpen}
              aria-controls="instructions-advanced-panel"
              onClick={() => setIsAdvancedOpen((open) => !open)}
            >
              {isAdvancedOpen ? <ChevronDownIcon /> : <ChevronRightIcon />}
              <span>Advanced settings</span>
              {customCount > 0 && (
                <span className="instructions-custom-badge">
                  {customCount} custom {customCount === 1 ? "section" : "sections"}
                </span>
              )}
            </button>

            {isAdvancedOpen && (
              <div id="instructions-advanced-panel" className="instructions-advanced-panel">
                <p className="instructions-warning">
                  These are the chat model&apos;s instructions for this project. The essay title,
                  writing context and memories are always added between them. Changing the
                  project or memory sections can stop the model from using its tools or saving
                  memories.
                </p>
                {sectionsError && <p className="research-error" role="alert">{sectionsError}</p>}
                {sections === null && !sectionsError && (
                  <p className="instructions-loading">Loading the prompt…</p>
                )}
                {sections?.map((section) => {
                  const text = sectionText(section);
                  const fieldId = `prompt-section-${section.key}`;
                  return (
                    <div key={section.key} className="instructions-section">
                      <div className="instructions-section-header">
                        <label htmlFor={fieldId}>{section.label}</label>
                        {isCustom(section) && <span className="instructions-custom-badge">Custom</span>}
                        {isCustom(section) && (
                          <button
                            type="button"
                            className="provider-secondary-button"
                            disabled={isSaving}
                            onClick={() => setSectionEdits((current) => ({
                              ...current,
                              [section.key]: section.defaultText,
                            }))}
                          >
                            Reset to default
                          </button>
                        )}
                      </div>
                      {section.description && (
                        <p className="instructions-section-description">{section.description}</p>
                      )}
                      <textarea
                        id={fieldId}
                        className="instructions-section-input"
                        value={text}
                        maxLength={MAX_SECTION_LENGTH}
                        disabled={isSaving}
                        rows={Math.min(16, Math.max(4, text.split("\n").length + 1))}
                        onChange={(event) => setSectionEdits((current) => ({
                          ...current,
                          [section.key]: event.target.value,
                        }))}
                      />
                    </div>
                  );
                })}
              </div>
            )}
          </section>
        </div>

        <footer className="instructions-footer">
          {error && <p className="research-error" role="alert">{error}</p>}
          {savedAt !== null && !isDirty && <span className="instructions-saved" role="status">Saved</span>}
          <button
            type="button"
            className="provider-secondary-button"
            disabled={!isDirty || isSaving}
            onClick={discard}
          >
            Discard
          </button>
          <button className="provider-primary-button" type="submit" disabled={!isDirty || isSaving}>
            {isSaving ? "Saving…" : "Save changes"}
          </button>
        </footer>
      </form>
    </div>
  );
}
