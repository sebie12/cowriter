/** How close to the limit text must be before the count shows. */
const SHOW_FROM = 0.8;

export function isOverLimit(text: string, max: number) {
  return text.length > max;
}

/**
 * A character count that appears near a field's limit. Fields don't use `maxLength`,
 * which cuts typed or pasted text off without a word; going over is shown here and
 * blocks saving instead. Give the field `aria-describedby={id}` and `aria-invalid` when over.
 */
export function CharacterCount({ id, length, max }: { id: string; length: number; max: number }) {
  if (length < max * SHOW_FROM) {
    return null;
  }
  const over = length - max;
  return (
    <span id={id} className={`character-count ${over > 0 ? "over" : ""}`}>
      {over > 0
        ? `${over.toLocaleString()} ${over === 1 ? "character" : "characters"} over the ${max.toLocaleString()} limit`
        : `${length.toLocaleString()} / ${max.toLocaleString()}`}
    </span>
  );
}
