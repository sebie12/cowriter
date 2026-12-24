//! The Citations tab: every claim the project cites, grouped under its
//! source's `[n]`. Citations come from the Work tab's "Check sources" and
//! from importing the `\cite`s the project's LaTeX essay already makes. The
//! list loads with the project (the Work tab numbers new citations after it)
//! and again each time the tab opens.

use std::collections::HashSet;

use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    AnyElement, AppContext as _, Context, ElementId, FontWeight, InteractiveElement, IntoElement, ParentElement,
    StatefulInteractiveElement, Styled, Window, div,
};

use crate::api::{ApiError, Citation, CitationImport, CitationOrigin};
use crate::app::CowriterApp;
use crate::citations::{CitedSource, group_by_source};
use crate::sources::source_heading;
use crate::theme::{Palette, PaletteExt, RADIUS_LG, mono_font};
use crate::ui::FocusRing as _;
use crate::ui::{icon, r};
use crate::views::memories::error_box;
use crate::views::settings::{ButtonKind, button};
use crate::views::work::truncate;

#[derive(Default)]
pub struct CitationsState {
    project_id: Option<String>,
    pub citations: Vec<Citation>,
    loading: bool,
    error: Option<String>,
    importing: bool,
    /// The last essay import's outcome, until dismissed.
    import: Option<CitationImport>,
    /// Citations with a deletion on its way.
    pending: HashSet<i64>,
    confirming_delete: HashSet<i64>,
}

impl CitationsState {
    pub fn project_id(&self) -> Option<&str> {
        self.project_id.as_deref()
    }
}

fn error_text(error: &ApiError, fallback: &str) -> String {
    let text = error.to_string();
    if text.is_empty() { fallback.to_owned() } else { text }
}

fn summary(citations: &[Citation]) -> String {
    let sources = citations.iter().map(|c| c.document_id).collect::<HashSet<_>>().len();
    match (citations.len(), sources) {
        (0, _) => "No citations".into(),
        (1, _) => "1 citation".into(),
        (n, 1) => format!("{n} citations of 1 source"),
        (n, s) => format!("{n} citations of {s} sources"),
    }
}

impl CowriterApp {
    /// Loads the open project's citations: on opening the project and each time the tab opens.
    pub fn load_citations(&mut self, cx: &mut Context<Self>) {
        let Some(project_id) = self.selected.clone() else { return };
        let state = &mut self.citations;
        if state.project_id.as_deref() != Some(project_id.as_str()) {
            *state = CitationsState { project_id: Some(project_id.clone()), ..CitationsState::default() };
        }
        state.loading = true;
        let client = self.client.clone();
        let id = project_id.clone();
        let task = cx.background_spawn(async move { client.list_citations(&id) });
        cx.spawn(async move |this, cx| {
            let result = task.await;
            this.update(cx, |this, cx| {
                if this.citations.project_id.as_deref() != Some(project_id.as_str()) {
                    return;
                }
                this.citations.loading = false;
                match result {
                    Ok(citations) => {
                        this.citations.citations = citations;
                        this.citations.error = None;
                        this.renumber_source_issues();
                    }
                    Err(error) => this.citations.error = Some(error_text(&error, "Could not load citations.")),
                }
                cx.notify();
            })
            .ok();
        })
        .detach();
    }

    /// A citation the Work tab just saved.
    pub fn citation_added(&mut self, project_id: &str, citation: Citation) {
        if self.citations.project_id.as_deref() == Some(project_id) {
            self.citations.citations.push(citation);
            self.citations.citations.sort_by_key(|c| (c.number, c.id));
        }
        self.renumber_source_issues();
    }

    fn delete_citation(&mut self, id: i64, cx: &mut Context<Self>) {
        let Some(project_id) = self.citations.project_id.clone() else { return };
        self.citations.confirming_delete.remove(&id);
        self.citations.pending.insert(id);
        let client = self.client.clone();
        let pid = project_id.clone();
        let task = cx.background_spawn(async move { client.delete_citation(&pid, id) });
        cx.spawn(async move |this, cx| {
            let result = task.await;
            this.update(cx, |this, cx| {
                if this.citations.project_id.as_deref() != Some(project_id.as_str()) {
                    return;
                }
                this.citations.pending.remove(&id);
                match result {
                    Ok(()) => this.citations.citations.retain(|c| c.id != id),
                    Err(error) => this.citations.error = Some(error_text(&error, "Could not remove the citation.")),
                }
                cx.notify();
            })
            .ok();
        })
        .detach();
        cx.notify();
    }

    fn import_essay_citations(&mut self, cx: &mut Context<Self>) {
        let Some(project_id) = self.citations.project_id.clone() else { return };
        if self.citations.importing {
            return;
        }
        self.citations.importing = true;
        self.citations.error = None;
        let client = self.client.clone();
        let pid = project_id.clone();
        let task = cx.background_spawn(async move { client.import_essay_citations(&pid) });
        cx.spawn(async move |this, cx| {
            let result = task.await;
            this.update(cx, |this, cx| {
                if this.citations.project_id.as_deref() != Some(project_id.as_str()) {
                    return;
                }
                this.citations.importing = false;
                match result {
                    Ok(import) => {
                        this.citations.import = Some(import);
                        this.load_citations(cx);
                    }
                    Err(error) => {
                        this.citations.error = Some(error_text(&error, "Could not import the essay's citations."))
                    }
                }
                cx.notify();
            })
            .ok();
        })
        .detach();
        cx.notify();
    }

    pub fn render_citations(&mut self, _: &mut Window, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let state = &self.citations;
        let has_folder = self.selected_project().is_some_and(|p| p.path.is_some());
        let is_latex = self.sidebar.is_latex_project;
        let bib_file = if is_latex { self.active_latex_bib_file() } else { None };
        let importing = state.importing;

        let toolbar = div()
            .flex()
            .flex_wrap()
            .items_center()
            .gap(r(16.))
            .px(r(18.))
            .py(r(12.))
            .border_b_1()
            .border_color(palette.border_soft)
            .child(div().text_size(r(12.)).text_color(palette.text_3).child(summary(&state.citations)))
            .when_some(bib_file.clone(), |this, bib_path| {
                let open_path = bib_path.clone();
                this.child(
                    div()
                        .id("citations-bib-file")
                        .px(r(9.))
                        .py(r(3.))
                        .rounded_full()
                        .border_1()
                        .border_color(palette.border_soft)
                        .bg(palette.hover)
                        .flex()
                        .items_center()
                        .gap(r(5.))
                        .text_size(r(11.5))
                        .text_color(palette.text_2)
                        .cursor_pointer()
                        .hover(move |s| s.border_color(palette.border).text_color(palette.text))
                        .focus_ring()
                        .on_click(cx.listener(move |this, _, window, cx| {
                            this.active_view = crate::views::project_views::ProjectView::Work;
                            this.open_latex_file(open_path.clone(), window, cx);
                        }))
                        .child("References:")
                        .child(div().font_family(mono_font(cx)).child(bib_path)),
                )
            })
            .child(div().flex_1())
            .when(has_folder, |this| {
                this.child(
                    button(
                        "citations-import",
                        if importing { "Importing…" } else { "Import from essay" },
                        ButtonKind::Secondary,
                        importing,
                        &palette,
                    )
                    .when(!importing, |this| {
                        this.focus_ring().on_click(cx.listener(|this, _, _, cx| this.import_essay_citations(cx)))
                    }),
                )
            });

        let column = || div().w_full().max_w(r(760.)).mx_auto();
        let groups = group_by_source(&state.citations);
        let content: AnyElement = if state.loading && state.citations.is_empty() {
            column().text_size(r(13.)).text_color(palette.text_3).child("Loading citations…").into_any_element()
        } else if groups.is_empty() {
            div()
                .w(r(480.))
                .mx_auto()
                .pt(r(40.))
                .pb(r(80.))
                .flex()
                .flex_col()
                .items_center()
                .gap(r(6.))
                .text_center()
                .child(
                    div()
                        .text_size(r(17.))
                        .font_weight(FontWeight::MEDIUM)
                        .text_color(palette.text)
                        .child("No citations yet"),
                )
                .child(div().text_size(r(13.)).line_height(r(20.)).text_color(palette.text_3).child(if has_folder {
                    "In the Work tab, select Check sources to find the claims your sources back up, then cite them. \
                     Import from essay adds the citations your LaTeX essay already makes."
                } else {
                    "In the Work tab, select Check sources to find the claims your sources back up, then cite them."
                }))
                .into_any_element()
        } else {
            column()
                .flex()
                .flex_col()
                .gap(r(12.))
                .children(groups.iter().map(|group| self.render_cited_source(group, &palette, cx)))
                .child(div().pt(r(4.)).text_size(r(11.5)).line_height(r(17.)).text_color(palette.text_3).child(
                    if is_latex {
                        "Removing a citation here doesn't remove \\cite{...} from your .tex files or entries from the .bib file, and numbers are never reused."
                    } else {
                        "Removing a citation here doesn't change the [n] already in your draft, and numbers are never reused."
                    },
                ))
                .into_any_element()
        };

        div()
            .flex_1()
            .min_h_0()
            .flex()
            .flex_col()
            .child(toolbar)
            .when_some(self.citations.error.clone(), |this, error| {
                this.child(div().mx(r(18.)).mt(r(10.)).child(error_box(error, &palette)))
            })
            .when_some(self.citations.import.clone(), |this, import| {
                this.child(div().mx(r(18.)).mt(r(10.)).child(self.render_import_result(&import, &palette, cx)))
            })
            .child(
                div()
                    .id("citations-scroll")
                    .flex_1()
                    .min_h_0()
                    .overflow_y_scroll()
                    .px(r(18.))
                    .pt(r(16.))
                    .pb(r(24.))
                    .child(content),
            )
            .into_any_element()
    }

    fn render_import_result(&self, import: &CitationImport, palette: &Palette, cx: &mut Context<Self>) -> AnyElement {
        let palette = *palette;
        let mut lines = vec![match (import.imported, import.already_imported) {
            (0, 0) if import.unmatched.is_empty() => format!("{} cites no sources.", import.essay_file),
            (0, _) if import.unmatched.is_empty() => {
                format!("Everything {} cites is already here.", import.essay_file)
            }
            (n, _) => {
                format!("Imported {n} {} from {}.", if n == 1 { "citation" } else { "citations" }, import.essay_file)
            }
        }];
        if !import.unmatched.is_empty() {
            lines.push("Not linked to a source yet:".into());
        }
        div()
            .px(r(12.))
            .py(r(10.))
            .rounded(r(8.))
            .border_1()
            .border_color(palette.border_soft)
            .bg(palette.elevated)
            .flex()
            .items_start()
            .gap(r(10.))
            .child(
                div()
                    .flex_1()
                    .min_w_0()
                    .flex()
                    .flex_col()
                    .gap(r(4.))
                    .text_size(r(12.))
                    .line_height(r(18.))
                    .text_color(palette.text_2)
                    .children(lines.into_iter().map(|line| div().child(line)))
                    .children(import.unmatched.iter().map(|cite| {
                        let why = if cite.in_bibliography {
                            "upload this source in the Documents tab to link it"
                        } else {
                            "not found in the essay's .bib files"
                        };
                        div()
                            .flex()
                            .flex_wrap()
                            .gap(r(6.))
                            .pl(r(10.))
                            .child(
                                div()
                                    .font_family(mono_font(cx))
                                    .text_size(r(11.))
                                    .text_color(palette.text)
                                    .child(cite.key.clone()),
                            )
                            .when_some(cite.title.clone(), |this, title| this.child(div().child(truncate(&title, 90))))
                            .child(div().text_color(palette.text_3).child(format!("({why})")))
                    })),
            )
            .child(
                div()
                    .id("citations-import-dismiss")
                    .p(r(3.))
                    .rounded(r(5.))
                    .cursor_pointer()
                    .hover(move |s| s.bg(palette.hover))
                    .focus_ring()
                    .on_click(cx.listener(|this, _, _, cx| {
                        this.citations.import = None;
                        cx.notify();
                    }))
                    .child(icon("close").size(12.).color(palette.text_3)),
            )
            .into_any_element()
    }

    fn render_cited_source(&self, group: &CitedSource, palette: &Palette, cx: &mut Context<Self>) -> AnyElement {
        let palette = *palette;
        let document = self.docs.documents.iter().find(|d| d.id == group.document_id);
        let (lead, title) =
            document.map(source_heading).unwrap_or_else(|| (format!("Source {}", group.document_id), None));
        let document_id = group.document_id;
        let header = div()
            .flex()
            .items_start()
            .gap(r(10.))
            .child(
                div()
                    .flex_none()
                    .min_w(r(30.))
                    .px(r(5.))
                    .py(r(1.))
                    .rounded(r(5.))
                    .bg(palette.source.background)
                    .text_color(palette.source.ink)
                    .font_family(mono_font(cx))
                    .text_size(r(12.))
                    .font_weight(FontWeight::BOLD)
                    .text_center()
                    .child(format!("[{}]", group.number)),
            )
            .child(
                div()
                    .flex_1()
                    .min_w_0()
                    .flex()
                    .flex_col()
                    .gap(r(2.))
                    .child(
                        div().text_size(r(13.5)).font_weight(FontWeight::SEMIBOLD).text_color(palette.text).child(lead),
                    )
                    .when_some(title, |this, title| {
                        this.child(div().text_size(r(12.)).text_color(palette.text_2).child(title))
                    }),
            )
            .when(document.is_some(), |this| {
                this.child(
                    button(
                        ElementId::Name(format!("citation-open-{document_id}").into()),
                        "Open source",
                        ButtonKind::Secondary,
                        false,
                        &palette,
                    )
                    .focus_ring()
                    .on_click(cx.listener(move |this, _, window, cx| this.open_source(document_id, None, window, cx))),
                )
            });

        div()
            .px(r(14.))
            .py(r(12.))
            .rounded(r(RADIUS_LG))
            .border_1()
            .border_color(palette.border_soft)
            .bg(palette.elevated)
            .flex()
            .flex_col()
            .gap(r(10.))
            .child(header)
            .children(group.citations.iter().map(|citation| self.render_citation(citation, &palette, cx)))
            .into_any_element()
    }

    fn render_citation(&self, citation: &Citation, palette: &Palette, cx: &mut Context<Self>) -> AnyElement {
        let palette = *palette;
        let id = citation.id;
        let pending = self.citations.pending.contains(&id);
        let confirming = self.citations.confirming_delete.contains(&id);
        let name = |part: &str| ElementId::Name(format!("citation-{part}-{id}").into());
        let origin = match citation.origin {
            CitationOrigin::Draft => "From your draft".to_owned(),
            CitationOrigin::Essay => match &citation.cite_key {
                // A LaTeX \cite key, or how a Word essay cites it ("[3]", "boylan2024").
                Some(key) => format!("From your essay · {key}"),
                None => "From your essay".to_owned(),
            },
        };
        let meta = match citation.page {
            Some(page) => format!("{origin} · page {page}"),
            None => origin,
        };
        div()
            .ml(r(40.))
            .pt(r(10.))
            .border_t_1()
            .border_color(palette.border_soft)
            .flex()
            .flex_col()
            .gap(r(5.))
            .when(pending, |this| this.opacity(0.5))
            .child(
                div()
                    .text_size(r(13.))
                    .line_height(r(20.))
                    .text_color(palette.text)
                    .child(format!("“{}”", truncate(&citation.claim, 400))),
            )
            .when_some(citation.passage.clone(), |this, passage| {
                this.child(
                    div()
                        .pl(r(10.))
                        .border_l_2()
                        .border_color(palette.border)
                        .text_size(r(12.))
                        .line_height(r(18.))
                        .text_color(palette.text_2)
                        .child(truncate(&passage, 320)),
                )
            })
            .child(
                div()
                    .flex()
                    .flex_wrap()
                    .items_center()
                    .gap(r(8.))
                    .child(div().mr_auto().text_size(r(11.)).text_color(palette.text_3).child(meta))
                    .map(|this| {
                        if confirming {
                            this.child(
                                div().text_size(r(12.)).text_color(palette.danger).child("Remove this citation?"),
                            )
                            .child(
                                button(name("keep"), "Keep", ButtonKind::Secondary, false, &palette)
                                    .focus_ring()
                                    .on_click(cx.listener(move |this, _, _, cx| {
                                        this.citations.confirming_delete.remove(&id);
                                        cx.notify();
                                    })),
                            )
                            .child(
                                button(name("delete"), "Remove", ButtonKind::Danger, false, &palette)
                                    .focus_ring()
                                    .on_click(cx.listener(move |this, _, _, cx| this.delete_citation(id, cx))),
                            )
                        } else {
                            this.child(
                                button(name("ask-delete"), "Remove", ButtonKind::Secondary, pending, &palette).when(
                                    !pending,
                                    |this| {
                                        this.focus_ring().on_click(cx.listener(move |this, _, _, cx| {
                                            this.citations.confirming_delete.insert(id);
                                            cx.notify();
                                        }))
                                    },
                                ),
                            )
                        }
                    }),
            )
            .into_any_element()
    }
}
