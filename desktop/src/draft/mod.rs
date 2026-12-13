//! The Work tab's draft without UI (`components/work/`): the document model,
//! its ProseMirror JSON, the plain text sent for review with the mapping of
//! the review's offsets back into the draft, and the editor's commands.

pub mod editor;
pub mod json;
pub mod model;
pub mod text;

#[cfg(test)]
mod tests;

pub use editor::{EditorState, Highlight};
pub use model::{BlockKind, ContainerKind, Doc, Marks};
pub use text::{DraftText, Pos};
