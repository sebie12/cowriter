//! Citations in the draft: where `[n]` goes after a claim, and how the
//! Citations tab groups a project's citations by source.

use std::collections::HashMap;

use crate::api::{Citation, ProofreadIssue, Verdict};

const CLOSING_PUNCTUATION: [char; 6] = ['.', ',', ';', ':', '!', '?'];

/// Where to put the citation for a claim whose text is `quote`: how many
/// bytes before the end of the quote, and the text to insert. The mark goes
/// before closing punctuation (`claim [1].`), with one space before it.
pub fn citation_insertion(quote: &str, number: i64) -> (usize, String) {
    let body = quote.trim_end_matches(CLOSING_PUNCTUATION);
    let back = quote.len() - body.len();
    let mark = if body.ends_with(char::is_whitespace) { format!("[{number}]") } else { format!(" [{number}]") };
    (back, mark)
}

/// A source's citations under its number, in number order.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct CitedSource {
    pub number: i64,
    pub document_id: i64,
    pub citations: Vec<Citation>,
}

pub fn group_by_source(citations: &[Citation]) -> Vec<CitedSource> {
    let mut groups: Vec<CitedSource> = Vec::new();
    for citation in citations {
        match groups.iter_mut().find(|group| group.document_id == citation.document_id) {
            Some(group) => group.citations.push(citation.clone()),
            None => groups.push(CitedSource {
                number: citation.number,
                document_id: citation.document_id,
                citations: vec![citation.clone()],
            }),
        }
    }
    groups.sort_by_key(|group| group.number);
    groups
}

/// Gives the Work tab's supported claims the numbers they'd be cited with:
/// a source already cited keeps its number, the others take the next free
/// ones in the order they appear in `issues`. The server decides the real
/// number on citing; this keeps the cards' "Cite as [n]" in step with it.
pub fn renumber(issues: &mut [ProofreadIssue], citations: &[Citation]) {
    let mut numbers: HashMap<i64, i64> = HashMap::new();
    for citation in citations {
        numbers.entry(citation.document_id).or_insert(citation.number);
    }
    let mut next = citations.iter().map(|c| c.number).max().unwrap_or(0) + 1;
    for issue in issues.iter_mut() {
        let Some(source) = issue.source.as_mut().filter(|s| s.verdict == Verdict::Supports) else { continue };
        let number = *numbers.entry(source.document_id).or_insert_with(|| {
            next += 1;
            next - 1
        });
        source.number = Some(number);
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::api::{CitationOrigin, IssueSource, IssueType};

    #[test]
    fn citation_goes_before_closing_punctuation() {
        assert_eq!(citation_insertion("Rivers carry sediment", 1), (0, " [1]".into()));
        assert_eq!(citation_insertion("Rivers carry sediment.", 2), (1, " [2]".into()));
        assert_eq!(citation_insertion("Is it so?!", 3), (2, " [3]".into()));
        assert_eq!(citation_insertion("ends with a space ", 4), (0, "[4]".into()));
        assert_eq!(citation_insertion("água é vida.", 5), (1, " [5]".into()));
    }

    fn citation(id: i64, document_id: i64, number: i64) -> Citation {
        Citation {
            id,
            document_id,
            number,
            claim: format!("claim {id}"),
            passage: None,
            page: None,
            origin: CitationOrigin::Draft,
            cite_key: None,
        }
    }

    #[test]
    fn groups_by_source_in_number_order() {
        let groups = group_by_source(&[citation(1, 7, 2), citation(2, 9, 1), citation(3, 7, 2)]);
        assert_eq!(groups.iter().map(|g| (g.number, g.document_id)).collect::<Vec<_>>(), vec![(1, 9), (2, 7)]);
        assert_eq!(groups[1].citations.iter().map(|c| c.id).collect::<Vec<_>>(), vec![1, 3]);
    }

    fn finding(id: &str, document_id: i64, verdict: Verdict) -> ProofreadIssue {
        ProofreadIssue {
            id: id.into(),
            kind: if verdict == Verdict::Supports { IssueType::Source } else { IssueType::Claim },
            start: 0,
            end: 1,
            quote: "q".into(),
            explanation: String::new(),
            suggestion: None,
            source: Some(IssueSource {
                verdict,
                document_id,
                filename: String::new(),
                chunk_id: None,
                page: None,
                passage: String::new(),
                number: Some(99),
            }),
        }
    }

    #[test]
    fn renumbers_after_what_is_already_cited() {
        let mut issues = vec![
            finding("a", 5, Verdict::Supports),
            finding("b", 7, Verdict::Contradicts),
            finding("c", 9, Verdict::Supports),
            finding("d", 5, Verdict::Supports),
            finding("e", 3, Verdict::Supports),
        ];
        // Source 9 was cited as [2] meanwhile (out of order): source 5 moves to [3].
        renumber(&mut issues, &[citation(1, 4, 1), citation(2, 9, 2)]);
        let numbers: Vec<_> = issues.iter().map(|i| i.source.as_ref().unwrap().number).collect();
        assert_eq!(numbers, vec![Some(3), Some(99), Some(2), Some(3), Some(4)]);
    }
}
