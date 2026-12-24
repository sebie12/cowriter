//! The Flask backend's HTTP API: a port of `frontend/src/services/backend/`.
//!
//! Calls are blocking (ureq); views run them on GPUI's background executor.
//! This module knows the base URL and is the only one that talks HTTP.

mod client;
mod multipart;
pub mod normalize;
pub mod types;

pub use client::{Cancel, Client};
pub use types::*;

use std::fmt;

/// Shown when the local Flask server doesn't answer at all.
pub const SERVER_UNREACHABLE_MESSAGE: &str =
    "Can't reach Cowriter's local server. Check that it's running, then try again.";

#[derive(Clone, Debug, PartialEq)]
pub enum ApiError {
    /// A non-2xx response; `message` is the body's `error` field when present.
    Http { status: u16, message: String, body: Option<serde_json::Value> },
    /// The server didn't answer (not running, or still starting).
    Unreachable,
    /// The response didn't have the expected shape.
    Invalid(String),
    /// Upload of a file the project already has (409).
    Duplicate { message: String, existing: Option<Box<ProjectDocument>> },
    /// The chat stream reported an error event, or ended without `done`.
    Stream(String),
    /// Stopped by the caller.
    Cancelled,
}

impl ApiError {
    pub fn is_unreachable(&self) -> bool {
        matches!(self, ApiError::Unreachable)
    }

    pub fn status(&self) -> Option<u16> {
        match self {
            ApiError::Http { status, .. } => Some(*status),
            ApiError::Duplicate { .. } => Some(409),
            _ => None,
        }
    }
}

impl fmt::Display for ApiError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            ApiError::Http { message, .. } => f.write_str(message),
            ApiError::Unreachable => f.write_str(SERVER_UNREACHABLE_MESSAGE),
            ApiError::Invalid(message) | ApiError::Stream(message) => f.write_str(message),
            ApiError::Duplicate { message, .. } => f.write_str(message),
            ApiError::Cancelled => f.write_str("Cancelled."),
        }
    }
}

impl std::error::Error for ApiError {}

#[cfg(test)]
mod tests;
