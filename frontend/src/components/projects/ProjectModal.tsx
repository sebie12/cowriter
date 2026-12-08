import { MAX_ADDITIONAL_INSTRUCTIONS_LENGTH, MAX_TITLE_LENGTH } from "./projectLimits";
import { CharacterCount, isOverLimit } from "../ui/CharacterCount";
import { FormEvent, useEffect, useRef, useState } from "react";
import type { ProjectFilesystemService } from "../../services/projectFilesystem";
import type {
  CreateProjectInput,
  ProjectSettingsSuggestion,
  ProjectSettingsSuggestionRequest,
} from "../../types";
import { useDialogFocus } from "../../hooks/useDialogFocus";
import { CloseIcon } from "../ui/Icons";
import {
  DEFAULT_PROJECT_CONTEXT,
  ProjectContextFields,
  type ProjectContextValue,
} from "./ProjectContextFields";

type SubmissionStatus = "idle" | "submitting" | "success" | "error";
const MAX_BRIEF_LENGTH = 1000;

interface ModelTarget {
  connectionId: number;
  provider: string;
  model: string;
}

interface ProjectModalProps {
  filesystemService: ProjectFilesystemService;
  onCreateProject: (input: CreateProjectInput) => Promise<void>;
  /** The selected model, or null when none is ready; filling with AI needs one. */
  modelTarget: ModelTarget | null;
  onSuggestSettings: (
    input: ProjectSettingsSuggestionRequest,
    signal: AbortSignal,
  ) => Promise<ProjectSettingsSuggestion>;
  onClose: () => void;
}

export function ProjectModal({
  filesystemService,
  onCreateProject,
  modelTarget,
  onSuggestSettings,
  onClose,
}: ProjectModalProps) {
  const [name, setName] = useState("");
  const [context, setContext] = useState<ProjectContextValue>(DEFAULT_PROJECT_CONTEXT);
  const [directoryPath, setDirectoryPath] = useState<string | null>(null);
  const [status, setStatus] = useState<SubmissionStatus>("idle");
  const [error, setError] = useState<string | null>(null);
  const [isSelectingDirectory, setIsSelectingDirectory] = useState(false);
  const [brief, setBrief] = useState("");
  const [isSuggesting, setIsSuggesting] = useState(false);
  const [suggestionNote, setSuggestionNote] = useState<string | null>(null);
  const suggestionControllerRef = useRef<AbortController | null>(null);
  const nameInputRef = useRef<HTMLInputElement | null>(null);
  const dialogRef = useRef<HTMLElement | null>(null);
  const submissionInProgressRef = useRef(false);
  const submitting = status === "submitting";
  const busy = submitting || isSuggesting;

  const closeModal = () => {
    if (!submitting) {
      onClose();
    }
  };

  useDialogFocus(dialogRef, nameInputRef);

  useEffect(() => () => suggestionControllerRef.current?.abort(), []);

  useEffect(() => {
    const handleKeyDown = (event: KeyboardEvent) => {
      if (event.key === "Escape") {
        closeModal();
      }
    };
    window.addEventListener("keydown", handleKeyDown);
    return () => window.removeEventListener("keydown", handleKeyDown);
  }, [submitting]);

  const selectDirectory = async () => {
    if (isSelectingDirectory || busy) {
      return;
    }
    setIsSelectingDirectory(true);
    setError(null);
    try {
      const path = await filesystemService.selectDirectory();
      if (path) {
        setDirectoryPath(path);
      }
    } catch (selectionError) {
      setError(selectionError instanceof Error ? selectionError.message : "Could not select the project directory.");
    } finally {
      setIsSelectingDirectory(false);
    }
  };

  const fillHint = !modelTarget
    ? "Select a model in Settings to fill this in with AI."
    : !brief.trim() && !directoryPath
      ? "Pick a project folder or describe the project first."
      : null;

  const fillWithAi = async () => {
    if (!modelTarget || fillHint || busy) {
      return;
    }
    const controller = new AbortController();
    suggestionControllerRef.current = controller;
    setIsSuggesting(true);
    setStatus("idle");
    setError(null);
    setSuggestionNote(null);
    try {
      const suggestion = await onSuggestSettings(
        { ...modelTarget, brief: brief.trim() || null, path: directoryPath },
        controller.signal,
      );
      if (suggestion.title) {
        setName(suggestion.title.slice(0, MAX_TITLE_LENGTH));
      }
      // Only fill what the model gave; additional instructions always stay the user's.
      const filled = Object.fromEntries(
        Object.entries(suggestion.settings).filter(([, value]) => value !== null),
      ) as Partial<ProjectContextValue>;
      setContext((current) => ({
        ...current,
        ...filled,
        additionalInstructions: current.additionalInstructions,
      }));
      setSuggestionNote(
        suggestion.essayFile
          ? `Filled from ${suggestion.essayFile}. Review the fields before continuing.`
          : "Filled from your description. Review the fields before continuing.",
      );
    } catch (suggestionError) {
      if (!controller.signal.aborted) {
        setError(suggestionError instanceof Error ? suggestionError.message : "Could not fill in the project.");
      }
    } finally {
      if (suggestionControllerRef.current === controller) {
        suggestionControllerRef.current = null;
        setIsSuggesting(false);
      }
    }
  };

  const submit = async (event: FormEvent<HTMLFormElement>) => {
    event.preventDefault();
    if (submissionInProgressRef.current || isSuggesting) {
      return;
    }
    const normalizedName = name.trim();
    if (!normalizedName) {
      setStatus("error");
      setError("Enter a project name to continue.");
      nameInputRef.current?.focus();
      return;
    }
    if (isOverLimit(normalizedName, MAX_TITLE_LENGTH)) {
      setStatus("error");
      setError(`Shorten the project name to ${MAX_TITLE_LENGTH} characters.`);
      nameInputRef.current?.focus();
      return;
    }
    if (isOverLimit(context.additionalInstructions ?? "", MAX_ADDITIONAL_INSTRUCTIONS_LENGTH)) {
      setStatus("error");
      setError(`Shorten the additional instructions to ${MAX_ADDITIONAL_INSTRUCTIONS_LENGTH.toLocaleString()} characters.`);
      return;
    }

    submissionInProgressRef.current = true;
    setStatus("submitting");
    setError(null);
    try {
      await onCreateProject({
        name: normalizedName,
        writingContext: context,
        path: directoryPath,
      });
      setStatus("success");
      onClose();
    } catch (creationError) {
      setStatus("error");
      setError(creationError instanceof Error ? creationError.message : "Could not create the project.");
    } finally {
      submissionInProgressRef.current = false;
    }
  };

  return (
    <div className="settings-overlay">
      <div className="settings-mask" aria-hidden="true" onMouseDown={closeModal} />
      <section ref={dialogRef} className="project-modal" role="dialog" aria-modal="true" aria-labelledby="project-modal-title" tabIndex={-1}>
        <header className="project-modal-header">
          <div>
            <p className="eyebrow">New project</p>
            <h1 id="project-modal-title">Set up your writing space</h1>
          </div>
          <button className="settings-close-button" type="button" onClick={closeModal} disabled={submitting} aria-label="Close project creation">
            <CloseIcon />
          </button>
        </header>

        <form className="project-modal-form" onSubmit={(event) => void submit(event)}>
          <label className="project-name-field">
            <span className="field-label-row">
              Project name
              <CharacterCount id="project-name-count" length={name.length} max={MAX_TITLE_LENGTH} />
            </span>
            <input
              ref={nameInputRef}
              value={name}
              readOnly={busy}
              placeholder="Research Essay"
              aria-describedby={name.length >= MAX_TITLE_LENGTH * 0.8 ? "project-name-count" : undefined}
              aria-invalid={(status === "error" && !name.trim()) || isOverLimit(name, MAX_TITLE_LENGTH) ? true : undefined}
              aria-errormessage={status === "error" && !name.trim() ? "project-modal-error" : undefined}
              onChange={(event) => {
                setName(event.target.value);
                if (status === "error") {
                  setStatus("idle");
                  setError(null);
                }
              }}
            />
          </label>

          <section className="project-directory-field" aria-labelledby="project-directory-title">
            <div>
              <h2 id="project-directory-title">Project directory</h2>
              <p>Files in this folder will appear in the project sidebar.</p>
            </div>
            {filesystemService.directorySelectionAvailable ? (
              <>
                <button type="button" disabled={busy || isSelectingDirectory} onClick={() => void selectDirectory()}>
                  {isSelectingDirectory ? "Selecting..." : directoryPath ? "Change folder" : "Select folder"}
                </button>
                {directoryPath && <p className="project-directory-path" title={directoryPath}>{directoryPath}</p>}
              </>
            ) : (
              <p className="project-directory-unavailable">Directory selection is only available in the desktop app.</p>
            )}
          </section>

          <fieldset className="project-context-fields project-autofill" disabled={busy}>
            <legend>Fill with AI</legend>
            <p>
              The selected model suggests the name and writing context from the folder&apos;s essay
              and/or your description. Additional instructions are left to you.
            </p>
            <label>
              <span>Describe the project (optional)</span>
              <textarea
                value={brief}
                rows={2}
                maxLength={MAX_BRIEF_LENGTH}
                placeholder="A second-year sociology essay on how remote work changes city housing"
                onChange={(event) => setBrief(event.target.value)}
              />
            </label>
            <div className="project-autofill-actions">
              <button type="button" disabled={Boolean(fillHint)} onClick={() => void fillWithAi()}>
                {isSuggesting ? "Filling..." : "Fill with AI"}
              </button>
              {(fillHint || suggestionNote) && (
                <p role="status">{fillHint ?? suggestionNote}</p>
              )}
            </div>
          </fieldset>

          <ProjectContextFields value={context} disabled={busy} onChange={setContext} />


          {error && <p id="project-modal-error" className="project-modal-error" role="alert">{error}</p>}

          <footer className="project-modal-actions">
            <button className="project-modal-cancel" type="button" disabled={submitting} onClick={closeModal}>Cancel</button>
            <button
              className="project-modal-continue"
              type="submit"
              disabled={!name.trim() || isSuggesting}
              aria-disabled={busy || !name.trim()}
            >
              {submitting ? "Creating..." : status === "success" ? "Created" : "Continue"}
            </button>
          </footer>
        </form>
      </section>
    </div>
  );
}
