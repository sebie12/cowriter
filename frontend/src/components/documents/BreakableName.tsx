import { Fragment } from "react";

/** A name that wraps after `_`, `-` and `.` rather than mid-word: file names have no spaces. */
export function BreakableName({ text }: { text: string }) {
  const parts = text.split(/(?<=[_\-.])/);
  return (
    <>
      {parts.map((part, index) => (
        <Fragment key={index}>
          {index > 0 && <wbr />}
          {part}
        </Fragment>
      ))}
    </>
  );
}
