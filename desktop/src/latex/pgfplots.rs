use std::collections::HashMap;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LineDash {
    Solid,
    Dashed,
    Dotted,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LegendAnchor {
    NorthEast,
    NorthWest,
    SouthEast,
    SouthWest,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct PlotColor {
    pub r: f32,
    pub g: f32,
    pub b: f32,
    pub a: f32,
}

impl PlotColor {
    pub const fn rgb(r: f32, g: f32, b: f32) -> Self {
        Self { r, g, b, a: 1.0 }
    }

    pub fn mix(self, other: Self, weight_self: f32) -> Self {
        let w = weight_self.clamp(0.0, 1.0);
        let o = 1.0 - w;
        Self { r: self.r * w + other.r * o, g: self.g * w + other.g * o, b: self.b * w + other.b * o, a: 1.0 }
    }
}

#[derive(Clone, Debug, PartialEq)]
pub struct PlotSeries {
    pub points: Vec<(f64, f64)>,
    pub color: PlotColor,
    pub dash: LineDash,
    pub stroke_width: f32,
    pub legend: Option<String>,
    pub forget_plot: bool,
    pub mark: bool,
}

#[derive(Clone, Debug, PartialEq)]
pub struct PgfPlot {
    pub title: Option<String>,
    pub xlabel: Option<String>,
    pub ylabel: Option<String>,
    pub xmin: Option<f64>,
    pub xmax: Option<f64>,
    pub ymin: Option<f64>,
    pub ymax: Option<f64>,
    pub xticks: Vec<f64>,
    pub yticks: Vec<f64>,
    pub grid: bool,
    pub grid_dashed: bool,
    pub legend_anchor: LegendAnchor,
    pub height_px: f32,
    pub series: Vec<PlotSeries>,
}

impl Default for PgfPlot {
    fn default() -> Self {
        Self {
            title: None,
            xlabel: None,
            ylabel: None,
            xmin: None,
            xmax: None,
            ymin: None,
            ymax: None,
            xticks: Vec::new(),
            yticks: Vec::new(),
            grid: false,
            grid_dashed: false,
            legend_anchor: LegendAnchor::NorthEast,
            height_px: 220.0,
            series: Vec::new(),
        }
    }
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct PgfStyleMap {
    pub styles: HashMap<String, String>,
    pub defaults: String,
}

const DEFAULT_PALETTE: &[PlotColor] = &[
    PlotColor::rgb(0.12, 0.36, 0.78),
    PlotColor::rgb(0.82, 0.19, 0.19),
    PlotColor::rgb(0.08, 0.56, 0.48),
    PlotColor::rgb(0.88, 0.46, 0.08),
    PlotColor::rgb(0.49, 0.24, 0.72),
    PlotColor::rgb(0.45, 0.48, 0.52),
];

fn strip_comments(source: &str) -> String {
    let mut out = String::with_capacity(source.len());
    for line in source.split_inclusive('\n') {
        let bytes = line.as_bytes();
        let mut i = 0;
        let mut cut = bytes.len();
        while i < bytes.len() {
            if bytes[i] == b'\\' && i + 1 < bytes.len() {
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
        if cut < bytes.len() && line.ends_with('\n') {
            out.push('\n');
        }
    }
    out
}

fn match_delim(text: &str, open_pos: usize, open: u8, close: u8) -> Option<usize> {
    let bytes = text.as_bytes();
    if bytes.get(open_pos) != Some(&open) {
        return None;
    }
    let mut depth = 0usize;
    let mut i = open_pos;
    while i < bytes.len() {
        if bytes[i] == b'\\' && i + 1 < bytes.len() {
            i += 2;
            continue;
        }
        if bytes[i] == open {
            depth += 1;
        } else if bytes[i] == close {
            depth -= 1;
            if depth == 0 {
                return Some(i);
            }
        }
        i += 1;
    }
    None
}

fn split_top_level_commas(text: &str) -> Vec<&str> {
    let bytes = text.as_bytes();
    let mut out = Vec::new();
    let mut start = 0usize;
    let mut brace = 0usize;
    let mut paren = 0usize;
    let mut bracket = 0usize;
    let mut i = 0usize;
    while i < bytes.len() {
        if bytes[i] == b'\\' && i + 1 < bytes.len() {
            i += 2;
            continue;
        }
        match bytes[i] {
            b'{' => brace += 1,
            b'}' => brace = brace.saturating_sub(1),
            b'(' => paren += 1,
            b')' => paren = paren.saturating_sub(1),
            b'[' => bracket += 1,
            b']' => bracket = bracket.saturating_sub(1),
            b',' if brace == 0 && paren == 0 && bracket == 0 => {
                let piece = text[start..i].trim();
                if !piece.is_empty() {
                    out.push(piece);
                }
                start = i + 1;
            }
            _ => {}
        }
        i += 1;
    }
    let tail = text[start..].trim();
    if !tail.is_empty() {
        out.push(tail);
    }
    out
}

fn split_key_value(entry: &str) -> Option<(&str, &str)> {
    let bytes = entry.as_bytes();
    let mut brace = 0usize;
    let mut paren = 0usize;
    let mut i = 0usize;
    while i < bytes.len() {
        if bytes[i] == b'\\' && i + 1 < bytes.len() {
            i += 2;
            continue;
        }
        match bytes[i] {
            b'{' => brace += 1,
            b'}' => brace = brace.saturating_sub(1),
            b'(' => paren += 1,
            b')' => paren = paren.saturating_sub(1),
            b'=' if brace == 0 && paren == 0 => {
                return Some((entry[..i].trim(), entry[i + 1..].trim()));
            }
            _ => {}
        }
        i += 1;
    }
    None
}

fn unwrap_braces(text: &str) -> &str {
    let t = text.trim();
    if t.starts_with('{')
        && t.ends_with('}')
        && let Some(close) = match_delim(t, 0, b'{', b'}')
        && close == t.len() - 1
    {
        return &t[1..close];
    }
    t
}

fn clean_tex_label(raw: &str) -> String {
    let inner = unwrap_braces(raw);
    let parsed = super::parser::parse_inline(inner, 0..inner.len());
    parsed.display.replace('\u{00A0}', " ").trim().to_owned()
}

pub fn extract_pgfplotsset_styles(source: &str) -> PgfStyleMap {
    let clean = strip_comments(source);
    let mut map = PgfStyleMap::default();
    let needle = "\\pgfplotsset";
    let mut search = 0usize;
    while let Some(rel) = clean[search..].find(needle) {
        let pos = search + rel;
        let mut after = pos + needle.len();
        if clean.as_bytes().get(after).is_some_and(u8::is_ascii_alphabetic) {
            search = after;
            continue;
        }
        while clean.as_bytes().get(after).is_some_and(u8::is_ascii_whitespace) {
            after += 1;
        }
        if let Some(close) = match_delim(&clean, after, b'{', b'}') {
            let body = &clean[after + 1..close];
            for entry in split_top_level_commas(body) {
                if let Some((key, val)) = split_key_value(entry) {
                    if let Some(name) = key.strip_suffix("/.style").or_else(|| key.strip_suffix("/.append style")) {
                        let style_name = name.trim();
                        let style_body = unwrap_braces(val);
                        if !style_name.is_empty() {
                            let slot = map.styles.entry(style_name.to_owned()).or_default();
                            if !slot.is_empty() {
                                slot.push_str(", ");
                            }
                            slot.push_str(style_body);
                        }
                    } else {
                        if !map.defaults.is_empty() {
                            map.defaults.push_str(", ");
                        }
                        map.defaults.push_str(entry);
                    }
                } else {
                    if !map.defaults.is_empty() {
                        map.defaults.push_str(", ");
                    }
                    map.defaults.push_str(entry);
                }
            }
            search = close + 1;
        } else {
            search = after;
        }
    }
    map
}

fn expand_options(raw: &str, styles: &PgfStyleMap, depth: usize, out: &mut Vec<String>) {
    if depth > 4 {
        return;
    }
    for entry in split_top_level_commas(raw) {
        if split_key_value(entry).is_some() {
            out.push(entry.to_owned());
        } else if let Some(expanded) = styles.styles.get(entry) {
            expand_options(expanded, styles, depth + 1, out);
        } else {
            out.push(entry.to_owned());
        }
    }
}

fn parse_dim_px(raw: &str, default_px: f32, pt_scale: f32, cm_scale: f32) -> f32 {
    let t = raw.trim().to_ascii_lowercase();
    let num_end = t.find(|c: char| !c.is_ascii_digit() && c != '.' && c != '-').unwrap_or(t.len());
    let Ok(val) = t[..num_end].parse::<f32>() else { return default_px };
    let unit = t[num_end..].trim();
    match unit {
        "cm" => val * cm_scale,
        "mm" => val * (cm_scale * 0.1),
        "in" => val * (cm_scale * 2.54),
        "pt" => val * pt_scale,
        "px" | "" => val,
        _ => default_px,
    }
}

fn parse_tick_list(raw: &str) -> Vec<f64> {
    let inner = unwrap_braces(raw);
    let parts: Vec<&str> = inner.split(',').map(str::trim).filter(|s| !s.is_empty()).collect();
    if parts.is_empty() {
        return Vec::new();
    }
    if let Some(dots_idx) = parts.iter().position(|&p| p == "...")
        && dots_idx >= 1
        && dots_idx + 1 < parts.len()
        && let Ok(end) = parts[dots_idx + 1].parse::<f64>()
        && let Ok(first) = parts[0].parse::<f64>()
    {
        let step = if dots_idx >= 2 {
            parts[dots_idx - 1].parse::<f64>().ok().zip(parts[dots_idx - 2].parse::<f64>().ok()).map(|(b, a)| b - a)
        } else {
            Some(1.0)
        }
        .unwrap_or(1.0);
        if step.abs() > 1e-12 && (end - first) / step >= 0.0 {
            let mut ticks = Vec::new();
            let mut cur = first;
            while ticks.len() < 64
                && ((step > 0.0 && cur <= end + step * 1e-6) || (step < 0.0 && cur >= end + step * 1e-6))
            {
                ticks.push(cur);
                cur += step;
            }
            return ticks;
        }
    }
    parts.into_iter().filter_map(|p| p.parse::<f64>().ok()).filter(|v| v.is_finite()).collect()
}

fn parse_legend_anchor(text: &str) -> Option<LegendAnchor> {
    let lower = text.to_ascii_lowercase();
    if lower.contains("south east") {
        return Some(LegendAnchor::SouthEast);
    }
    if lower.contains("south west") {
        return Some(LegendAnchor::SouthWest);
    }
    if lower.contains("north east") {
        return Some(LegendAnchor::NorthEast);
    }
    if lower.contains("north west") {
        return Some(LegendAnchor::NorthWest);
    }
    if let Some(at_pos) = lower.find("at={(")
        && let Some(close) = lower[at_pos + 5..].find(')')
    {
        let coords = &lower[at_pos + 5..at_pos + 5 + close];
        let mut iter = coords.split(',').map(|s| s.trim().parse::<f64>().ok());
        if let (Some(Some(x)), Some(Some(y))) = (iter.next(), iter.next()) {
            return Some(match (x >= 0.5, y >= 0.5) {
                (true, true) => LegendAnchor::NorthEast,
                (false, true) => LegendAnchor::NorthWest,
                (true, false) => LegendAnchor::SouthEast,
                (false, false) => LegendAnchor::SouthWest,
            });
        }
    }
    None
}

fn named_color(name: &str) -> Option<PlotColor> {
    match name.trim().to_ascii_lowercase().as_str() {
        "black" => Some(PlotColor::rgb(0.08, 0.08, 0.09)),
        "white" => Some(PlotColor::rgb(1.0, 1.0, 1.0)),
        "red" => Some(PlotColor::rgb(0.86, 0.16, 0.16)),
        "green" => Some(PlotColor::rgb(0.12, 0.60, 0.24)),
        "blue" => Some(PlotColor::rgb(0.12, 0.38, 0.85)),
        "cyan" => Some(PlotColor::rgb(0.05, 0.65, 0.80)),
        "magenta" => Some(PlotColor::rgb(0.82, 0.16, 0.64)),
        "yellow" => Some(PlotColor::rgb(0.92, 0.78, 0.12)),
        "orange" => Some(PlotColor::rgb(0.92, 0.48, 0.08)),
        "purple" => Some(PlotColor::rgb(0.55, 0.20, 0.72)),
        "violet" => Some(PlotColor::rgb(0.45, 0.24, 0.80)),
        "teal" => Some(PlotColor::rgb(0.05, 0.55, 0.55)),
        "brown" => Some(PlotColor::rgb(0.58, 0.34, 0.16)),
        "olive" => Some(PlotColor::rgb(0.48, 0.52, 0.14)),
        "gray" | "grey" => Some(PlotColor::rgb(0.50, 0.52, 0.55)),
        "darkgray" | "darkgrey" => Some(PlotColor::rgb(0.32, 0.34, 0.37)),
        "lightgray" | "lightgrey" => Some(PlotColor::rgb(0.75, 0.77, 0.80)),
        _ => None,
    }
}

pub fn parse_xcolor(token: &str) -> Option<PlotColor> {
    let t = token.trim();
    if t.is_empty() || t.contains('=') {
        return None;
    }
    let parts: Vec<&str> = t.split('!').map(str::trim).collect();
    if parts.len() == 1 {
        return named_color(parts[0]);
    }
    let mut color = named_color(parts[0])?;
    let mut i = 1;
    while i < parts.len() {
        let Ok(pct) = parts[i].parse::<f32>() else { return None };
        let mix_with = if i + 1 < parts.len() && parts[i + 1].parse::<f32>().is_err() {
            let c = named_color(parts[i + 1])?;
            i += 2;
            c
        } else {
            i += 1;
            PlotColor::rgb(1.0, 1.0, 1.0)
        };
        color = color.mix(mix_with, pct / 100.0);
    }
    Some(color)
}

fn parse_coordinates(raw: &str) -> Vec<(f64, f64)> {
    let mut points = Vec::new();
    let mut i = 0usize;
    let bytes = raw.as_bytes();
    while i < bytes.len() {
        if bytes[i] == b'('
            && let Some(close) = match_delim(raw, i, b'(', b')')
        {
            let pair = &raw[i + 1..close];
            let mut it = pair.split(',').map(|s| s.trim().parse::<f64>().ok());
            if let (Some(Some(x)), Some(Some(y))) = (it.next(), it.next())
                && x.is_finite()
                && y.is_finite()
            {
                points.push((x, y));
            }
            i = close + 1;
            continue;
        }
        i += 1;
    }
    points
}

fn find_uncommented_env(source: &str, name: &str, from: usize) -> Option<(usize, usize, usize)> {
    let begin_pat = format!("\\begin{{{name}}}");
    let end_pat = format!("\\end{{{name}}}");
    let rel = source[from..].find(&begin_pat)?;
    let start = from + rel;
    let body_start = start + begin_pat.len();
    let end_rel = source[body_start..].find(&end_pat)?;
    let body_end = body_start + end_rel;
    Some((body_start, body_end, body_end + end_pat.len()))
}

fn parse_single_axis(body: &str, styles: &PgfStyleMap) -> Option<PgfPlot> {
    let mut plot = PgfPlot::default();
    let mut default_stroke = 1.6f32;
    let mut pos = 0usize;
    while body.as_bytes().get(pos).is_some_and(u8::is_ascii_whitespace) {
        pos += 1;
    }
    let mut expanded = Vec::new();
    if !styles.defaults.is_empty() {
        expand_options(&styles.defaults, styles, 0, &mut expanded);
    }
    if body.as_bytes().get(pos) == Some(&b'[')
        && let Some(close) = match_delim(body, pos, b'[', b']')
    {
        expand_options(&body[pos + 1..close], styles, 0, &mut expanded);
        pos = close + 1;
    }

    for entry in expanded {
        if let Some((key, val)) = split_key_value(&entry) {
            match key {
                "title" => {
                    let s = clean_tex_label(val);
                    if !s.is_empty() {
                        plot.title = Some(s);
                    }
                }
                "xlabel" => {
                    let s = clean_tex_label(val);
                    if !s.is_empty() {
                        plot.xlabel = Some(s);
                    }
                }
                "ylabel" => {
                    let s = clean_tex_label(val);
                    if !s.is_empty() {
                        plot.ylabel = Some(s);
                    }
                }
                "xmin" => plot.xmin = val.trim().parse().ok(),
                "xmax" => plot.xmax = val.trim().parse().ok(),
                "ymin" => plot.ymin = val.trim().parse().ok(),
                "ymax" => plot.ymax = val.trim().parse().ok(),
                "xtick" => plot.xticks = parse_tick_list(val),
                "ytick" => plot.yticks = parse_tick_list(val),
                "grid" => {
                    let v = val.trim().to_ascii_lowercase();
                    plot.grid = matches!(v.as_str(), "major" | "both" | "minor");
                }
                "grid style" => {
                    plot.grid_dashed = val.to_ascii_lowercase().contains("dashed");
                }
                "legend pos" | "legend style" => {
                    if let Some(anchor) = parse_legend_anchor(val) {
                        plot.legend_anchor = anchor;
                    }
                }
                "height" => {
                    plot.height_px = parse_dim_px(val, 220.0, 1.8, 58.0).clamp(190.0, 340.0);
                }
                "every axis plot/.append style" | "every axis plot/.style" => {
                    for sub in split_top_level_commas(unwrap_braces(val)) {
                        if let Some((sk, sv)) = split_key_value(sub)
                            && sk == "line width"
                        {
                            default_stroke = parse_dim_px(sv, default_stroke, 1.6, 45.0).clamp(1.0, 4.0);
                        }
                    }
                }
                _ => {}
            }
        }
    }

    let mut legends = Vec::new();
    let mut color_idx = 0usize;
    let rest = &body[pos..];
    let mut i = 0usize;
    while i < rest.len() {
        if rest[i..].starts_with("\\addplot") {
            let mut p = i + "\\addplot".len();
            if rest.as_bytes().get(p).is_some_and(u8::is_ascii_alphabetic) {
                i = p;
                continue;
            }
            if rest.as_bytes().get(p) == Some(&b'+') {
                p += 1;
            }
            let stmt_end = rest[p..].find(';').map_or(rest.len(), |n| p + n);
            let mut cursor = p;
            while cursor < stmt_end && rest.as_bytes()[cursor].is_ascii_whitespace() {
                cursor += 1;
            }
            let mut color = None;
            let mut dash = LineDash::Solid;
            let mut stroke_width = default_stroke;
            let mut forget_plot = false;
            let mut mark = false;
            if cursor < stmt_end
                && rest.as_bytes()[cursor] == b'['
                && let Some(close) = match_delim(rest, cursor, b'[', b']')
                && close < stmt_end
            {
                for opt in split_top_level_commas(&rest[cursor + 1..close]) {
                    if let Some((ok, ov)) = split_key_value(opt) {
                        match ok {
                            "color" => color = parse_xcolor(ov),
                            "line width" => stroke_width = parse_dim_px(ov, stroke_width, 1.6, 45.0).clamp(0.8, 5.0),
                            "mark" => mark = ov.trim() != "none",
                            _ => {}
                        }
                    } else {
                        match opt.trim().to_ascii_lowercase().as_str() {
                            "solid" => dash = LineDash::Solid,
                            "dashed" | "densely dashed" | "loosely dashed" => dash = LineDash::Dashed,
                            "dotted" | "densely dotted" | "loosely dotted" => dash = LineDash::Dotted,
                            "ultra thin" => stroke_width = 0.8,
                            "very thin" => stroke_width = 1.0,
                            "thin" => stroke_width = 1.2,
                            "semithick" => stroke_width = 1.6,
                            "thick" => stroke_width = 2.1,
                            "very thick" => stroke_width = 2.6,
                            "ultra thick" => stroke_width = 3.2,
                            "forget plot" => forget_plot = true,
                            _ => {
                                if color.is_none() {
                                    color = parse_xcolor(opt);
                                }
                            }
                        }
                    }
                }
                cursor = close + 1;
            }
            let tail = &rest[cursor..stmt_end];
            if let Some(coord_kw) = tail.find("coordinates") {
                let mut open = coord_kw + "coordinates".len();
                while open < tail.len() && tail.as_bytes()[open].is_ascii_whitespace() {
                    open += 1;
                }
                if let Some(close) = match_delim(tail, open, b'{', b'}') {
                    let points = parse_coordinates(&tail[open + 1..close]);
                    if !points.is_empty() {
                        let resolved_color = color.unwrap_or_else(|| {
                            let c = DEFAULT_PALETTE[color_idx % DEFAULT_PALETTE.len()];
                            color_idx += 1;
                            c
                        });
                        if color.is_some() && !forget_plot {
                            color_idx += 1;
                        }
                        plot.series.push(PlotSeries {
                            points,
                            color: resolved_color,
                            dash,
                            stroke_width,
                            legend: None,
                            forget_plot,
                            mark,
                        });
                    }
                }
            }
            i = (stmt_end + 1).min(rest.len());
            continue;
        }
        if rest[i..].starts_with("\\addlegendentry") {
            let mut p = i + "\\addlegendentry".len();
            while p < rest.len() && rest.as_bytes()[p].is_ascii_whitespace() {
                p += 1;
            }
            if let Some(close) = match_delim(rest, p, b'{', b'}') {
                legends.push(clean_tex_label(&rest[p + 1..close]));
                i = close + 1;
                continue;
            }
        }
        if rest[i..].starts_with("\\legend") && !rest.as_bytes().get(i + 7).is_some_and(u8::is_ascii_alphabetic) {
            let mut p = i + "\\legend".len();
            while p < rest.len() && rest.as_bytes()[p].is_ascii_whitespace() {
                p += 1;
            }
            if let Some(close) = match_delim(rest, p, b'{', b'}') {
                for item in split_top_level_commas(&rest[p + 1..close]) {
                    legends.push(clean_tex_label(item));
                }
                i = close + 1;
                continue;
            }
        }
        let step = rest[i..].chars().next().map_or(1, char::len_utf8);
        i += step;
    }

    let mut legend_iter = legends.into_iter();
    for s in &mut plot.series {
        if !s.forget_plot {
            s.legend = legend_iter.next();
        }
    }

    (!plot.series.is_empty()).then_some(plot)
}

pub fn extract_plots(fragment: &str, styles: &PgfStyleMap) -> Vec<PgfPlot> {
    let clean = strip_comments(fragment);
    let mut plots = Vec::new();
    let mut from = 0usize;
    while let Some((body_start, body_end, env_end)) = find_uncommented_env(&clean, "axis", from) {
        if let Some(plot) = parse_single_axis(&clean[body_start..body_end], styles) {
            plots.push(plot);
        }
        from = env_end;
    }
    plots
}

fn nice_ticks(min: f64, max: f64, target_count: usize) -> Vec<f64> {
    let span = (max - min).abs();
    if span <= 1e-12 || !span.is_finite() {
        return vec![min];
    }
    let raw_step = span / target_count.max(2) as f64;
    let mag = 10f64.powf(raw_step.log10().floor());
    let norm = raw_step / mag;
    let nice = if norm <= 1.5 {
        1.0
    } else if norm <= 3.0 {
        2.0
    } else if norm <= 7.0 {
        5.0
    } else {
        10.0
    };
    let step = nice * mag;
    let first = (min / step - 1e-9).ceil() * step;
    let mut ticks = Vec::new();
    let mut cur = first;
    while cur <= max + step * 1e-6 && ticks.len() < 32 {
        ticks.push(if cur.abs() < step * 1e-9 { 0.0 } else { cur });
        cur += step;
    }
    ticks
}

pub struct PlotBounds {
    pub x: (f64, f64),
    pub y: (f64, f64),
    pub xticks: Vec<f64>,
    pub yticks: Vec<f64>,
}

pub fn resolved_bounds_and_ticks(plot: &PgfPlot) -> PlotBounds {
    let (mut data_xmin, mut data_xmax) = (f64::INFINITY, f64::NEG_INFINITY);
    let (mut data_ymin, mut data_ymax) = (f64::INFINITY, f64::NEG_INFINITY);
    for s in &plot.series {
        for &(x, y) in &s.points {
            data_xmin = data_xmin.min(x);
            data_xmax = data_xmax.max(x);
            data_ymin = data_ymin.min(y);
            data_ymax = data_ymax.max(y);
        }
    }
    if !data_xmin.is_finite() {
        return PlotBounds { x: (0.0, 1.0), y: (0.0, 1.0), xticks: vec![0.0, 1.0], yticks: vec![0.0, 1.0] };
    }
    let xmin = plot.xmin.unwrap_or(data_xmin);
    let mut xmax = plot.xmax.unwrap_or(data_xmax);
    if (xmax - xmin).abs() < 1e-12 {
        xmax = xmin + 1.0;
    }
    let ymin = plot.ymin.unwrap_or(data_ymin);
    let mut ymax = plot.ymax.unwrap_or(data_ymax);
    if (ymax - ymin).abs() < 1e-12 {
        ymax = ymin + 1.0;
    }
    let xticks = if !plot.xticks.is_empty() {
        plot.xticks.iter().copied().filter(|&v| v >= xmin - 1e-9 && v <= xmax + 1e-9).collect()
    } else {
        nice_ticks(xmin, xmax, 6)
    };
    let yticks = if !plot.yticks.is_empty() {
        plot.yticks.iter().copied().filter(|&v| v >= ymin - 1e-9 && v <= ymax + 1e-9).collect()
    } else {
        nice_ticks(ymin, ymax, 5)
    };
    PlotBounds { x: (xmin, xmax), y: (ymin, ymax), xticks, yticks }
}

pub fn format_tick(v: f64, step: f64) -> String {
    if (v - v.round()).abs() < 1e-6 && step >= 0.99 {
        return format!("{:.0}", v.round());
    }
    let decimals = if step >= 0.1 {
        1
    } else if step >= 0.01 {
        2
    } else if step >= 0.001 {
        3
    } else {
        4
    };
    let s = format!("{v:.decimals$}");
    if s.contains('.') { s.trim_end_matches('0').trim_end_matches('.').to_owned() } else { s }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_pgfplotsset_style_and_axis_series() {
        let src = r#"
\pgfplotsset{
    curvas/.style={
        width=0.88\textwidth,
        height=3.4cm,
        grid=major,
        grid style={dashed, gray!30},
        legend style={font=\footnotesize, at={(0.99,0.05)}, anchor=south east},
        xlabel={Época},
        xtick={1,2,...,15},
        xmin=0.5, xmax=15.5,
        every axis plot/.append style={line width=1pt},
    }
}
\begin{figure}[H]
\centering
\begin{tikzpicture}
\begin{axis}[curvas, ylabel={PR-AUC}, ymin=0.22, ymax=0.60]
    \addplot[blue!70!black, solid] coordinates {
        (1,0.2509)(2,0.3450)(3,0.3905)(4,0.4260)(5,0.4460)
    };
    \addlegendentry{Treino}
    \addplot[red!80!black, dashed] coordinates {
        (1,0.3713)(2,0.3307)(3,0.4260)(4,0.4433)(5,0.5016)
    };
    \addlegendentry{Validação}
    \addplot[gray!60, thick, dashed, forget plot] coordinates {(10.5,0.22)(10.5,0.60)};
    \addplot[orange!80!black, thick, solid, forget plot] coordinates {(5,0.22)(5,0.60)};
\end{axis}
\end{tikzpicture}
\caption{PR-AUC}
\end{figure}
"#;
        let styles = extract_pgfplotsset_styles(src);
        assert!(styles.styles.contains_key("curvas"));

        let plots = extract_plots(src, &styles);
        assert_eq!(plots.len(), 1);
        let p = &plots[0];
        assert_eq!(p.xlabel.as_deref(), Some("Época"));
        assert_eq!(p.ylabel.as_deref(), Some("PR-AUC"));
        assert_eq!(p.xmin, Some(0.5));
        assert_eq!(p.xmax, Some(15.5));
        assert_eq!(p.ymin, Some(0.22));
        assert_eq!(p.ymax, Some(0.60));
        assert_eq!(p.xticks.len(), 15);
        assert!(p.grid && p.grid_dashed);
        assert_eq!(p.legend_anchor, LegendAnchor::SouthEast);
        assert_eq!(p.series.len(), 4);
        assert_eq!(p.series[0].points.len(), 5);
        assert_eq!(p.series[0].dash, LineDash::Solid);
        assert_eq!(p.series[0].legend.as_deref(), Some("Treino"));
        assert_eq!(p.series[1].dash, LineDash::Dashed);
        assert_eq!(p.series[1].legend.as_deref(), Some("Validação"));
        assert!(p.series[2].forget_plot && p.series[2].legend.is_none());
        assert!(p.series[3].forget_plot && p.series[3].legend.is_none());
    }

    #[test]
    fn mixes_xcolor_expressions() {
        let dark_blue = parse_xcolor("blue!70!black").unwrap();
        assert!(dark_blue.b > dark_blue.r && dark_blue.b > 0.5 && dark_blue.b < 0.85);
        let light_gray = parse_xcolor("gray!60").unwrap();
        assert!(light_gray.r > 0.65 && (light_gray.r - light_gray.b).abs() < 0.05);
        let dark_red = parse_xcolor("red!80!black").unwrap();
        assert!(dark_red.r > dark_red.b && dark_red.r > 0.6);
        assert!(parse_xcolor("line width=1pt").is_none());
    }

    #[test]
    fn resolves_auto_bounds_and_ticks() {
        let plot = PgfPlot {
            series: vec![PlotSeries {
                points: vec![(0.0, 0.1), (10.0, 0.9)],
                color: DEFAULT_PALETTE[0],
                dash: LineDash::Solid,
                stroke_width: 1.5,
                legend: None,
                forget_plot: false,
                mark: false,
            }],
            ..PgfPlot::default()
        };
        let bounds = resolved_bounds_and_ticks(&plot);
        assert_eq!(bounds.x, (0.0, 10.0));
        assert!((bounds.y.0 - 0.1).abs() < 1e-6 && (bounds.y.1 - 0.9).abs() < 1e-6);
        assert!(bounds.xticks.len() >= 3);
        assert!(bounds.yticks.len() >= 3);
        assert_eq!(format_tick(5.0, 1.0), "5");
        assert_eq!(format_tick(0.4, 0.1), "0.4");
    }
}
