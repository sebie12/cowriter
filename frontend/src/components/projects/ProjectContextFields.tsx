import { useId } from "react";
import { MAX_ADDITIONAL_INSTRUCTIONS_LENGTH } from "./projectLimits";
import { CharacterCount, isOverLimit } from "../ui/CharacterCount";
import { AutoTextarea } from "../ui/AutoTextarea";
import type { ProjectContextValue } from "../../types";

export type { ProjectContextValue };

export const DEFAULT_PROJECT_CONTEXT: ProjectContextValue = {
  tone: "Academic",
  writingStyle: "Formal",
  academicLevel: "Masters",
  language: "English",
  essayType: "Argumentative",
  additionalInstructions: "",
};

interface Choice<T> {
  value: T;
  label: string;
  /** What picking it changes, shown under the field. */
  hint: string;
}

// Tone is how the writing sounds, style is how its sentences are built, and essay type is
// what the essay sets out to do; the hints keep the overlapping words apart.
const TONE_OPTIONS: Choice<ProjectContextValue["tone"]>[] = [
  { value: "Academic", label: "Academic", hint: "Sounds scholarly: careful claims, hedged where the evidence is." },
  { value: "Neutral", label: "Neutral", hint: "Sounds impartial: no opinion, no emphasis." },
  { value: "Persuasive", label: "Persuasive", hint: "Sounds convinced: argues for a position and wants the reader to agree." },
  { value: "Analytical", label: "Analytical", hint: "Sounds probing: weighs causes, evidence and implications." },
  { value: "Conversational", label: "Conversational", hint: "Sounds relaxed and direct, as if talking to the reader." },
];
const WRITING_STYLE_OPTIONS: Choice<ProjectContextValue["writingStyle"]>[] = [
  { value: "Formal", label: "Formal", hint: "Full sentences, no contractions or slang, precise terms." },
  { value: "Clear", label: "Clear", hint: "Plain words and simple sentences, easy for anyone to follow." },
  { value: "Concise", label: "Concise", hint: "As short as possible: every sentence earns its place." },
  { value: "Descriptive", label: "Descriptive", hint: "Rich detail and examples that help the reader picture things." },
  { value: "Creative", label: "Creative", hint: "Freer sentences, imagery and varied rhythm." },
];
const ACADEMIC_LEVEL_OPTIONS: Choice<ProjectContextValue["academicLevel"]>[] = [
  { value: "Undergraduate", label: "Undergraduate", hint: "Bachelor's coursework and final projects." },
  { value: "Masters", label: "Master's", hint: "Master's coursework and dissertations." },
  { value: "Doctoral", label: "Doctoral", hint: "PhD theses, papers and research proposals." },
  { value: "Other", label: "Other", hint: "School, professional or personal writing: no level is set." },
];
const LANGUAGE_OPTIONS: Choice<ProjectContextValue["language"]>[] = [
  { value: "English", label: "English", hint: "The chat and the proofreader write in English." },
  { value: "Portuguese", label: "Portuguese", hint: "The chat and the proofreader write in Portuguese." },
  { value: "Spanish", label: "Spanish", hint: "The chat and the proofreader write in Spanish." },
];
const ESSAY_TYPE_OPTIONS: Choice<ProjectContextValue["essayType"]>[] = [
  { value: "Argumentative", label: "Argumentative", hint: "Takes a position and defends it with evidence." },
  { value: "Expository", label: "Expository", hint: "Explains a topic as it is, without taking sides." },
  { value: "Descriptive", label: "Descriptive", hint: "Portrays a subject, place or process in detail." },
  { value: "Narrative", label: "Narrative", hint: "Tells a story or an experience in order." },
  { value: "Analytical", label: "Analytical", hint: "Breaks a text, idea or result into parts and examines them." },
];

interface ChoiceFieldProps<K extends keyof ProjectContextValue> {
  field: K;
  label: string;
  options: Choice<ProjectContextValue[K]>[];
  value: ProjectContextValue;
  onChange: (value: ProjectContextValue) => void;
}

function ChoiceField<K extends keyof ProjectContextValue>({ field, label, options, value, onChange }: ChoiceFieldProps<K>) {
  const hintId = useId();
  const selected = options.find((option) => option.value === value[field]);
  return (
    <label>
      <span>{label}</span>
      <select
        value={String(value[field] ?? "")}
        aria-describedby={selected ? hintId : undefined}
        onChange={(event) => onChange({ ...value, [field]: event.target.value as ProjectContextValue[K] })}
      >
        {options.map((option) => <option key={String(option.value)} value={String(option.value)}>{option.label}</option>)}
      </select>
      {selected && <span id={hintId} className="field-hint">{selected.hint}</span>}
    </label>
  );
}

interface ProjectContextFieldsProps {
  value: ProjectContextValue;
  disabled: boolean;
  onChange: (value: ProjectContextValue) => void;
  description?: string;
}

export function ProjectContextFields({
  value,
  disabled,
  onChange,
  description = "Set a lightweight starting point for Cowriter's project-specific guidance.",
}: ProjectContextFieldsProps) {
  const countId = useId();
  const instructions = value.additionalInstructions ?? "";
  const instructionsOver = isOverLimit(instructions, MAX_ADDITIONAL_INSTRUCTIONS_LENGTH);
  return (
    <fieldset className="project-context-fields" disabled={disabled}>
      <legend>Writing context</legend>
      <p>{description}</p>
      {/* Grouped by what they answer: how it sounds, what is being written, and in which language. */}
      <div className="project-context-group" role="group" aria-labelledby={`${countId}-voice`}>
        <h3 id={`${countId}-voice`}>Voice</h3>
        <div className="project-context-selects">
          <ChoiceField field="tone" label="Tone" options={TONE_OPTIONS} value={value} onChange={onChange} />
          <ChoiceField field="writingStyle" label="Writing style" options={WRITING_STYLE_OPTIONS} value={value} onChange={onChange} />
        </div>
      </div>
      <div className="project-context-group" role="group" aria-labelledby={`${countId}-essay`}>
        <h3 id={`${countId}-essay`}>The essay</h3>
        <div className="project-context-selects">
          <ChoiceField field="essayType" label="Essay type" options={ESSAY_TYPE_OPTIONS} value={value} onChange={onChange} />
          <ChoiceField field="academicLevel" label="Academic level" options={ACADEMIC_LEVEL_OPTIONS} value={value} onChange={onChange} />
          <ChoiceField field="language" label="Language" options={LANGUAGE_OPTIONS} value={value} onChange={onChange} />
        </div>
      </div>
      <label>
        <span className="field-label-row">
          Additional instructions
          <CharacterCount id={countId} length={instructions.length} max={MAX_ADDITIONAL_INSTRUCTIONS_LENGTH} />
        </span>
        <AutoTextarea
          value={instructions}
          rows={3}
          maxHeight={320}
          aria-describedby={instructions.length >= MAX_ADDITIONAL_INSTRUCTIONS_LENGTH * 0.8 ? countId : undefined}
          aria-invalid={instructionsOver || undefined}
          placeholder="Citation expectations, structural preferences, or other writing rules"
          onChange={(event) => onChange({ ...value, additionalInstructions: event.target.value })}
        />
      </label>
    </fieldset>
  );
}
