use std::collections::{HashMap, HashSet};

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct SectionNode {
    pub level: u8,
    pub title: String,
    pub number: Option<String>,
    pub relative_path: String,
    pub heading_end_offset: usize,
    pub label: Option<String>,
    pub children: Vec<SectionNode>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SubmenuSide {
    Left,
    Right,
}

#[derive(Clone, PartialEq, Eq)]
struct RawHeading {
    level: u8,
    starred: bool,
    title: String,
    relative_path: String,
    heading_end_offset: usize,
    label: Option<String>,
}

#[derive(Clone, PartialEq, Eq)]
enum FileScanItem {
    Heading(RawHeading),
    Include(String),
}

#[derive(Clone, PartialEq, Eq)]
struct FileEntry {
    items: Vec<FileScanItem>,
    labels: HashSet<String>,
}

pub struct SectionRegistry {
    root: String,
    main_file: Option<String>,
    active_file: Option<String>,
    files: HashMap<String, FileEntry>,
    roots: Vec<SectionNode>,
}

fn scan_single_file_entry(root: &str, relative_path: &str, source: &str) -> FileEntry {
    let mut items = Vec::new();
    let bytes = source.as_bytes();
    let mut i = body_start_offset(source);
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
        if b != b'\\' {
            i += 1;
            continue;
        }
        let name_start = i + 1;
        if name_start >= bytes.len() || !bytes[name_start].is_ascii_alphabetic() {
            i = (i + 2).min(bytes.len());
            continue;
        }
        let mut name_end = name_start;
        while name_end < bytes.len() && bytes[name_end].is_ascii_alphabetic() {
            name_end += 1;
        }
        let name = &source[name_start..name_end];
        if name == "input" || name == "include" {
            let brace = skip_ws_and_comments(source, name_end);
            if let Some((arg_s, arg_e)) = parse_delimited(source, brace, b'{', b'}') {
                let target = source[arg_s..arg_e].trim();
                if let Some(resolved) = crate::project_fs::resolve_included_tex(root, relative_path, target) {
                    items.push(FileScanItem::Include(resolved));
                }
                i = arg_e + 1;
                continue;
            }
        }
        if let Some(level) = heading_level_for_cmd(name) {
            let mut pos = name_end;
            let starred = if pos < bytes.len() && bytes[pos] == b'*' {
                pos += 1;
                true
            } else {
                false
            };
            pos = skip_ws_and_comments(source, pos);
            if pos < bytes.len()
                && bytes[pos] == b'['
                && let Some((_, opt_end)) = parse_delimited(source, pos, b'[', b']')
            {
                pos = skip_ws_and_comments(source, opt_end + 1);
            }
            if let Some((arg_s, arg_e)) = parse_delimited(source, pos, b'{', b'}') {
                let heading_end_offset = arg_e + 1;
                let title = clean_heading_title(&source[arg_s..arg_e]);
                let label = peek_following_label(source, heading_end_offset);
                if !title.is_empty() {
                    items.push(FileScanItem::Heading(RawHeading {
                        level,
                        starred,
                        title,
                        relative_path: relative_path.to_owned(),
                        heading_end_offset,
                        label,
                    }));
                }
                i = heading_end_offset;
                continue;
            }
        }
        i = name_end;
    }
    let mut labels = HashSet::new();
    collect_all_labels_in_source(source, &mut labels);
    FileEntry { items, labels }
}

impl SectionRegistry {
    pub fn from_project(root: &str) -> Self {
        let main_file = crate::project_fs::find_main_latex_file(root).ok().flatten();
        let mut files = HashMap::new();
        if let Ok(list) = crate::project_fs::list_latex_files(root) {
            for file in list {
                if let Ok(source) = crate::project_fs::read_project_file(root, &file.relative_path) {
                    let entry = scan_single_file_entry(root, &file.relative_path, &source);
                    files.insert(file.relative_path, entry);
                }
            }
        }
        let mut reg = Self { root: root.to_owned(), main_file, active_file: None, files, roots: Vec::new() };
        reg.rebuild_tree();
        reg
    }

    pub fn sections(&self) -> &[SectionNode] {
        &self.roots
    }

    pub fn all_labels(&self) -> HashSet<String> {
        let mut out = HashSet::new();
        for entry in self.files.values() {
            out.extend(entry.labels.iter().cloned());
        }
        out
    }

    pub fn set_active_file(&mut self, relative_path: &str) {
        let changed = self.active_file.as_deref() != Some(relative_path);
        if changed {
            self.active_file = Some(relative_path.to_owned());
            self.rebuild_tree();
        }
    }

    pub fn update_file(&mut self, relative_path: &str, source: &str) -> bool {
        if !crate::project_fs::is_tex_file(relative_path) {
            return false;
        }
        let entry = scan_single_file_entry(&self.root, relative_path, source);
        if self.files.get(relative_path) == Some(&entry) {
            return false;
        }
        self.files.insert(relative_path.to_owned(), entry);
        if self.main_file.is_none() {
            self.main_file = crate::project_fs::find_main_latex_file(&self.root).ok().flatten();
        }
        self.rebuild_tree();
        true
    }

    pub fn remove_path(&mut self, relative_path: &str) {
        let prefix = format!("{relative_path}/");
        self.files.retain(|k, _| k != relative_path && !k.starts_with(&prefix));
        if self.main_file.as_deref().is_some_and(|m| m == relative_path || m.starts_with(&prefix)) {
            self.main_file = crate::project_fs::find_main_latex_file(&self.root).ok().flatten();
        }
        if self.active_file.as_deref().is_some_and(|a| a == relative_path || a.starts_with(&prefix)) {
            self.active_file = None;
        }
        self.rebuild_tree();
    }

    fn walk_file(&self, rel: &str, depth: usize, visited: &mut HashSet<String>, out: &mut Vec<RawHeading>) {
        if depth > 6 || !visited.insert(rel.to_owned()) {
            return;
        }
        let Some(entry) = self.files.get(rel) else {
            return;
        };
        for item in &entry.items {
            match item {
                FileScanItem::Heading(h) => out.push(h.clone()),
                FileScanItem::Include(child) => self.walk_file(child, depth + 1, visited, out),
            }
        }
    }

    fn rebuild_tree(&mut self) {
        let mut visited = HashSet::new();
        let mut flat = Vec::new();
        if let Some(main_rel) = self.main_file.as_deref()
            && self.files.contains_key(main_rel)
        {
            self.walk_file(main_rel, 0, &mut visited, &mut flat);
            if let Some(active_rel) = self.active_file.as_deref()
                && !visited.contains(active_rel)
            {
                self.walk_file(active_rel, 0, &mut visited, &mut flat);
            }
        } else {
            let mut keys: Vec<&str> = self.files.keys().map(String::as_str).collect();
            keys.sort_unstable();
            for key in keys {
                self.walk_file(key, 0, &mut visited, &mut flat);
            }
        }
        self.roots = build_section_tree(flat);
    }
}

fn read_source(root: &str, relative_path: &str, active_file: Option<(&str, &str)>) -> Option<String> {
    if let Some((active_rel, active_text)) = active_file
        && active_rel == relative_path
    {
        return Some(active_text.to_owned());
    }
    crate::project_fs::read_project_file(root, relative_path).ok()
}

fn heading_level_for_cmd(name: &str) -> Option<u8> {
    match name {
        "chapter" => Some(0),
        "section" => Some(1),
        "subsection" => Some(2),
        "subsubsection" => Some(3),
        _ => None,
    }
}

fn skip_ws_and_comments(source: &str, mut pos: usize) -> usize {
    let bytes = source.as_bytes();
    while pos < bytes.len() {
        let b = bytes[pos];
        if b.is_ascii_whitespace() {
            pos += 1;
        } else if b == b'%' {
            while pos < bytes.len() && bytes[pos] != b'\n' {
                pos += 1;
            }
        } else {
            break;
        }
    }
    pos
}

fn parse_delimited(source: &str, start: usize, open: u8, close: u8) -> Option<(usize, usize)> {
    let bytes = source.as_bytes();
    if start >= bytes.len() || bytes[start] != open {
        return None;
    }
    let mut depth = 0usize;
    let mut i = start;
    while i < bytes.len() {
        let b = bytes[i];
        if b == b'\\' {
            i = (i + 2).min(bytes.len());
            continue;
        }
        if b == b'%' {
            while i < bytes.len() && bytes[i] != b'\n' {
                i += 1;
            }
            continue;
        }
        if b == open {
            depth += 1;
        } else if b == close {
            depth -= 1;
            if depth == 0 {
                return Some((start + 1, i));
            }
        }
        i += 1;
    }
    None
}

fn peek_following_label(source: &str, mut pos: usize) -> Option<String> {
    let bytes = source.as_bytes();
    loop {
        pos = skip_ws_and_comments(source, pos);
        if pos >= bytes.len() || bytes[pos] != b'\\' {
            return None;
        }
        let name_start = pos + 1;
        let mut name_end = name_start;
        while name_end < bytes.len() && bytes[name_end].is_ascii_alphabetic() {
            name_end += 1;
        }
        let name = &source[name_start..name_end];
        if name == "label" {
            let brace_pos = skip_ws_and_comments(source, name_end);
            let (arg_start, arg_end) = parse_delimited(source, brace_pos, b'{', b'}')?;
            let key = source[arg_start..arg_end].trim();
            return (!key.is_empty()).then(|| key.to_owned());
        }
        if name == "index" {
            let brace_pos = skip_ws_and_comments(source, name_end);
            if let Some((_, arg_end)) = parse_delimited(source, brace_pos, b'{', b'}') {
                pos = arg_end + 1;
                continue;
            }
        }
        return None;
    }
}

fn clean_heading_title(raw: &str) -> String {
    let mut out = String::with_capacity(raw.len());
    let chars: Vec<char> = raw.chars().collect();
    let mut i = 0usize;
    while i < chars.len() {
        let ch = chars[i];
        if ch == '%' {
            while i < chars.len() && chars[i] != '\n' {
                i += 1;
            }
            out.push(' ');
            continue;
        }
        if ch == '\\' {
            if i + 1 < chars.len() && chars[i + 1] == '\\' {
                out.push(' ');
                i += 2;
                continue;
            }
            if i + 1 < chars.len() && !chars[i + 1].is_ascii_alphabetic() {
                let next = chars[i + 1];
                if matches!(next, '%' | '&' | '_' | '#' | '$' | '{' | '}') {
                    out.push(next);
                } else {
                    out.push(' ');
                }
                i += 2;
                continue;
            }
            let start = i + 1;
            let mut end = start;
            while end < chars.len() && chars[end].is_ascii_alphabetic() {
                end += 1;
            }
            let cmd: String = chars[start..end].iter().collect();
            i = end;
            while i < chars.len() && chars[i] == ' ' {
                i += 1;
            }
            if matches!(
                cmd.as_str(),
                "textbf" | "textit" | "emph" | "texttt" | "textrm" | "textsc" | "underline" | "text" | "mathrm"
            ) {
                continue;
            }
            if i < chars.len() && chars[i] == '{' {
                continue;
            }
            if cmd == "LaTeX" {
                out.push_str("LaTeX");
            } else if cmd == "TeX" {
                out.push_str("TeX");
            } else {
                out.push(' ');
            }
            continue;
        }
        if ch == '{' || ch == '}' {
            i += 1;
            continue;
        }
        if ch == '~' || ch.is_whitespace() {
            out.push(' ');
            i += 1;
            continue;
        }
        out.push(ch);
        i += 1;
    }
    out.split_whitespace().collect::<Vec<_>>().join(" ")
}

fn body_start_offset(source: &str) -> usize {
    let bytes = source.as_bytes();
    let needle = b"\\begin";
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
            if bytes[i..].starts_with(needle) {
                let after = i + needle.len();
                if after < bytes.len() && !bytes[after].is_ascii_alphabetic() {
                    let brace = skip_ws_and_comments(source, after);
                    if let Some((arg_s, arg_e)) = parse_delimited(source, brace, b'{', b'}')
                        && source[arg_s..arg_e].trim() == "document"
                    {
                        return arg_e + 1;
                    }
                }
            }
            i = (i + 2).min(bytes.len());
            continue;
        }
        i += 1;
    }
    0
}

fn scan_source_headings(
    root: Option<&str>,
    relative_path: &str,
    source: &str,
    active_file: Option<(&str, &str)>,
    depth: usize,
    visited: &mut HashSet<String>,
    out: &mut Vec<RawHeading>,
) {
    if depth > 6 || !visited.insert(relative_path.to_owned()) {
        return;
    }
    let bytes = source.as_bytes();
    let mut i = body_start_offset(source);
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
        if b != b'\\' {
            i += 1;
            continue;
        }
        let name_start = i + 1;
        if name_start >= bytes.len() || !bytes[name_start].is_ascii_alphabetic() {
            i = (i + 2).min(bytes.len());
            continue;
        }
        let mut name_end = name_start;
        while name_end < bytes.len() && bytes[name_end].is_ascii_alphabetic() {
            name_end += 1;
        }
        let name = &source[name_start..name_end];
        if (name == "input" || name == "include")
            && let Some(root_path) = root
        {
            let brace = skip_ws_and_comments(source, name_end);
            if let Some((arg_s, arg_e)) = parse_delimited(source, brace, b'{', b'}') {
                let target = source[arg_s..arg_e].trim();
                if let Some(resolved) = crate::project_fs::resolve_included_tex(root_path, relative_path, target)
                    && let Some(child_src) = read_source(root_path, &resolved, active_file)
                {
                    scan_source_headings(root, &resolved, &child_src, active_file, depth + 1, visited, out);
                }
                i = arg_e + 1;
                continue;
            }
        }
        if let Some(level) = heading_level_for_cmd(name) {
            let mut pos = name_end;
            let starred = if pos < bytes.len() && bytes[pos] == b'*' {
                pos += 1;
                true
            } else {
                false
            };
            pos = skip_ws_and_comments(source, pos);
            if pos < bytes.len()
                && bytes[pos] == b'['
                && let Some((_, opt_end)) = parse_delimited(source, pos, b'[', b']')
            {
                pos = skip_ws_and_comments(source, opt_end + 1);
            }
            if let Some((arg_s, arg_e)) = parse_delimited(source, pos, b'{', b'}') {
                let heading_end_offset = arg_e + 1;
                let title = clean_heading_title(&source[arg_s..arg_e]);
                let label = peek_following_label(source, heading_end_offset);
                if !title.is_empty() {
                    out.push(RawHeading {
                        level,
                        starred,
                        title,
                        relative_path: relative_path.to_owned(),
                        heading_end_offset,
                        label,
                    });
                }
                i = heading_end_offset;
                continue;
            }
        }
        i = name_end;
    }
}

fn build_section_tree(flat: Vec<RawHeading>) -> Vec<SectionNode> {
    if flat.is_empty() {
        return Vec::new();
    }
    let min_level = flat.iter().map(|h| h.level).min().unwrap_or(0);
    let mut counters = [0usize; 4];
    let mut roots: Vec<SectionNode> = Vec::new();
    for raw in flat {
        let rel_level = raw.level.saturating_sub(min_level);
        if rel_level > 2 {
            continue;
        }
        let number = if raw.starred {
            None
        } else {
            let idx = rel_level as usize;
            counters[idx] += 1;
            for c in &mut counters[idx + 1..] {
                *c = 0;
            }
            Some(counters[..=idx].iter().map(|n| n.to_string()).collect::<Vec<_>>().join("."))
        };
        let node = SectionNode {
            level: raw.level,
            title: raw.title,
            number,
            relative_path: raw.relative_path,
            heading_end_offset: raw.heading_end_offset,
            label: raw.label,
            children: Vec::new(),
        };
        match rel_level {
            0 => roots.push(node),
            1 => {
                if let Some(parent) = roots.last_mut() {
                    parent.children.push(node);
                } else {
                    roots.push(node);
                }
            }
            _ => {
                if let Some(parent) = roots.last_mut() {
                    if let Some(mid) = parent.children.last_mut() {
                        mid.children.push(node);
                    } else {
                        parent.children.push(node);
                    }
                } else {
                    roots.push(node);
                }
            }
        }
    }
    roots
}

pub fn parse_sections_in_single_source(relative_path: &str, source: &str) -> Vec<SectionNode> {
    let mut visited = HashSet::new();
    let mut flat = Vec::new();
    scan_source_headings(None, relative_path, source, None, 0, &mut visited, &mut flat);
    build_section_tree(flat)
}

pub fn collect_project_sections(root: &str, active_file: Option<(&str, &str)>) -> Vec<SectionNode> {
    let mut visited = HashSet::new();
    let mut flat = Vec::new();
    let main_tex = crate::project_fs::find_main_latex_file(root).ok().flatten();
    if let Some(main_rel) = main_tex {
        if let Some(src) = read_source(root, &main_rel, active_file) {
            scan_source_headings(Some(root), &main_rel, &src, active_file, 0, &mut visited, &mut flat);
        }
        if let Some((active_rel, active_text)) = active_file
            && !visited.contains(active_rel)
        {
            scan_source_headings(Some(root), active_rel, active_text, active_file, 0, &mut visited, &mut flat);
        }
    } else if let Ok(files) = crate::project_fs::list_latex_files(root) {
        for file in files {
            if let Some(src) = read_source(root, &file.relative_path, active_file) {
                scan_source_headings(Some(root), &file.relative_path, &src, active_file, 0, &mut visited, &mut flat);
            }
        }
    }
    build_section_tree(flat)
}

pub fn collect_all_labels_in_source(source: &str, out: &mut HashSet<String>) {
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
            let name_start = i + 1;
            if name_start < bytes.len() && bytes[name_start].is_ascii_alphabetic() {
                let mut name_end = name_start;
                while name_end < bytes.len() && bytes[name_end].is_ascii_alphabetic() {
                    name_end += 1;
                }
                if &source[name_start..name_end] == "label" {
                    let brace = skip_ws_and_comments(source, name_end);
                    if let Some((arg_s, arg_e)) = parse_delimited(source, brace, b'{', b'}') {
                        let key = source[arg_s..arg_e].trim();
                        if !key.is_empty() {
                            out.insert(key.to_owned());
                        }
                        i = arg_e + 1;
                        continue;
                    }
                }
                i = name_end;
                continue;
            }
            i = (i + 2).min(bytes.len());
            continue;
        }
        i += 1;
    }
}

pub fn collect_all_labels(root: &str, active_file: Option<(&str, &str)>) -> HashSet<String> {
    let mut labels = HashSet::new();
    if let Ok(files) = crate::project_fs::list_latex_files(root) {
        for file in files {
            if let Some(src) = read_source(root, &file.relative_path, active_file) {
                collect_all_labels_in_source(&src, &mut labels);
            }
        }
    }
    labels
}

fn fold_diacritic(ch: char) -> char {
    match ch {
        'á' | 'à' | 'â' | 'ã' | 'ä' | 'Á' | 'À' | 'Â' | 'Ã' | 'Ä' => 'a',
        'é' | 'è' | 'ê' | 'ë' | 'É' | 'È' | 'Ê' | 'Ë' => 'e',
        'í' | 'ì' | 'î' | 'ï' | 'Í' | 'Ì' | 'Î' | 'Ï' => 'i',
        'ó' | 'ò' | 'ô' | 'õ' | 'ö' | 'Ó' | 'Ò' | 'Ô' | 'Õ' | 'Ö' => 'o',
        'ú' | 'ù' | 'û' | 'ü' | 'Ú' | 'Ù' | 'Û' | 'Ü' => 'u',
        'ç' | 'Ç' => 'c',
        'ñ' | 'Ñ' => 'n',
        other => other,
    }
}

pub fn slugify_label(level: u8, title: &str, existing: &HashSet<String>) -> String {
    let prefix = match level {
        0 => "chap:",
        1 => "sec:",
        2 => "subsec:",
        _ => "subsubsec:",
    };
    let mut slug = String::new();
    let mut last_dash = false;
    for raw in title.chars() {
        let ch = fold_diacritic(raw).to_ascii_lowercase();
        if ch.is_ascii_alphanumeric() {
            slug.push(ch);
            last_dash = false;
        } else if !last_dash && !slug.is_empty() {
            slug.push('-');
            last_dash = true;
        }
        if slug.len() >= 32 {
            break;
        }
    }
    while slug.ends_with('-') {
        slug.pop();
    }
    if slug.is_empty() {
        slug.push_str("section");
    }
    let base = format!("{prefix}{slug}");
    if !existing.contains(&base) {
        return base;
    }
    let mut n = 2usize;
    loop {
        let candidate = format!("{base}-{n}");
        if !existing.contains(&candidate) {
            return candidate;
        }
        n += 1;
    }
}

pub fn label_insertion_text(label: &str) -> String {
    format!("\n\\label{{{label}}}")
}

pub fn format_aside_ref(source: &str, insert_at: usize, label: &str) -> String {
    let at = insert_at.min(source.len());
    let prev = source[..at].chars().next_back();
    match prev {
        None => format!("\\ref{{{label}}}"),
        Some(ch) if ch.is_whitespace() || matches!(ch, '~' | '(' | '[') => format!("\\ref{{{label}}}"),
        Some(_) => format!("~\\ref{{{label}}}"),
    }
}

pub fn node_contains_label(node: &SectionNode, label: &str) -> bool {
    if node.label.as_deref() == Some(label) {
        return true;
    }
    node.children.iter().any(|child| node_contains_label(child, label))
}

pub fn choose_submenu_side(
    parent_left: f32,
    parent_right: f32,
    submenu_w: f32,
    gap: f32,
    window_w: f32,
    margin: f32,
    prefer_left: bool,
) -> SubmenuSide {
    let fits_left = parent_left - gap - submenu_w >= margin;
    let fits_right = parent_right + gap + submenu_w <= window_w - margin;
    if prefer_left {
        if fits_left {
            SubmenuSide::Left
        } else if fits_right {
            SubmenuSide::Right
        } else {
            let space_left = parent_left - margin;
            let space_right = (window_w - margin) - parent_right;
            if space_left >= space_right { SubmenuSide::Left } else { SubmenuSide::Right }
        }
    } else if fits_right {
        SubmenuSide::Right
    } else if fits_left {
        SubmenuSide::Left
    } else {
        let space_left = parent_left - margin;
        let space_right = (window_w - margin) - parent_right;
        if space_right >= space_left { SubmenuSide::Right } else { SubmenuSide::Left }
    }
}

#[derive(Clone, Copy, Debug)]
pub struct CascadeShiftInput {
    pub base_left: f32,
    pub base_right: f32,
    pub base_top: f32,
    pub open_submenus: usize,
    pub sub_w: f32,
    pub gap: f32,
    pub area_left: f32,
    pub area_top: f32,
    pub area_right: f32,
    pub area_bottom: f32,
    pub margin: f32,
    pub mouse: Option<(f32, f32)>,
    pub first_item_center_y: f32,
    pub submenu_h: f32,
}

#[allow(clippy::too_many_arguments)]
pub fn clamp_menu_origin(
    anchor_x: f32,
    anchor_y: f32,
    menu_w: f32,
    menu_h: f32,
    area_left: f32,
    area_top: f32,
    area_right: f32,
    area_bottom: f32,
    margin: f32,
) -> (f32, f32, bool) {
    let min_x = area_left + margin;
    let max_x = (area_right - margin - menu_w).max(min_x);
    let min_y = area_top + margin;
    let max_y = (area_bottom - margin - menu_h).max(min_y);
    let fits_above = anchor_y - menu_h >= min_y;
    let fits_below = anchor_y + menu_h <= area_bottom - margin;
    let spawned_above = if fits_above {
        true
    } else if fits_below {
        false
    } else {
        (anchor_y - min_y) >= (area_bottom - margin - anchor_y)
    };
    let preferred_y = if spawned_above { anchor_y - menu_h } else { anchor_y };
    (anchor_x.clamp(min_x, max_x), preferred_y.clamp(min_y, max_y), spawned_above)
}

pub fn compute_cascade_shift(input: CascadeShiftInput) -> (f32, f32) {
    let step = input.sub_w + input.gap;
    let chain_right = input.base_right + input.open_submenus as f32 * step;
    let max_right = input.area_right - input.margin;
    if input.open_submenus == 0 || chain_right <= max_right {
        return (0.0, 0.0);
    }
    let min_push = chain_right - max_right;
    let max_push = (input.base_left - (input.area_left + input.margin)).max(0.0);
    let newest_center_x = chain_right - input.sub_w * 0.5;
    let ideal_push = input.mouse.map_or(min_push, |(mx, _)| newest_center_x - mx);
    let push_x = ideal_push.max(min_push).clamp(0.0, max_push);
    let shift_y = if let Some((_, my)) = input.mouse {
        let min_y = input.area_top + input.margin;
        let max_y = (input.area_bottom - input.margin - input.submenu_h).max(min_y);
        let target_top = (my - input.first_item_center_y).clamp(min_y, max_y);
        target_top - input.base_top
    } else {
        0.0
    };
    (push_x, shift_y)
}

pub fn compute_stack_push_left(
    base_left: f32,
    base_right: f32,
    open_submenus: usize,
    submenu_w: f32,
    window_w: f32,
    margin: f32,
) -> f32 {
    let step = (submenu_w - 1.0).max(0.0);
    let chain_right = base_right + open_submenus as f32 * step;
    let overflow = (chain_right - (window_w - margin)).max(0.0);
    let max_push = (base_left - margin).max(0.0);
    overflow.min(max_push)
}

#[allow(clippy::too_many_arguments)]
pub fn submenu_origin(
    parent_left: f32,
    parent_right: f32,
    trigger_top: f32,
    submenu_w: f32,
    submenu_h: f32,
    gap: f32,
    window_w: f32,
    window_h: f32,
    margin: f32,
    side: SubmenuSide,
) -> (f32, f32) {
    let raw_x = match side {
        SubmenuSide::Left => parent_left - gap - submenu_w,
        SubmenuSide::Right => parent_right + gap,
    };
    let max_x = (window_w - margin - submenu_w).max(margin);
    let max_y = (window_h - margin - submenu_h).max(margin);
    (raw_x.clamp(margin, max_x), trigger_top.clamp(margin, max_y))
}

pub fn point_in_triangle(p: (f32, f32), a: (f32, f32), b: (f32, f32), c: (f32, f32)) -> bool {
    let sign = |p1: (f32, f32), p2: (f32, f32), p3: (f32, f32)| -> f32 {
        (p1.0 - p3.0) * (p2.1 - p3.1) - (p2.0 - p3.0) * (p1.1 - p3.1)
    };
    let d1 = sign(p, a, b);
    let d2 = sign(p, b, c);
    let d3 = sign(p, c, a);
    let has_neg = d1 < -1e-4 || d2 < -1e-4 || d3 < -1e-4;
    let has_pos = d1 > 1e-4 || d2 > 1e-4 || d3 > 1e-4;
    !(has_neg && has_pos)
}

pub fn is_in_aim_corridor(
    cursor: (f32, f32),
    anchor: (f32, f32),
    sub_left: f32,
    sub_top: f32,
    sub_right: f32,
    sub_bottom: f32,
    side: SubmenuSide,
) -> bool {
    let near_x = match side {
        SubmenuSide::Left => sub_right,
        SubmenuSide::Right => sub_left,
    };
    let moving_toward = match side {
        SubmenuSide::Left => cursor.0 <= anchor.0 + 4.0 && cursor.0 >= near_x - 4.0,
        SubmenuSide::Right => cursor.0 >= anchor.0 - 4.0 && cursor.0 <= near_x + 4.0,
    };
    if !moving_toward {
        return false;
    }
    let apex_x = match side {
        SubmenuSide::Left => anchor.0 + 6.0,
        SubmenuSide::Right => anchor.0 - 6.0,
    };
    let top_corner = (near_x, sub_top - 6.0);
    let bottom_corner = (near_x, sub_bottom + 6.0);
    point_in_triangle(cursor, (apex_x, anchor.1), top_corner, bottom_corner)
}

#[cfg(test)]
mod tests {
    use std::fs;

    use super::*;

    #[test]
    fn builds_three_level_hierarchy_with_labels_and_fallback_article_levels() {
        let book = r#"
\begin{document}
\chapter{Introdução}
\label{chap:intro}
\section{Contexto}
\subsection{Detalhes}
\label{subsec:det}
\subsubsection{Too Deep}
\chapter*{Appendix}
\section{First}
\end{document}
"#;
        let roots = parse_sections_in_single_source("book.tex", book);
        assert_eq!(roots.len(), 2);
        assert_eq!(roots[0].level, 0);
        assert_eq!(roots[0].number.as_deref(), Some("1"));
        assert_eq!(roots[0].title, "Introdução");
        assert_eq!(roots[0].label.as_deref(), Some("chap:intro"));
        assert_eq!(roots[0].children.len(), 1);
        assert_eq!(roots[0].children[0].number.as_deref(), Some("1.1"));
        assert_eq!(roots[0].children[0].label, None);
        assert_eq!(roots[0].children[0].children.len(), 1);
        assert_eq!(roots[0].children[0].children[0].number.as_deref(), Some("1.1.1"));
        assert_eq!(roots[0].children[0].children[0].label.as_deref(), Some("subsec:det"));
        assert_eq!(roots[1].number, None);
        assert_eq!(roots[1].title, "Appendix");
        assert_eq!(roots[1].children.len(), 1);
        assert!(node_contains_label(&roots[0], "subsec:det"));
        assert!(!node_contains_label(&roots[1], "subsec:det"));

        let article = r#"
\begin{document}
\section{Alpha}
\subsection{Beta}
\subsubsection{Gamma}
\end{document}
"#;
        let art_roots = parse_sections_in_single_source("article.tex", article);
        assert_eq!(art_roots.len(), 1);
        assert_eq!(art_roots[0].level, 1);
        assert_eq!(art_roots[0].children[0].level, 2);
        assert_eq!(art_roots[0].children[0].children[0].level, 3);
        assert_eq!(art_roots[0].children[0].children[0].number.as_deref(), Some("1.1.1"));
    }

    #[test]
    fn collects_project_sections_in_include_order_with_live_override() {
        let root = std::env::temp_dir().join(format!("cowriter-sections-{}", std::process::id()));
        let _ = fs::remove_dir_all(&root);
        fs::create_dir_all(root.join("chapters")).unwrap();
        fs::write(
            root.join("main.tex"),
            "\\documentclass{report}\n\\begin{document}\n\\input{chapters/ch1}\n\\include{chapters/ch2}\n\\end{document}\n",
        )
        .unwrap();
        fs::write(root.join("chapters/ch1.tex"), "\\chapter{Disk One}\n\\section{Old Sec}\n").unwrap();
        fs::write(root.join("chapters/ch2.tex"), "\\chapter{Two}\n").unwrap();

        let root_str = root.to_str().unwrap();
        let live = "\\chapter{Live One}\n\\section{New Sec}\n\\label{sec:new}\n";
        let roots = collect_project_sections(root_str, Some(("chapters/ch1.tex", live)));
        assert_eq!(roots.len(), 2);
        assert_eq!(roots[0].title, "Live One");
        assert_eq!(roots[0].number.as_deref(), Some("1"));
        assert_eq!(roots[0].children[0].title, "New Sec");
        assert_eq!(roots[0].children[0].label.as_deref(), Some("sec:new"));
        assert_eq!(roots[1].title, "Two");
        assert_eq!(roots[1].number.as_deref(), Some("2"));

        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn slugifies_deduplicates_labels_and_formats_aside_refs() {
        let mut existing = HashSet::new();
        let first = slugify_label(0, "Introdução & Visão Geral!", &existing);
        assert_eq!(first, "chap:introducao-visao-geral");
        existing.insert(first.clone());
        let second = slugify_label(0, "Introdução & Visão Geral!", &existing);
        assert_eq!(second, "chap:introducao-visao-geral-2");
        assert_eq!(slugify_label(2, "!!!", &existing), "subsec:section");

        assert_eq!(format_aside_ref("See section", 11, "sec:a"), "~\\ref{sec:a}");
        assert_eq!(format_aside_ref("See ", 4, "sec:a"), "\\ref{sec:a}");
        assert_eq!(format_aside_ref("See (", 5, "sec:a"), "\\ref{sec:a}");
        assert_eq!(format_aside_ref("", 0, "sec:a"), "\\ref{sec:a}");
    }

    #[test]
    fn chooses_submenu_side_and_flips_near_edges() {
        assert_eq!(choose_submenu_side(600.0, 800.0, 240.0, 8.0, 1280.0, 12.0, true), SubmenuSide::Left);
        assert_eq!(choose_submenu_side(100.0, 300.0, 240.0, 8.0, 1280.0, 12.0, true), SubmenuSide::Right);
        assert_eq!(choose_submenu_side(600.0, 800.0, 240.0, 8.0, 1280.0, 12.0, false), SubmenuSide::Right);
        assert_eq!(choose_submenu_side(900.0, 1180.0, 240.0, 8.0, 1280.0, 12.0, false), SubmenuSide::Left);
    }

    #[test]
    fn aim_corridor_covers_diagonal_shortcut_to_last_item_and_rejects_away_motion() {
        assert!(is_in_aim_corridor((520.0, 290.0), (600.0, 150.0), 250.0, 140.0, 490.0, 420.0, SubmenuSide::Left));
        assert!(!is_in_aim_corridor((595.0, 350.0), (600.0, 150.0), 250.0, 140.0, 490.0, 420.0, SubmenuSide::Left));
        assert!(!is_in_aim_corridor((650.0, 200.0), (600.0, 150.0), 250.0, 140.0, 490.0, 420.0, SubmenuSide::Left));

        assert!(is_in_aim_corridor((560.0, 290.0), (490.0, 150.0), 600.0, 140.0, 840.0, 420.0, SubmenuSide::Right));
        assert!(!is_in_aim_corridor((495.0, 350.0), (490.0, 150.0), 600.0, 140.0, 840.0, 420.0, SubmenuSide::Right));
        assert!(!is_in_aim_corridor((440.0, 200.0), (490.0, 150.0), 600.0, 140.0, 840.0, 420.0, SubmenuSide::Right));
    }

    #[test]
    fn registry_updates_incrementally_on_edit_and_delete() {
        let root = std::env::temp_dir().join(format!("cowriter-reg-{}", std::process::id()));
        let _ = fs::remove_dir_all(&root);
        fs::create_dir_all(root.join("chapters")).unwrap();
        fs::write(
            root.join("main.tex"),
            "\\documentclass{report}\n\\begin{document}\n\\input{chapters/ch1}\n\\include{chapters/ch2}\n\\end{document}\n",
        )
        .unwrap();
        fs::write(root.join("chapters/ch1.tex"), "\\chapter{One}\n\\label{chap:one}\n\\section{Intro}\n").unwrap();
        fs::write(root.join("chapters/ch2.tex"), "\\chapter{Two}\n").unwrap();

        let mut reg = SectionRegistry::from_project(root.to_str().unwrap());
        assert_eq!(reg.sections().len(), 2);
        assert_eq!(reg.sections()[0].children.len(), 1);
        assert!(reg.all_labels().contains("chap:one"));

        assert!(
            !reg.update_file("chapters/ch1.tex", "\\chapter{One}\n\\label{chap:one}\n\\section{Intro}\nJust prose.\n")
        );
        assert!(reg.update_file(
            "chapters/ch1.tex",
            "\\chapter{One}\n\\label{chap:one}\n\\section{Intro}\n\\subsection{Added}\n\\label{subsec:added}\n",
        ));
        assert_eq!(reg.sections()[0].children[0].children.len(), 1);
        assert_eq!(reg.sections()[0].children[0].children[0].title, "Added");
        assert!(reg.all_labels().contains("subsec:added"));

        reg.remove_path("chapters/ch2.tex");
        assert_eq!(reg.sections().len(), 1);

        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn compute_stack_push_left_shifts_when_levels_exceed_right_edge() {
        assert_eq!(compute_stack_push_left(200.0, 500.0, 1, 220.0, 1280.0, 12.0), 0.0);
        assert_eq!(compute_stack_push_left(500.0, 800.0, 2, 220.0, 1200.0, 12.0), 50.0);
        assert_eq!(compute_stack_push_left(80.0, 400.0, 5, 220.0, 1000.0, 12.0), 68.0);
    }

    #[test]
    fn clamp_menu_origin_stays_inside_editor_bounds_and_away_from_feedback() {
        let (x, y, above) = clamp_menu_origin(850.0, 500.0, 260.0, 300.0, 0.0, 0.0, 900.0, 700.0, 12.0);
        assert_eq!(x, 628.0);
        assert_eq!(y, 200.0);
        assert!(above);

        let (x2, y2, above2) = clamp_menu_origin(-10.0, 100.0, 260.0, 300.0, 0.0, 0.0, 900.0, 700.0, 12.0);
        assert_eq!(x2, 12.0);
        assert_eq!(y2, 100.0);
        assert!(!above2);
    }

    #[test]
    fn compute_cascade_shift_centers_first_item_under_mouse_on_overflow_and_respects_feedback_edge() {
        let no_overflow = compute_cascade_shift(CascadeShiftInput {
            base_left: 100.0,
            base_right: 364.0,
            base_top: 200.0,
            open_submenus: 1,
            sub_w: 240.0,
            gap: 3.0,
            area_left: 0.0,
            area_top: 0.0,
            area_right: 900.0,
            area_bottom: 700.0,
            margin: 12.0,
            mouse: Some((350.0, 220.0)),
            first_item_center_y: 55.0,
            submenu_h: 220.0,
        });
        assert_eq!(no_overflow, (0.0, 0.0));

        let centered = compute_cascade_shift(CascadeShiftInput {
            base_left: 420.0,
            base_right: 684.0,
            base_top: 200.0,
            open_submenus: 1,
            sub_w: 240.0,
            gap: 3.0,
            area_left: 0.0,
            area_top: 0.0,
            area_right: 900.0,
            area_bottom: 700.0,
            margin: 12.0,
            mouse: Some((660.0, 240.0)),
            first_item_center_y: 55.0,
            submenu_h: 220.0,
        });
        let chain_right = 684.0 + 243.0;
        let newest_center_x = chain_right - centered.0 - 120.0;
        assert!((newest_center_x - 660.0).abs() < 1e-4);
        assert!((200.0 + centered.1 + 55.0 - 240.0).abs() < 1e-4);
        assert!(chain_right - centered.0 <= 888.0);

        let clamped = compute_cascade_shift(CascadeShiftInput {
            base_left: 420.0,
            base_right: 684.0,
            base_top: 200.0,
            open_submenus: 1,
            sub_w: 240.0,
            gap: 3.0,
            area_left: 0.0,
            area_top: 0.0,
            area_right: 900.0,
            area_bottom: 700.0,
            margin: 12.0,
            mouse: Some((890.0, 240.0)),
            first_item_center_y: 55.0,
            submenu_h: 220.0,
        });
        assert!(chain_right - clamped.0 <= 888.0 + 1e-4);

        let overlap_fit = compute_cascade_shift(CascadeShiftInput {
            base_left: 100.0,
            base_right: 380.0,
            base_top: 200.0,
            open_submenus: 2,
            sub_w: 256.0,
            gap: -10.0,
            area_left: 0.0,
            area_top: 0.0,
            area_right: 900.0,
            area_bottom: 700.0,
            margin: 12.0,
            mouse: None,
            first_item_center_y: 63.0,
            submenu_h: 220.0,
        });
        assert_eq!(overlap_fit, (0.0, 0.0));

        let overlap_kbd = compute_cascade_shift(CascadeShiftInput {
            base_left: 350.0,
            base_right: 630.0,
            base_top: 200.0,
            open_submenus: 2,
            sub_w: 256.0,
            gap: -10.0,
            area_left: 0.0,
            area_top: 0.0,
            area_right: 900.0,
            area_bottom: 700.0,
            margin: 12.0,
            mouse: None,
            first_item_center_y: 63.0,
            submenu_h: 220.0,
        });
        let expected_chain_right = 630.0 + 2.0 * 246.0;
        assert!((overlap_kbd.0 - (expected_chain_right - 888.0)).abs() < 1e-4);
        assert_eq!(overlap_kbd.1, 0.0);
    }
}
