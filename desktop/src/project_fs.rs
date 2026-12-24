//! Local project folder listing: a port of the Tauri commands in
//! `src-tauri/src/main.rs` (`list_project_files`, `list_latex_files`).
//! The backend does its own sandboxed reads; this only lists for the UI.

use std::fs;
use std::path::{Component, Path, PathBuf};

const MAX_EDITABLE_BYTES: u64 = 2_000_000;
const IGNORED_DIRS: &[&str] = &["node_modules", "__pycache__", ".venv"];
const TEXT_EXTENSIONS: &[&str] = &[
    "tex", "bib", "sty", "cls", "bst", "def", "cfg", "dtx", "ins", "txt", "md", "csv", "json", "yaml", "yml", "toml",
    "log", "aux", "bbl",
];
const IMAGE_EXTENSIONS: &[&str] = &["png", "jpg", "jpeg", "webp", "gif", "svg"];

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

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct FileTreeNode {
    pub name: String,
    pub relative_path: String,
    pub kind: EntryKind,
    pub children: Vec<FileTreeNode>,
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

fn validate_relative_path(relative_path: &str) -> Result<PathBuf, String> {
    if relative_path.is_empty() || relative_path.contains('\0') {
        return Err("Invalid relative path.".into());
    }
    let path = Path::new(relative_path);
    if path.is_absolute() {
        return Err("Path must be relative to the project directory.".into());
    }
    let mut clean = PathBuf::new();
    for component in path.components() {
        match component {
            Component::Normal(part) => clean.push(part),
            Component::CurDir => {}
            Component::ParentDir | Component::RootDir | Component::Prefix(_) => {
                return Err("Path escapes the project directory.".into());
            }
        }
    }
    if clean.as_os_str().is_empty() {
        return Err("Invalid relative path.".into());
    }
    Ok(clean)
}

fn resolve_existing(root: &Path, relative_path: &str) -> Result<PathBuf, String> {
    let rel = validate_relative_path(relative_path)?;
    let joined = root.join(rel);
    let resolved = joined.canonicalize().map_err(|error| format!("Could not resolve '{relative_path}': {error}"))?;
    if !resolved.starts_with(root) || resolved == root {
        return Err("Path escapes the project directory.".into());
    }
    Ok(resolved)
}

fn resolve_target(root: &Path, relative_path: &str) -> Result<PathBuf, String> {
    let rel = validate_relative_path(relative_path)?;
    let mut current = root.to_path_buf();
    let mut missing = Vec::new();
    for component in rel.components() {
        if let Component::Normal(part) = component {
            if missing.is_empty() {
                let candidate = current.join(part);
                if candidate.exists() || candidate.symlink_metadata().is_ok() {
                    let meta = candidate
                        .symlink_metadata()
                        .map_err(|error| format!("Could not inspect '{}': {error}", candidate.display()))?;
                    if meta.file_type().is_symlink() {
                        return Err("Symlinks are not allowed in project paths.".into());
                    }
                    let canonical = candidate
                        .canonicalize()
                        .map_err(|error| format!("Could not resolve '{}': {error}", candidate.display()))?;
                    if !canonical.starts_with(root) {
                        return Err("Path escapes the project directory.".into());
                    }
                    current = canonical;
                    continue;
                }
            }
            missing.push(part.to_os_string());
        }
    }
    for part in missing {
        current.push(part);
    }
    if !current.starts_with(root) || current == root {
        return Err("Path escapes the project directory.".into());
    }
    Ok(current)
}

fn collect_tree(directory: &Path, relative: &Path) -> Result<Vec<FileTreeNode>, String> {
    let entries = fs::read_dir(directory)
        .map_err(|error| format!("Could not read project directory '{}': {error}", directory.display()))?;
    let mut nodes = Vec::new();
    for entry in entries {
        let entry = entry.map_err(|error| format!("Could not read a project entry: {error}"))?;
        let name = entry.file_name().to_string_lossy().into_owned();
        let file_type =
            entry.file_type().map_err(|error| format!("Could not inspect '{}': {error}", entry.path().display()))?;
        if file_type.is_symlink() {
            continue;
        }
        let rel_path = relative.join(&name);
        let relative_str = rel_path.to_string_lossy().replace('\\', "/");
        if file_type.is_dir() {
            if name.starts_with('.') || IGNORED_DIRS.contains(&name.as_str()) {
                continue;
            }
            let children = collect_tree(&entry.path(), &rel_path)?;
            nodes.push(FileTreeNode { name, relative_path: relative_str, kind: EntryKind::Directory, children });
        } else if file_type.is_file() {
            nodes.push(FileTreeNode { name, relative_path: relative_str, kind: EntryKind::File, children: Vec::new() });
        }
    }
    nodes.sort_by_key(|node| (node.kind != EntryKind::Directory, node.name.to_lowercase()));
    Ok(nodes)
}

pub fn list_project_tree(path: &str) -> Result<Vec<FileTreeNode>, String> {
    let directory = project_directory(path)?;
    collect_tree(&directory, Path::new(""))
}

pub fn is_latex_project(path: &str) -> bool {
    !list_latex_files(path).unwrap_or_default().is_empty()
}

fn strip_tex_comments(source: &str) -> String {
    let mut out = String::with_capacity(source.len());
    for line in source.lines() {
        let bytes = line.as_bytes();
        let mut i = 0;
        let mut cut = bytes.len();
        while i < bytes.len() {
            if bytes[i] == b'\\' {
                i += 2;
                continue;
            }
            if bytes[i] == b'%' {
                cut = i;
                break;
            }
            i += 1;
        }
        out.push_str(&line[..cut]);
        out.push('\n');
    }
    out
}

pub fn find_main_latex_file(path: &str) -> Result<Option<String>, String> {
    let directory = project_directory(path)?;
    let files = list_latex_files(path)?;
    if files.is_empty() {
        return Ok(None);
    }
    let mut doc_candidates: Vec<(u64, usize, String)> = Vec::new();
    for file in &files {
        let full = directory.join(&file.relative_path);
        let Ok(content) = fs::read_to_string(&full) else { continue };
        let stripped = strip_tex_comments(&content);
        if stripped.contains("\\begin{document}") {
            let size = fs::metadata(&full).map(|m| m.len()).unwrap_or(0);
            let depth = file.relative_path.matches('/').count();
            doc_candidates.push((size, depth, file.relative_path.clone()));
        }
    }
    if !doc_candidates.is_empty() {
        doc_candidates.sort_by(|a, b| b.0.cmp(&a.0).then_with(|| a.1.cmp(&b.1)).then_with(|| a.2.cmp(&b.2)));
        return Ok(Some(doc_candidates[0].2.clone()));
    }
    Ok(Some(files[0].relative_path.clone()))
}

pub fn is_tex_file(relative_path: &str) -> bool {
    is_tex(relative_path)
}

pub fn is_image_file(relative_path: &str) -> bool {
    is_raster_image(Path::new(relative_path))
}

pub fn resolve_project_image_path(root: &str, relative_path: &str) -> Result<PathBuf, String> {
    if !is_image_file(relative_path) {
        return Err(format!("'{relative_path}' is not a supported image file."));
    }
    let root_dir = project_directory(root)?;
    let full = resolve_existing(&root_dir, relative_path)?;
    let meta = fs::metadata(&full).map_err(|error| format!("Could not inspect '{relative_path}': {error}"))?;
    if !meta.is_file() {
        return Err(format!("'{relative_path}' is not a file."));
    }
    Ok(full)
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum ManuscriptGroupKind {
    Overview,
    Chapters,
    IndicesAndAnnexes,
    Images,
    Other,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ManuscriptFile {
    pub relative_path: String,
    pub display_name: String,
    pub is_image: bool,
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct ManuscriptGroups {
    pub overview: Vec<ManuscriptFile>,
    pub chapters: Vec<ManuscriptFile>,
    pub indices_and_annexes: Vec<ManuscriptFile>,
    pub images: Vec<ManuscriptFile>,
    pub other: Vec<ManuscriptFile>,
}

impl ManuscriptGroups {
    pub fn group_for_path(&self, relative_path: &str) -> Option<ManuscriptGroupKind> {
        if self.overview.iter().any(|f| f.relative_path == relative_path) {
            Some(ManuscriptGroupKind::Overview)
        } else if self.chapters.iter().any(|f| f.relative_path == relative_path) {
            Some(ManuscriptGroupKind::Chapters)
        } else if self.indices_and_annexes.iter().any(|f| f.relative_path == relative_path) {
            Some(ManuscriptGroupKind::IndicesAndAnnexes)
        } else if self.images.iter().any(|f| f.relative_path == relative_path) {
            Some(ManuscriptGroupKind::Images)
        } else if self.other.iter().any(|f| f.relative_path == relative_path) {
            Some(ManuscriptGroupKind::Other)
        } else {
            None
        }
    }
}

fn fold_ascii_lower(s: &str) -> String {
    s.chars()
        .flat_map(|ch| match ch {
            'á' | 'à' | 'â' | 'ã' | 'ä' | 'Á' | 'À' | 'Â' | 'Ã' | 'Ä' => ['a'].into_iter(),
            'é' | 'è' | 'ê' | 'ë' | 'É' | 'È' | 'Ê' | 'Ë' => ['e'].into_iter(),
            'í' | 'ì' | 'î' | 'ï' | 'Í' | 'Ì' | 'Î' | 'Ï' => ['i'].into_iter(),
            'ó' | 'ò' | 'ô' | 'õ' | 'ö' | 'Ó' | 'Ò' | 'Ô' | 'Õ' | 'Ö' => ['o'].into_iter(),
            'ú' | 'ù' | 'û' | 'ü' | 'Ú' | 'Ù' | 'Û' | 'Ü' => ['u'].into_iter(),
            'ç' | 'Ç' => ['c'].into_iter(),
            'ñ' | 'Ñ' => ['n'].into_iter(),
            other => [other.to_ascii_lowercase()].into_iter(),
        })
        .collect()
}

fn tokens_of_tex_path(relative_path: &str) -> (String, Vec<String>) {
    let without_ext = Path::new(relative_path).with_extension("").to_string_lossy().replace('\\', "/");
    let folded = fold_ascii_lower(&without_ext);
    let tokens =
        folded.split(|c: char| !c.is_ascii_alphanumeric()).filter(|t| !t.is_empty()).map(str::to_owned).collect();
    (folded, tokens)
}

fn matches_any_keyword(folded: &str, tokens: &[String], exact: &[&str], prefixes: &[&str]) -> bool {
    tokens.iter().any(|tok| exact.contains(&tok.as_str()) || prefixes.iter().any(|p| tok.starts_with(p)))
        || prefixes.iter().any(|p| p.len() >= 6 && folded.contains(p))
}

fn collect_include_order(
    root: &str,
    rel: &str,
    depth: usize,
    visited: &mut std::collections::HashSet<String>,
    order: &mut std::collections::HashMap<String, usize>,
) {
    if depth > 6 || !visited.insert(rel.to_owned()) {
        return;
    }
    let next_idx = order.len();
    order.entry(rel.to_owned()).or_insert(next_idx);
    let Ok(source) = read_project_file(root, rel) else {
        return;
    };
    let bytes = source.as_bytes();
    let mut i = 0usize;
    let mut in_comment = false;
    while i < bytes.len() {
        let b = bytes[i];
        if in_comment {
            if b == b'\n' {
                in_comment = false;
            }
            i += 1;
            continue;
        }
        if b == b'%' {
            in_comment = true;
            i += 1;
            continue;
        }
        if b == b'\\' {
            let start = i + 1;
            if start < bytes.len() && bytes[start].is_ascii_alphabetic() {
                let mut end = start;
                while end < bytes.len() && bytes[end].is_ascii_alphabetic() {
                    end += 1;
                }
                let cmd = &source[start..end];
                if cmd == "input" || cmd == "include" {
                    let mut p = end;
                    while p < bytes.len() && bytes[p].is_ascii_whitespace() {
                        p += 1;
                    }
                    if p < bytes.len() && bytes[p] == b'{' {
                        let mut q = p + 1;
                        while q < bytes.len() && bytes[q] != b'}' {
                            q += 1;
                        }
                        if q < bytes.len() {
                            let target = source[p + 1..q].trim();
                            if let Some(resolved) = resolve_included_tex(root, rel, target) {
                                collect_include_order(root, &resolved, depth + 1, visited, order);
                            }
                            i = q + 1;
                            continue;
                        }
                    }
                }
                i = end;
                continue;
            }
            i = (i + 2).min(bytes.len());
            continue;
        }
        i += 1;
    }
}

fn file_has_section_cmd(root: &str, rel: &str) -> bool {
    let Ok(source) = read_project_file(root, rel) else {
        return false;
    };
    let bytes = source.as_bytes();
    let mut i = 0usize;
    let mut in_comment = false;
    while i < bytes.len() {
        let b = bytes[i];
        if in_comment {
            if b == b'\n' {
                in_comment = false;
            }
            i += 1;
            continue;
        }
        if b == b'%' {
            in_comment = true;
            i += 1;
            continue;
        }
        if b == b'\\' {
            let start = i + 1;
            if start < bytes.len() && bytes[start].is_ascii_alphabetic() {
                let mut end = start;
                while end < bytes.len() && bytes[end].is_ascii_alphabetic() {
                    end += 1;
                }
                let cmd = &source[start..end];
                if matches!(cmd, "chapter" | "section") {
                    return true;
                }
                i = end;
                continue;
            }
            i = (i + 2).min(bytes.len());
            continue;
        }
        i += 1;
    }
    false
}

fn collect_manuscript_nodes(nodes: &[FileTreeNode], out: &mut Vec<(String, String)>) {
    for node in nodes {
        if node.kind == EntryKind::Directory {
            collect_manuscript_nodes(&node.children, out);
        } else if is_tex_file(&node.relative_path) || is_image_file(&node.relative_path) {
            out.push((node.relative_path.clone(), node.name.clone()));
        }
    }
}

pub fn group_manuscript_files(root: &str, tree: &[FileTreeNode]) -> ManuscriptGroups {
    const INDICES_EXACT: &[&str] = &[
        "anexo",
        "anexos",
        "annex",
        "annexes",
        "apendice",
        "apendices",
        "appendix",
        "appendices",
        "indice",
        "indices",
        "index",
        "glossario",
        "glossary",
        "acronimo",
        "acronimos",
        "acronym",
        "acronyms",
        "siglas",
        "abrev",
        "abreviatura",
        "lista",
        "listas",
        "lof",
        "lot",
        "toc",
        "nomenclatura",
        "simbolos",
        "symbols",
    ];
    const INDICES_PREFIX: &[&str] = &[
        "anexo",
        "annex",
        "apendice",
        "appendix",
        "indice",
        "glossari",
        "glossar",
        "acronim",
        "acronym",
        "abreviat",
        "nomenclat",
        "simbol",
    ];
    const OVERVIEW_EXACT: &[&str] = &[
        "intro",
        "introducao",
        "introduction",
        "conclus",
        "conclusao",
        "conclusion",
        "resumo",
        "abstract",
        "capa",
        "cover",
        "rosto",
        "folha",
        "agradec",
        "acknowledg",
        "dedicat",
        "epigraf",
        "prefacio",
        "preface",
        "sumario",
        "frontmatter",
        "front",
        "backmatter",
        "titlepage",
        "titulo",
        "palavras",
        "keywords",
        "declaracao",
        "declaration",
        "jurado",
        "jury",
        "resumen",
    ];
    const OVERVIEW_PREFIX: &[&str] = &[
        "introduc",
        "introduct",
        "conclus",
        "agradec",
        "acknowledg",
        "dedicat",
        "epigraf",
        "prefac",
        "frontmatter",
        "backmatter",
        "titlepage",
        "declarac",
        "declarat",
    ];
    const CHAPTER_EXACT: &[&str] = &[
        "cap",
        "chap",
        "chapter",
        "chapters",
        "capitulo",
        "capitulos",
        "sec",
        "section",
        "sections",
        "secao",
        "secoes",
        "parte",
        "part",
        "body",
        "conteudo",
        "content",
        "desenvolvimento",
        "metodologia",
        "methodology",
        "resultados",
        "results",
        "discussao",
        "discussion",
        "avaliacao",
        "evaluation",
        "implementacao",
        "implementation",
        "arquitetura",
        "architecture",
        "trabalho",
        "estado",
        "background",
        "related",
        "enquadramento",
        "contextualizacao",
        "analise",
        "estudo",
        "design",
        "proposta",
        "sistema",
        "experiencias",
        "experiments",
    ];
    const CHAPTER_PREFIX: &[&str] = &[
        "chapter",
        "capitul",
        "section",
        "desenvolv",
        "metodolog",
        "resultad",
        "discuss",
        "avaliac",
        "evaluat",
        "implement",
        "arquitet",
        "architect",
        "enquadr",
        "contextualiz",
        "experienc",
        "experiment",
    ];

    let mut entries = Vec::new();
    collect_manuscript_nodes(tree, &mut entries);
    let main_file = find_main_latex_file(root).ok().flatten();
    let mut visited = std::collections::HashSet::new();
    let mut include_order = std::collections::HashMap::new();
    if let Some(main_rel) = main_file.as_deref() {
        collect_include_order(root, main_rel, 0, &mut visited, &mut include_order);
    }

    let mut groups = ManuscriptGroups::default();
    for (rel, name) in entries {
        if is_image_file(&rel) {
            groups.images.push(ManuscriptFile { relative_path: rel, display_name: name, is_image: true });
            continue;
        }
        let item = ManuscriptFile { relative_path: rel.clone(), display_name: name, is_image: false };
        if main_file.as_deref() == Some(rel.as_str()) {
            groups.other.push(item);
            continue;
        }
        let (folded, tokens) = tokens_of_tex_path(&rel);
        if matches_any_keyword(&folded, &tokens, INDICES_EXACT, INDICES_PREFIX) {
            groups.indices_and_annexes.push(item);
        } else if matches_any_keyword(&folded, &tokens, OVERVIEW_EXACT, OVERVIEW_PREFIX) {
            groups.overview.push(item);
        } else if matches_any_keyword(&folded, &tokens, CHAPTER_EXACT, CHAPTER_PREFIX)
            || (include_order.contains_key(&rel) && file_has_section_cmd(root, &rel))
        {
            groups.chapters.push(item);
        } else {
            groups.other.push(item);
        }
    }

    let sort_tex = |list: &mut Vec<ManuscriptFile>| {
        list.sort_by(|a, b| {
            let oa = include_order.get(&a.relative_path).copied().unwrap_or(usize::MAX);
            let ob = include_order.get(&b.relative_path).copied().unwrap_or(usize::MAX);
            oa.cmp(&ob).then_with(|| a.relative_path.to_lowercase().cmp(&b.relative_path.to_lowercase()))
        });
    };
    sort_tex(&mut groups.overview);
    sort_tex(&mut groups.chapters);
    sort_tex(&mut groups.indices_and_annexes);
    sort_tex(&mut groups.other);
    groups.images.sort_by_key(|a| a.relative_path.to_lowercase());
    groups
}

pub fn is_text_editable(relative_path: &str) -> bool {
    Path::new(relative_path)
        .extension()
        .and_then(|ext| ext.to_str())
        .is_some_and(|ext| TEXT_EXTENSIONS.iter().any(|allowed| ext.eq_ignore_ascii_case(allowed)))
}

pub fn read_project_file(root: &str, relative_path: &str) -> Result<String, String> {
    let root_dir = project_directory(root)?;
    let full = resolve_existing(&root_dir, relative_path)?;
    let meta = fs::metadata(&full).map_err(|error| format!("Could not inspect '{relative_path}': {error}"))?;
    if !meta.is_file() {
        return Err(format!("'{relative_path}' is not a file."));
    }
    if meta.len() > MAX_EDITABLE_BYTES {
        return Err(format!("'{relative_path}' exceeds the 2 MB editing limit."));
    }
    let bytes = fs::read(&full).map_err(|error| format!("Could not read '{relative_path}': {error}"))?;
    if bytes.contains(&0) {
        return Err("Binary file cannot be edited as text.".into());
    }
    String::from_utf8(bytes).map_err(|_| "File is not valid UTF-8 text.".into())
}

pub fn write_project_file(root: &str, relative_path: &str, content: &str) -> Result<(), String> {
    let root_dir = project_directory(root)?;
    let full = resolve_target(&root_dir, relative_path)?;
    if let Some(parent) = full.parent()
        && !parent.exists()
    {
        fs::create_dir_all(parent).map_err(|error| format!("Could not create parent folder: {error}"))?;
    }
    fs::write(&full, content).map_err(|error| format!("Could not save '{relative_path}': {error}"))
}

pub fn create_project_file(root: &str, relative_path: &str) -> Result<(), String> {
    let root_dir = project_directory(root)?;
    let full = resolve_target(&root_dir, relative_path)?;
    if full.exists() {
        return Err(format!("'{relative_path}' already exists."));
    }
    if let Some(parent) = full.parent()
        && !parent.exists()
    {
        fs::create_dir_all(parent).map_err(|error| format!("Could not create parent folder: {error}"))?;
    }
    fs::write(&full, "").map_err(|error| format!("Could not create '{relative_path}': {error}"))
}

pub fn create_project_dir(root: &str, relative_path: &str) -> Result<(), String> {
    let root_dir = project_directory(root)?;
    let full = resolve_target(&root_dir, relative_path)?;
    if full.exists() {
        return Err(format!("'{relative_path}' already exists."));
    }
    fs::create_dir_all(&full).map_err(|error| format!("Could not create folder '{relative_path}': {error}"))
}

pub fn delete_project_entry(root: &str, relative_path: &str) -> Result<(), String> {
    let root_dir = project_directory(root)?;
    let full = resolve_existing(&root_dir, relative_path)?;
    if full.is_dir() {
        fs::remove_dir_all(&full).map_err(|error| format!("Could not delete folder '{relative_path}': {error}"))
    } else {
        fs::remove_file(&full).map_err(|error| format!("Could not delete file '{relative_path}': {error}"))
    }
}

fn is_raster_image(path: &Path) -> bool {
    path.extension()
        .and_then(|ext| ext.to_str())
        .is_some_and(|ext| IMAGE_EXTENSIONS.iter().any(|allowed| ext.eq_ignore_ascii_case(allowed)))
}

fn push_image_variants(out: &mut Vec<String>, base: &str) {
    let clean = base.trim().replace('\\', "/");
    let clean = clean.strip_prefix("./").unwrap_or(&clean);
    if clean.is_empty() {
        return;
    }
    out.push(clean.to_owned());
    if Path::new(clean).extension().is_none() {
        for ext in IMAGE_EXTENSIONS {
            out.push(format!("{clean}.{ext}"));
        }
    }
}

fn collect_image_files(directory: &Path, relative: &Path, out: &mut Vec<(String, PathBuf)>) {
    let Ok(entries) = fs::read_dir(directory) else { return };
    for entry in entries.flatten() {
        let name = entry.file_name().to_string_lossy().into_owned();
        let Ok(file_type) = entry.file_type() else { continue };
        if file_type.is_symlink() {
            continue;
        }
        let rel_path = relative.join(&name);
        if file_type.is_dir() {
            if name.starts_with('.') || IGNORED_DIRS.contains(&name.as_str()) {
                continue;
            }
            collect_image_files(&entry.path(), &rel_path, out);
        } else if file_type.is_file() && is_raster_image(&entry.path()) {
            out.push((rel_path.to_string_lossy().replace('\\', "/"), entry.path()));
        }
    }
}

pub fn resolve_project_image(
    root: &str,
    current_file: &str,
    graphics_paths: &[String],
    rel_or_stem: &str,
) -> Option<PathBuf> {
    let trimmed = rel_or_stem.trim().replace('\\', "/");
    if trimmed.is_empty() {
        return None;
    }
    if Path::new(&trimmed).is_absolute() || Path::new(&trimmed).components().any(|c| matches!(c, Component::ParentDir))
    {
        return None;
    }
    let root_dir = project_directory(root).ok()?;
    let trimmed = trimmed.strip_prefix("./").unwrap_or(&trimmed);
    let mut candidates = Vec::new();
    push_image_variants(&mut candidates, trimmed);

    let mut ancestor = Path::new(current_file).parent();
    while let Some(dir) = ancestor {
        if !dir.as_os_str().is_empty() {
            let joined = dir.join(trimmed).to_string_lossy().replace('\\', "/");
            push_image_variants(&mut candidates, &joined);
        }
        ancestor = dir.parent();
    }

    let current_parent = Path::new(current_file).parent().filter(|p| !p.as_os_str().is_empty());
    for gpath in graphics_paths {
        let gp = gpath.trim().replace('\\', "/");
        let gp = gp.strip_prefix("./").unwrap_or(&gp).trim_matches('/');
        if gp.is_empty() {
            continue;
        }
        push_image_variants(&mut candidates, &format!("{gp}/{trimmed}"));
        if let Some(parent) = current_parent {
            let joined = parent.join(gp).join(trimmed).to_string_lossy().replace('\\', "/");
            push_image_variants(&mut candidates, &joined);
        }
    }

    for dir in ["Figuras", "figures", "images", "img", "assets", "Setup"] {
        push_image_variants(&mut candidates, &format!("{dir}/{trimmed}"));
    }

    for candidate in candidates {
        if let Ok(resolved) = resolve_existing(&root_dir, &candidate)
            && resolved.is_file()
            && is_raster_image(&resolved)
        {
            return Some(resolved);
        }
    }

    let mut all_images = Vec::new();
    collect_image_files(&root_dir, Path::new(""), &mut all_images);
    let target_lower = trimmed.to_lowercase();
    let target_name = Path::new(trimmed).file_name().and_then(|n| n.to_str()).map(str::to_lowercase);
    let target_stem = Path::new(trimmed).file_stem().and_then(|s| s.to_str()).map(str::to_lowercase);
    let target_has_ext = Path::new(trimmed).extension().is_some();

    for (rel, full) in &all_images {
        let rel_lower = rel.to_lowercase();
        if rel_lower == target_lower || rel_lower.ends_with(&format!("/{target_lower}")) {
            return Some(full.clone());
        }
    }
    if let Some(name_lower) = target_name {
        for (rel, full) in &all_images {
            let file_name = Path::new(rel).file_name().and_then(|n| n.to_str()).map(str::to_lowercase);
            if file_name.as_deref() == Some(name_lower.as_str()) {
                return Some(full.clone());
            }
        }
    }
    if !target_has_ext && let Some(stem_lower) = target_stem {
        for (rel, full) in &all_images {
            let file_stem = Path::new(rel).file_stem().and_then(|s| s.to_str()).map(str::to_lowercase);
            if file_stem.as_deref() == Some(stem_lower.as_str()) {
                return Some(full.clone());
            }
        }
    }
    None
}

pub fn resolve_project_asset(root: &str, rel_or_stem: &str) -> Option<PathBuf> {
    resolve_project_image(root, "", &[], rel_or_stem)
}

pub fn resolve_included_tex(root: &str, current_file: &str, target: &str) -> Option<String> {
    let trimmed = target.trim();
    if trimmed.is_empty() {
        return None;
    }
    let root_dir = project_directory(root).ok()?;
    let file_name = if Path::new(trimmed).extension().is_some_and(|ext| ext.eq_ignore_ascii_case("tex")) {
        trimmed.to_owned()
    } else {
        format!("{trimmed}.tex")
    };
    let mut candidates = Vec::new();
    if let Some(parent) = Path::new(current_file).parent()
        && !parent.as_os_str().is_empty()
    {
        candidates.push(parent.join(&file_name).to_string_lossy().replace('\\', "/"));
    }
    candidates.push(file_name);
    for candidate in candidates {
        if let Ok(resolved) = resolve_existing(&root_dir, &candidate)
            && resolved.is_file()
            && let Ok(rel) = resolved.strip_prefix(&root_dir)
        {
            return Some(rel.to_string_lossy().replace('\\', "/"));
        }
    }
    None
}

pub fn first_heading_title(root: &str, relative_path: &str) -> Option<String> {
    let content = read_project_file(root, relative_path).ok()?;
    let limit = content.floor_char_boundary(content.len().min(8192));
    let slice = &content[..limit];
    let stripped = strip_tex_comments(slice);
    let commands = ["\\chapter", "\\section", "\\subsection"];
    let mut best: Option<(usize, String)> = None;
    for cmd in commands {
        let mut from = 0;
        while let Some(rel) = stripped[from..].find(cmd) {
            let pos = from + rel;
            let mut after = pos + cmd.len();
            if after < stripped.len() && stripped.as_bytes()[after].is_ascii_alphabetic() {
                from = after;
                continue;
            }
            if after < stripped.len() && stripped.as_bytes()[after] == b'*' {
                after += 1;
            }
            let bytes = stripped.as_bytes();
            while after < bytes.len() && (bytes[after] == b' ' || bytes[after] == b'\t') {
                after += 1;
            }
            if after < bytes.len() && bytes[after] == b'[' {
                let mut d = 0usize;
                let mut k = after;
                while k < bytes.len() {
                    if bytes[k] == b'[' {
                        d += 1;
                    } else if bytes[k] == b']' {
                        d -= 1;
                        if d == 0 {
                            after = k + 1;
                            break;
                        }
                    }
                    k += 1;
                }
                while after < bytes.len() && (bytes[after] == b' ' || bytes[after] == b'\t') {
                    after += 1;
                }
            }
            if after < bytes.len() && bytes[after] == b'{' {
                let mut depth = 0usize;
                let mut end = None;
                let mut k = after;
                while k < bytes.len() {
                    if bytes[k] == b'\\' {
                        k += 2;
                        continue;
                    }
                    if bytes[k] == b'{' {
                        depth += 1;
                    } else if bytes[k] == b'}' {
                        depth -= 1;
                        if depth == 0 {
                            end = Some(k);
                            break;
                        }
                    }
                    k += 1;
                }
                if let Some(close) = end {
                    let raw = stripped[after + 1..close].trim();
                    let cleaned = crate::latex::parser::parse_inline(raw, 0..raw.len()).display;
                    let cleaned = cleaned.trim().to_owned();
                    if !cleaned.is_empty() && best.as_ref().is_none_or(|(p, _)| pos < *p) {
                        best = Some((pos, cleaned));
                    }
                    break;
                }
            }
            from = after;
        }
    }
    best.map(|(_, title)| title)
}

fn extract_command_braced_args(source: &str, commands: &[&str]) -> Vec<String> {
    let mut args = Vec::new();
    let bytes = source.as_bytes();
    for cmd in commands {
        let mut from = 0;
        while let Some(rel) = source[from..].find(cmd) {
            let pos = from + rel;
            let mut after = pos + cmd.len();
            if after < bytes.len() && bytes[after].is_ascii_alphabetic() {
                from = after;
                continue;
            }
            if after < bytes.len() && bytes[after] == b'*' {
                after += 1;
            }
            while after < bytes.len() && (bytes[after] == b' ' || bytes[after] == b'\t' || bytes[after] == b'\n') {
                after += 1;
            }
            if after < bytes.len() && bytes[after] == b'[' {
                let mut d = 0usize;
                let mut k = after;
                while k < bytes.len() {
                    if bytes[k] == b'[' {
                        d += 1;
                    } else if bytes[k] == b']' {
                        d -= 1;
                        if d == 0 {
                            after = k + 1;
                            break;
                        }
                    }
                    k += 1;
                }
                while after < bytes.len() && (bytes[after] == b' ' || bytes[after] == b'\t' || bytes[after] == b'\n') {
                    after += 1;
                }
            }
            if after < bytes.len() && bytes[after] == b'{' {
                let mut depth = 0usize;
                let mut end = None;
                let mut k = after;
                while k < bytes.len() {
                    if bytes[k] == b'\\' {
                        k += 2;
                        continue;
                    }
                    if bytes[k] == b'{' {
                        depth += 1;
                    } else if bytes[k] == b'}' {
                        depth -= 1;
                        if depth == 0 {
                            end = Some(k);
                            break;
                        }
                    }
                    k += 1;
                }
                if let Some(close) = end {
                    args.push(source[after + 1..close].to_owned());
                    from = close + 1;
                    continue;
                }
            }
            from = after;
        }
    }
    args
}

fn collect_tex_sources(
    root: &str,
    root_dir: &Path,
    relative_path: &str,
    depth: usize,
    visited: &mut std::collections::HashSet<String>,
    out: &mut Vec<(String, String)>,
) {
    if depth > 3 || !visited.insert(relative_path.to_owned()) {
        return;
    }
    let Ok(full) = resolve_existing(root_dir, relative_path) else { return };
    let Ok(content) = fs::read_to_string(&full) else { return };
    let stripped = strip_tex_comments(&content);
    let includes = extract_command_braced_args(&stripped, &["\\input", "\\include"]);
    out.push((relative_path.to_owned(), stripped));
    for target in includes {
        if let Some(resolved) = resolve_included_tex(root, relative_path, &target) {
            collect_tex_sources(root, root_dir, &resolved, depth + 1, visited, out);
        }
    }
}

fn collect_bib_files(directory: &Path, relative: &Path, files: &mut Vec<String>) -> Result<(), String> {
    let entries = fs::read_dir(directory)
        .map_err(|error| format!("Could not read project directory '{}': {error}", directory.display()))?;
    for entry in entries {
        let entry = entry.map_err(|error| format!("Could not read a project entry: {error}"))?;
        let name = entry.file_name().to_string_lossy().into_owned();
        let file_type =
            entry.file_type().map_err(|error| format!("Could not inspect '{}': {error}", entry.path().display()))?;
        if file_type.is_symlink() {
            continue;
        }
        let rel_path = relative.join(&name);
        if file_type.is_dir() {
            if name.starts_with('.') || IGNORED_DIRS.contains(&name.as_str()) {
                continue;
            }
            collect_bib_files(&entry.path(), &rel_path, files)?;
        } else if file_type.is_file()
            && Path::new(&name).extension().and_then(|e| e.to_str()).is_some_and(|e| e.eq_ignore_ascii_case("bib"))
        {
            files.push(rel_path.to_string_lossy().replace('\\', "/"));
        }
    }
    Ok(())
}

pub fn find_or_create_bib_file(root: &str) -> Result<(String, bool), String> {
    let root_dir = project_directory(root)?;
    let main = find_main_latex_file(root)?.ok_or_else(|| "No LaTeX file found.".to_owned())?;
    let main_parent = Path::new(&main).parent().filter(|p| !p.as_os_str().is_empty());
    let mut visited = std::collections::HashSet::new();
    let mut sources = Vec::new();
    collect_tex_sources(root, &root_dir, &main, 0, &mut visited, &mut sources);
    let mut first_declared: Option<String> = None;
    for (_, stripped) in &sources {
        for raw_arg in extract_command_braced_args(stripped, &["\\bibliography", "\\addbibresource"]) {
            for item in raw_arg.split(',') {
                let name = item.trim();
                if name.is_empty() {
                    continue;
                }
                let file_name = if Path::new(name).extension().is_some_and(|e| e.eq_ignore_ascii_case("bib")) {
                    name.to_owned()
                } else {
                    format!("{name}.bib")
                };
                let mut candidates = Vec::new();
                if let Some(parent) = main_parent {
                    candidates.push(parent.join(&file_name).to_string_lossy().replace('\\', "/"));
                }
                candidates.push(file_name);
                for candidate in candidates {
                    if let Ok(resolved) = resolve_target(&root_dir, &candidate)
                        && let Ok(rel) = resolved.strip_prefix(&root_dir)
                    {
                        let rel_str = rel.to_string_lossy().replace('\\', "/");
                        if first_declared.is_none() {
                            first_declared = Some(rel_str.clone());
                        }
                        if resolved.is_file() {
                            return Ok((rel_str, false));
                        }
                    }
                }
            }
        }
    }
    let mut existing = Vec::new();
    collect_bib_files(&root_dir, Path::new(""), &mut existing)?;
    if !existing.is_empty() {
        existing.sort_by_key(|rel| {
            let name = Path::new(rel).file_name().and_then(|n| n.to_str()).unwrap_or("").to_lowercase();
            let priority =
                if matches!(name.as_str(), "references.bib" | "bibliografia.bib" | "refs.bib") { 0 } else { 1 };
            (priority, rel.matches('/').count(), rel.to_lowercase())
        });
        return Ok((existing.remove(0), false));
    }
    let target_rel = first_declared.unwrap_or_else(|| {
        main_parent.map_or_else(
            || "references.bib".to_owned(),
            |p| p.join("references.bib").to_string_lossy().replace('\\', "/"),
        )
    });
    create_project_file(root, &target_rel)?;
    Ok((target_rel, true))
}

pub fn list_bib_files(path: &str) -> Result<Vec<String>, String> {
    let root_dir = project_directory(path)?;
    let mut files = Vec::new();
    collect_bib_files(&root_dir, Path::new(""), &mut files)?;
    files.sort_by_key(|rel| rel.to_lowercase());
    Ok(files)
}

pub fn find_label_in_source(source: &str, label: &str) -> Option<usize> {
    let target = label.trim();
    if target.is_empty() {
        return None;
    }
    let bytes = source.as_bytes();
    let needle = b"\\label";
    let mut i = 0;
    let mut in_comment = false;
    while i < bytes.len() {
        let b = bytes[i];
        if in_comment {
            if b == b'\n' {
                in_comment = false;
            }
            i += 1;
            continue;
        }
        if b == b'\\' {
            if source.as_bytes()[i..].starts_with(needle) {
                let mut after = i + needle.len();
                if after < bytes.len() && bytes[after].is_ascii_alphabetic() {
                    i = after;
                    continue;
                }
                while after < bytes.len() && bytes[after].is_ascii_whitespace() {
                    after += 1;
                }
                if after < bytes.len() && bytes[after] == b'{' {
                    let arg_start = after + 1;
                    let mut arg_end = arg_start;
                    while arg_end < bytes.len() && bytes[arg_end] != b'}' && bytes[arg_end] != b'\n' {
                        arg_end += 1;
                    }
                    if arg_end < bytes.len() && bytes[arg_end] == b'}' && source[arg_start..arg_end].trim() == target {
                        return Some(i);
                    }
                }
            }
            i = (i + 2).min(bytes.len());
            continue;
        }
        if b == b'%' {
            in_comment = true;
            i += 1;
            continue;
        }
        i += 1;
    }
    None
}

pub fn find_label_in_project(root: &str, label: &str) -> Option<(String, usize)> {
    let files = list_latex_files(root).ok()?;
    for file in files {
        if let Ok(content) = read_project_file(root, &file.relative_path)
            && let Some(offset) = find_label_in_source(&content, label)
        {
            return Some((file.relative_path, offset));
        }
    }
    None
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

    #[test]
    fn tree_main_file_rw_and_traversal() {
        let root = std::env::temp_dir().join(format!("cowriter-fs-rw-{}", std::process::id()));
        let _ = fs::remove_dir_all(&root);
        fs::create_dir_all(root.join("chapters")).unwrap();
        fs::create_dir_all(root.join("node_modules")).unwrap();
        fs::create_dir_all(root.join(".git")).unwrap();
        fs::write(root.join("node_modules/skip.tex"), "\\begin{document}").unwrap();
        fs::write(root.join(".git/skip.tex"), "\\begin{document}").unwrap();
        fs::write(root.join("commented.tex"), "% \\begin{document}\nhello\n").unwrap();
        fs::write(root.join("main.tex"), "\\documentclass{article}\n\\begin{document}\nhi\n\\end{document}\n").unwrap();
        fs::write(root.join("chapters/intro.tex"), "\\section{Intro}\n").unwrap();
        fs::write(root.join("refs.bib"), "@article{k, title={T}}\n").unwrap();
        fs::write(root.join("bin.dat"), [0u8, 1, 2, 3]).unwrap();

        let path = root.to_str().unwrap();
        assert!(is_latex_project(path));
        assert_eq!(find_main_latex_file(path).unwrap().as_deref(), Some("main.tex"));
        assert!(is_tex_file("chapters/intro.TEX"));
        assert!(is_text_editable("refs.bib"));
        assert!(!is_text_editable("fig.png"));

        let tree = list_project_tree(path).unwrap();
        let names: Vec<&str> = tree.iter().map(|n| n.name.as_str()).collect();
        assert_eq!(names, ["chapters", "bin.dat", "commented.tex", "main.tex", "refs.bib"]);
        assert_eq!(tree[0].children.len(), 1);
        assert_eq!(tree[0].children[0].relative_path, "chapters/intro.tex");

        assert!(read_project_file(path, "../etc/passwd").is_err());
        assert!(read_project_file(path, "/etc/passwd").is_err());
        assert!(read_project_file(path, "bin.dat").unwrap_err().contains("Binary"));
        assert!(write_project_file(path, "../escape.tex", "no").is_err());

        create_project_dir(path, "sections/sub").unwrap();
        create_project_file(path, "sections/sub/a.tex").unwrap();
        assert!(create_project_file(path, "sections/sub/a.tex").is_err());
        write_project_file(path, "sections/sub/a.tex", "hello").unwrap();
        assert_eq!(read_project_file(path, "sections/sub/a.tex").unwrap(), "hello");

        delete_project_entry(path, "sections").unwrap();
        assert!(read_project_file(path, "sections/sub/a.tex").is_err());
        assert!(delete_project_entry(path, "..").is_err());

        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn resolves_assets_includes_and_first_heading() {
        let root = std::env::temp_dir().join(format!("cowriter-fs-assets-{}", std::process::id()));
        let _ = fs::remove_dir_all(&root);
        fs::create_dir_all(root.join("Figuras")).unwrap();
        fs::create_dir_all(root.join("Capitulos")).unwrap();
        fs::write(root.join("Figuras/plot.png"), [137u8, 80, 78, 71]).unwrap();
        fs::write(root.join("Capitulos/intro.tex"), "% \\chapter{Fake}\n\\chapter{Introdu\\c{c}\\~{a}o}\nBody")
            .unwrap();
        fs::write(root.join("main.tex"), "\\input{Capitulos/intro}\n").unwrap();

        let path = root.to_str().unwrap();
        assert!(resolve_project_asset(path, "Figuras/plot").is_some());
        assert!(resolve_project_asset(path, "plot.png").is_some());
        assert!(resolve_project_asset(path, "plot").is_some());
        assert!(resolve_project_asset(path, "../secret.png").is_none());
        assert!(resolve_project_asset(path, "main.tex").is_none());

        assert_eq!(resolve_included_tex(path, "main.tex", "Capitulos/intro").as_deref(), Some("Capitulos/intro.tex"));
        assert_eq!(resolve_included_tex(path, "Capitulos/other.tex", "intro").as_deref(), Some("Capitulos/intro.tex"));
        assert!(resolve_included_tex(path, "main.tex", "../outside").is_none());

        assert_eq!(first_heading_title(path, "Capitulos/intro.tex").as_deref(), Some("Introdução"));

        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn finds_or_creates_bib_file() {
        let root_declared = std::env::temp_dir().join(format!("cowriter-fs-bib-decl-{}", std::process::id()));
        let _ = fs::remove_dir_all(&root_declared);
        fs::create_dir_all(&root_declared).unwrap();
        fs::write(root_declared.join("main.tex"), "\\begin{document}\n\\bibliography{bibliografia}\n\\end{document}\n")
            .unwrap();
        fs::write(root_declared.join("bibliografia.bib"), "@article{a, title={A}}\n").unwrap();
        fs::write(root_declared.join("other.bib"), "").unwrap();
        assert_eq!(
            find_or_create_bib_file(root_declared.to_str().unwrap()).unwrap(),
            ("bibliografia.bib".to_owned(), false)
        );
        fs::remove_dir_all(root_declared).unwrap();

        let root_existing = std::env::temp_dir().join(format!("cowriter-fs-bib-exist-{}", std::process::id()));
        let _ = fs::remove_dir_all(&root_existing);
        fs::create_dir_all(root_existing.join("sub")).unwrap();
        fs::write(root_existing.join("main.tex"), "\\begin{document}\nHi\n\\end{document}\n").unwrap();
        fs::write(root_existing.join("sub/custom.bib"), "").unwrap();
        assert_eq!(
            find_or_create_bib_file(root_existing.to_str().unwrap()).unwrap(),
            ("sub/custom.bib".to_owned(), false)
        );
        fs::remove_dir_all(root_existing).unwrap();

        let root_create = std::env::temp_dir().join(format!("cowriter-fs-bib-create-{}", std::process::id()));
        let _ = fs::remove_dir_all(&root_create);
        fs::create_dir_all(root_create.join("paper")).unwrap();
        fs::write(
            root_create.join("paper/main.tex"),
            "\\begin{document}\n\\bibliography{../outside}\n\\end{document}\n",
        )
        .unwrap();
        let (created_rel, created) = find_or_create_bib_file(root_create.to_str().unwrap()).unwrap();
        assert_eq!(created_rel, "paper/references.bib");
        assert!(created);
        assert!(root_create.join("paper/references.bib").is_file());
        assert_eq!(
            find_or_create_bib_file(root_create.to_str().unwrap()).unwrap(),
            ("paper/references.bib".to_owned(), false)
        );
        fs::remove_dir_all(root_create).unwrap();
    }

    #[test]
    fn resolves_project_images_from_ancestors_graphicspath_svg_and_fallback() {
        let root = std::env::temp_dir().join(format!("cowriter-fs-img-{}", std::process::id()));
        let _ = fs::remove_dir_all(&root);
        fs::create_dir_all(root.join("slides/nested")).unwrap();
        fs::create_dir_all(root.join("custom_figs")).unwrap();
        fs::create_dir_all(root.join("deep/dir")).unwrap();
        fs::write(root.join("slides/logo.png"), [137u8, 80, 78, 71]).unwrap();
        fs::write(root.join("custom_figs/chart.svg"), "<svg></svg>").unwrap();
        fs::write(root.join("deep/dir/diagram.jpg"), [255u8, 216, 255]).unwrap();

        let path = root.to_str().unwrap();
        assert_eq!(
            resolve_project_image(path, "slides/nested/talk.tex", &[], "logo.png")
                .and_then(|p| p.file_name().map(|n| n.to_string_lossy().into_owned())),
            Some("logo.png".into())
        );
        assert_eq!(
            resolve_project_image(path, "main.tex", &["./custom_figs/".into()], "chart")
                .and_then(|p| p.file_name().map(|n| n.to_string_lossy().into_owned())),
            Some("chart.svg".into())
        );
        assert_eq!(
            resolve_project_image(path, "main.tex", &[], "diagram.jpg")
                .and_then(|p| p.file_name().map(|n| n.to_string_lossy().into_owned())),
            Some("diagram.jpg".into())
        );
        assert!(resolve_project_image(path, "main.tex", &[], "../secret.png").is_none());
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn lists_bib_files_and_finds_uncommented_labels() {
        let root = std::env::temp_dir().join(format!("cowriter-fs-labels-{}", std::process::id()));
        let _ = fs::remove_dir_all(&root);
        fs::create_dir_all(root.join("sub")).unwrap();
        fs::create_dir_all(root.join(".git")).unwrap();
        fs::write(root.join("b.bib"), "").unwrap();
        fs::write(root.join("sub/a.bib"), "").unwrap();
        fs::write(root.join(".git/hidden.bib"), "").unwrap();
        fs::write(root.join("main.tex"), "% \\label{sec:intro}\n\\section{Intro}\n\\label{sec:intro}\n").unwrap();

        let path = root.to_str().unwrap();
        assert_eq!(list_bib_files(path).unwrap(), vec!["b.bib", "sub/a.bib"]);

        let src = "% \\label{sec:intro}\n\\labelx{sec:intro}\n\\label { sec:intro }\n";
        let expected = src.find("\\label { sec:intro }").unwrap();
        assert_eq!(find_label_in_source(src, "sec:intro"), Some(expected));
        assert_eq!(find_label_in_source("% \\label{sec:intro}\n", "sec:intro"), None);
        assert_eq!(find_label_in_project(path, "sec:intro"), Some(("main.tex".into(), 36)));

        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn groups_manuscript_tex_and_images_and_hides_aux_files() {
        let root = std::env::temp_dir().join(format!("cowriter-fs-group-{}", std::process::id()));
        let _ = fs::remove_dir_all(&root);
        fs::create_dir_all(root.join("chapters")).unwrap();
        fs::create_dir_all(root.join("figs")).unwrap();
        fs::write(
            root.join("main.tex"),
            "\\documentclass{report}\n\\begin{document}\n\\input{resumo}\n\\input{chapters/b_custom}\n\\input{chapters/a_cap}\n\\input{conclusao}\n\\input{anexo_a}\n\\end{document}\n",
        )
        .unwrap();
        fs::write(root.join("resumo.tex"), "Resumo").unwrap();
        fs::write(root.join("conclusao.tex"), "Conclusao").unwrap();
        fs::write(root.join("chapters/b_custom.tex"), "\\chapter{First}").unwrap();
        fs::write(root.join("chapters/a_cap.tex"), "\\chapter{Second}").unwrap();
        fs::write(root.join("anexo_a.tex"), "Anexo").unwrap();
        fs::write(root.join("notes.tex"), "Notes").unwrap();
        fs::write(root.join("style.sty"), "").unwrap();
        fs::write(root.join("refs.bib"), "").unwrap();
        fs::write(root.join("main.aux"), "").unwrap();
        fs::write(root.join("figs/plot.png"), [137u8, 80, 78, 71]).unwrap();

        let path = root.to_str().unwrap();
        let tree = list_project_tree(path).unwrap();
        let groups = group_manuscript_files(path, &tree);

        assert_eq!(
            groups.overview.iter().map(|f| f.relative_path.as_str()).collect::<Vec<_>>(),
            vec!["resumo.tex", "conclusao.tex"]
        );
        assert_eq!(
            groups.chapters.iter().map(|f| f.relative_path.as_str()).collect::<Vec<_>>(),
            vec!["chapters/b_custom.tex", "chapters/a_cap.tex"]
        );
        assert_eq!(
            groups.indices_and_annexes.iter().map(|f| f.relative_path.as_str()).collect::<Vec<_>>(),
            vec!["anexo_a.tex"]
        );
        assert_eq!(groups.images.iter().map(|f| f.relative_path.as_str()).collect::<Vec<_>>(), vec!["figs/plot.png"]);
        assert_eq!(
            groups.other.iter().map(|f| f.relative_path.as_str()).collect::<Vec<_>>(),
            vec!["main.tex", "notes.tex"]
        );
        assert_eq!(groups.group_for_path("chapters/a_cap.tex"), Some(ManuscriptGroupKind::Chapters));
        assert_eq!(groups.group_for_path("style.sty"), None);
        assert!(resolve_project_image_path(path, "figs/plot.png").is_ok());
        assert!(resolve_project_image_path(path, "main.tex").is_err());

        fs::remove_dir_all(root).unwrap();
    }
}
