//! Local project folder listing: a port of the Tauri commands in
//! `src-tauri/src/main.rs` (`list_project_files`, `list_latex_files`).
//! The backend does its own sandboxed reads; this only lists for the UI.

use std::fs;
use std::path::{Path, PathBuf};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum EntryKind {
    File,
    Directory,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ProjectFileEntry {
    pub name: String,
    pub kind: EntryKind,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ProjectSourceFile {
    pub name: String,
    /// Forward slashes, relative to the project folder.
    pub relative_path: String,
}

fn project_directory(path: &str) -> Result<PathBuf, String> {
    let directory = PathBuf::from(path);
    if !directory.is_absolute() {
        return Err("Project directory must be an absolute path.".into());
    }
    let directory =
        directory.canonicalize().map_err(|error| format!("Could not open project directory '{path}': {error}"))?;
    if !directory.is_dir() {
        return Err(format!("Project path '{path}' is not a directory."));
    }
    Ok(directory)
}

fn is_tex(name: &str) -> bool {
    Path::new(name)
        .extension()
        .and_then(|extension| extension.to_str())
        .is_some_and(|extension| extension.eq_ignore_ascii_case("tex"))
}

/// The folder's top-level entries, directories first, then by name.
pub fn list_project_files(path: &str) -> Result<Vec<ProjectFileEntry>, String> {
    let directory = project_directory(path)?;
    let mut entries = fs::read_dir(&directory)
        .map_err(|error| format!("Could not read project directory '{}': {error}", directory.display()))?
        .map(|entry| {
            let entry = entry.map_err(|error| format!("Could not read a project entry: {error}"))?;
            let file_type = entry
                .file_type()
                .map_err(|error| format!("Could not inspect '{}': {error}", entry.path().display()))?;
            Ok(ProjectFileEntry {
                name: entry.file_name().to_string_lossy().into_owned(),
                kind: if file_type.is_dir() { EntryKind::Directory } else { EntryKind::File },
            })
        })
        .collect::<Result<Vec<_>, String>>()?;
    entries.sort_by_key(|entry| (entry.kind != EntryKind::Directory, entry.name.to_lowercase()));
    Ok(entries)
}

fn collect_latex_files(directory: &Path, relative: &Path, files: &mut Vec<ProjectSourceFile>) -> Result<(), String> {
    let entries = fs::read_dir(directory)
        .map_err(|error| format!("Could not read project directory '{}': {error}", directory.display()))?;
    for entry in entries {
        let entry = entry.map_err(|error| format!("Could not read a project entry: {error}"))?;
        let name = entry.file_name().to_string_lossy().into_owned();
        let file_type =
            entry.file_type().map_err(|error| format!("Could not inspect '{}': {error}", entry.path().display()))?;
        let relative_path = relative.join(&name);
        if file_type.is_dir() && !file_type.is_symlink() && !name.starts_with('.') {
            collect_latex_files(&entry.path(), &relative_path, files)?;
        } else if file_type.is_file() && is_tex(&name) {
            files.push(ProjectSourceFile { name, relative_path: relative_path.to_string_lossy().replace('\\', "/") });
        }
    }
    Ok(())
}

/// Every `.tex` file under the folder, skipping hidden folders and symlinks.
pub fn list_latex_files(path: &str) -> Result<Vec<ProjectSourceFile>, String> {
    let directory = project_directory(path)?;
    let mut files = Vec::new();
    collect_latex_files(&directory, Path::new(""), &mut files)?;
    files.sort_by_key(|file| file.relative_path.to_lowercase());
    Ok(files)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn lists_and_finds_latex() {
        let root = std::env::temp_dir().join(format!("cowriter-fs-{}", std::process::id()));
        let _ = fs::remove_dir_all(&root);
        fs::create_dir_all(root.join("chapters")).unwrap();
        fs::create_dir_all(root.join(".git")).unwrap();
        fs::write(root.join("Main.TEX"), "").unwrap();
        fs::write(root.join("notes.md"), "").unwrap();
        fs::write(root.join("chapters/intro.tex"), "").unwrap();
        fs::write(root.join(".git/x.tex"), "").unwrap();

        let path = root.to_str().unwrap();
        let entries = list_project_files(path).unwrap();
        let names: Vec<&str> = entries.iter().map(|entry| entry.name.as_str()).collect();
        assert_eq!(names, [".git", "chapters", "Main.TEX", "notes.md"]);

        let latex = list_latex_files(path).unwrap();
        let paths: Vec<&str> = latex.iter().map(|file| file.relative_path.as_str()).collect();
        assert_eq!(paths, ["chapters/intro.tex", "Main.TEX"]);

        assert!(list_project_files("relative/dir").is_err());
        fs::remove_dir_all(root).unwrap();
    }
}
