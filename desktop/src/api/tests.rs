use std::io::{BufRead, BufReader, Read, Write};
use std::net::TcpListener;
use std::thread;

use serde_json::json;

use super::client::{encode_component, read_chat_stream};
use super::*;

fn project_json() -> serde_json::Value {
    json!({
        "id": 7,
        "name": "Thesis",
        "description": "Write in an academic tone.",
        "settings": {
            "tone": "Academic", "writing_style": "Formal", "academic_level": "Masters",
            "language": "English", "essay_type": "Argumentative"
        },
        "prompt_overrides": {"rules": "Be brief.", "bad": 3},
        "conversations": [{
            "id": 1,
            "project_id": 7,
            "messages": [
                {"id": 1, "role": "user", "content": "Hi", "created_at": "2026-01-01T10:00:00"},
                {"id": 2, "role": "assistant", "content": "Hello", "created_at": "2026-01-01T10:00:05"},
                {"id": 3, "role": "system", "content": "skip me", "created_at": "2026-01-01T10:00:06"}
            ],
            "tool_calls": [{
                "id": 4, "conversation_id": 1, "provider_call_id": null, "tool_name": "list_files",
                "input_data": {}, "output_data": {"files": []}, "status": "completed", "error": null,
                "provider": "ollama", "model": "qwen3:4b",
                "created_at": "2026-01-01T10:00:02", "completed_at": "2026-01-01T10:00:03"
            }]
        }],
        "path": "/tmp/thesis",
        "path_missing": true,
        "draft": {"type": "doc", "content": []},
        "embedding": null,
        "created_at": "2026-01-01T09:00:00",
        "updated_at": "2026-01-02T09:00:00",
        "opened_at": null
    })
}

#[test]
fn normalizes_project_and_merges_timeline() {
    let project = normalize::project(&project_json()).unwrap();
    assert_eq!(project.id, "7");
    assert_eq!(project.title, "Thesis");
    assert!(project.path_missing);
    assert_eq!(project.settings.as_ref().unwrap().additional_instructions, "");
    assert_eq!(project.prompt_overrides.len(), 1);
    assert!(project.draft.is_some());
    let ids: Vec<&str> = project.conversation_items.iter().map(ConversationItem::id).collect();
    assert_eq!(ids, ["1", "tool-call-4", "2"]);
}

#[test]
fn drops_draft_that_is_not_a_doc() {
    let mut value = project_json();
    value["draft"] = json!({"type": "paragraph"});
    assert!(normalize::project(&value).unwrap().draft.is_none());
}

#[test]
fn rejects_project_without_conversations() {
    let mut value = project_json();
    value.as_object_mut().unwrap().remove("conversations");
    assert!(matches!(normalize::project(&value), Err(ApiError::Invalid(_))));
}

#[test]
fn folds_provider_ids_and_auth_methods() {
    assert_eq!(normalize::provider_id(" Google-Gemini  AI "), "google_gemini_ai");
    assert_eq!(normalize::auth_method("OAuth 2.0"), "oauth");
    assert_eq!(normalize::auth_method("oauth2"), "oauth");
    assert_eq!(normalize::auth_method("ApiKey"), "api_key");
    assert_eq!(normalize::auth_method("api-key"), "api_key");
    let provider = normalize::provider(&json!({
        "id": "Gemini", "name": "Google Gemini", "auth_methods": ["oauth2", "OAuth", "api key", ""],
        "chat_supported": true
    }))
    .unwrap();
    assert_eq!(provider.auth_methods, ["oauth", "api_key"]);
}

#[test]
fn model_capabilities_decide_tool_use() {
    let models = normalize::model_list(&json!({
        "provider": "ollama",
        "models": [
            {"id": "a", "capabilities": ["completion", "tools"]},
            {"id": "b", "capabilities": ["completion"]},
            {"id": "c"}
        ]
    }))
    .unwrap();
    let tools: Vec<bool> = models.iter().map(ProviderModel::can_use_tools).collect();
    assert_eq!(tools, [true, false, true]);
}

#[test]
fn search_hit_pages_and_first_page() {
    let hits = normalize::search_hits(&json!({"results": [
        {"text": "a", "pages": "3-4", "kind": "table"},
        {"text": "b", "pages": 12},
        {"text": "c"},
        {"pages": "1"}
    ]}))
    .unwrap();
    assert_eq!(hits.len(), 3);
    assert_eq!((hits[0].first_page, hits[0].kind.as_str()), (3, "table"));
    assert_eq!((hits[1].pages.as_str(), hits[1].first_page), ("12", 12));
    assert_eq!((hits[2].first_page, hits[2].kind.as_str()), (1, "text"));
}

#[test]
fn proofread_issue_validation() {
    let ok = normalize::proofread_result(&json!({
        "issues": [{"id": "i1", "type": "claim", "start": 2, "end": 5, "quote": "abc", "suggestion": ""}],
        "topic": {"on_topic": false, "explanation": "Drifts."},
        "essay_file": "main.tex",
        "essay_truncated": true
    }))
    .unwrap();
    assert_eq!(ok.issues[0].suggestion.as_deref(), Some(""));
    assert!(!ok.topic.unwrap().on_topic);
    assert!(ok.essay_truncated);
    let bad = normalize::proofread_result(&json!({
        "issues": [{"id": "i1", "type": "claim", "start": 5, "end": 5, "quote": "x"}]
    }));
    assert!(bad.is_err());
}

#[test]
fn stream_lines() {
    assert_eq!(normalize::stream_line("   ").unwrap(), None);
    assert_eq!(
        normalize::stream_line(r#"{"type":"assistant_delta","id":"m1","content":"Hi"}"#).unwrap(),
        Some(ChatStreamEvent::AssistantDelta { message_id: "m1".into(), content: "Hi".into() })
    );
    assert_eq!(
        normalize::stream_line(
            r#"{"type":"usage","provider":"ollama","model":"m","prompt_tokens":-1,"completion_tokens":4}"#
        )
        .unwrap(),
        Some(ChatStreamEvent::Usage(ModelUsage {
            provider: "ollama".into(),
            model: "m".into(),
            prompt_tokens: None,
            completion_tokens: Some(4),
        }))
    );
    assert_eq!(
        normalize::stream_line(r#"{"type":"error","error":"Model not found."}"#),
        Err(ApiError::Stream("Model not found.".into()))
    );
    assert!(normalize::stream_line("{not json").is_err());
    assert!(normalize::stream_line(r#"{"type":"mystery"}"#).is_err());
}

#[test]
fn chat_stream_stops_at_done_and_requires_it() {
    let body = concat!(
        "{\"type\":\"assistant_start\",\"id\":\"m1\",\"created_at\":\"t\"}\n",
        "\n",
        "{\"type\":\"assistant_delta\",\"id\":\"m1\",\"content\":\"Olá\"}\n",
        "{\"type\":\"done\"}\n",
        "{\"type\":\"assistant_delta\",\"id\":\"m1\",\"content\":\"ignored\"}\n",
    );
    let mut events = Vec::new();
    read_chat_stream(body.as_bytes(), &Cancel::new(), &mut |event| events.push(event)).unwrap();
    assert_eq!(events.len(), 3);
    assert_eq!(events.last(), Some(&ChatStreamEvent::Done));

    // A last line without a trailing newline still counts.
    let mut events = Vec::new();
    read_chat_stream(&b"{\"type\":\"done\"}"[..], &Cancel::new(), &mut |event| events.push(event)).unwrap();
    assert_eq!(events, [ChatStreamEvent::Done]);

    let truncated = "{\"type\":\"assistant_start\",\"id\":\"m1\",\"created_at\":\"t\"}\n";
    let error = read_chat_stream(truncated.as_bytes(), &Cancel::new(), &mut |_| {}).unwrap_err();
    assert_eq!(error.to_string(), "Backend chat stream ended unexpectedly.");

    let cancel = Cancel::new();
    cancel.cancel();
    assert_eq!(read_chat_stream(truncated.as_bytes(), &cancel, &mut |_| {}), Err(ApiError::Cancelled));
}

#[test]
fn encodes_uri_components() {
    assert_eq!(encode_component("a b/ç?&=!'()*~"), "a%20b%2F%C3%A7%3F%26%3D!'()*~");
}

#[test]
fn multipart_body_layout() {
    let (content_type, body) = multipart::file_body("notes \"v2\".md", b"# Hi", "XYZ");
    assert_eq!(content_type, "multipart/form-data; boundary=XYZ");
    let text = String::from_utf8(body).unwrap();
    assert_eq!(
        text,
        "--XYZ\r\nContent-Disposition: form-data; name=\"file\"; filename=\"notes 'v2'.md\"\r\n\
         Content-Type: application/octet-stream\r\n\r\n# Hi\r\n--XYZ--\r\n"
    );
    let boundary = multipart::boundary_for(b"data");
    assert!(boundary.starts_with("----cowriter"));
}

/// Serves one canned response on a loopback port and returns the request it got.
fn serve_once(status: &str, body: &str) -> (Client, thread::JoinHandle<String>) {
    let listener = TcpListener::bind("127.0.0.1:0").unwrap();
    let address = listener.local_addr().unwrap();
    let response = format!(
        "HTTP/1.1 {status}\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{body}",
        body.len()
    );
    let handle = thread::spawn(move || {
        let (stream, _) = listener.accept().unwrap();
        let mut reader = BufReader::new(stream);
        let mut head = String::new();
        let mut content_length = 0usize;
        loop {
            let mut line = String::new();
            reader.read_line(&mut line).unwrap();
            if let Some(value) = line.to_ascii_lowercase().strip_prefix("content-length:") {
                content_length = value.trim().parse().unwrap();
            }
            head.push_str(&line);
            if line == "\r\n" {
                break;
            }
        }
        let mut request_body = vec![0; content_length];
        reader.read_exact(&mut request_body).unwrap();
        reader.get_mut().write_all(response.as_bytes()).unwrap();
        head + &String::from_utf8_lossy(&request_body)
    });
    (Client::new(format!("http://{address}")), handle)
}

#[test]
fn http_error_uses_backend_message() {
    let (client, server) = serve_once("400 BAD REQUEST", r#"{"error": "name is required."}"#);
    let error = client.list_projects().unwrap_err();
    assert_eq!(error.status(), Some(400));
    assert_eq!(error.to_string(), "name is required.");
    assert!(server.join().unwrap().starts_with("GET /api/projects HTTP/1.1"));
}

#[test]
fn http_error_without_body_uses_status() {
    let (client, server) = serve_once("500 INTERNAL SERVER ERROR", "oops");
    let error = client.list_memories("3").unwrap_err();
    assert_eq!(error.to_string(), "Backend request failed with status 500.");
    server.join().unwrap();
}

#[test]
fn duplicate_upload_carries_existing_document() {
    let body = r#"{"error": "Already uploaded.", "document": {"id": 9, "filename": "a.pdf", "created_at": "t"}}"#;
    let (client, server) = serve_once("409 CONFLICT", body);
    match client.upload_document("1", "a.pdf", b"%PDF") {
        Err(ApiError::Duplicate { message, existing }) => {
            assert_eq!(message, "Already uploaded.");
            assert_eq!(existing.unwrap().id, 9);
        }
        other => panic!("expected a duplicate, got {other:?}"),
    }
    let request = server.join().unwrap();
    assert!(request.starts_with("POST /api/projects/1/documents HTTP/1.1"));
    assert!(request.contains("name=\"file\"; filename=\"a.pdf\""));
}

#[test]
fn update_project_sends_only_changed_fields() {
    let (client, server) = serve_once("200 OK", &project_json().to_string());
    let update = ProjectUpdate { title: Some("New".into()), ..Default::default() };
    client.update_project("7", &update).unwrap();
    let request = server.join().unwrap();
    assert!(request.starts_with("PUT /api/projects/7 HTTP/1.1"));
    assert!(request.ends_with(r#"{"name":"New"}"#));
}

#[test]
fn unreachable_server() {
    // Bind then drop, so the port is very likely closed.
    let port = TcpListener::bind("127.0.0.1:0").unwrap().local_addr().unwrap().port();
    let client = Client::new(format!("http://127.0.0.1:{port}"));
    let error = client.list_projects().unwrap_err();
    assert!(error.is_unreachable());
    assert_eq!(error.to_string(), SERVER_UNREACHABLE_MESSAGE);
}

#[test]
fn source_check_findings_become_issues() {
    let result = normalize::corroboration_result(&json!({
        "findings": [
            {"id": "source-a", "verdict": "supports", "start": 0, "end": 12, "quote": "Rivers carry",
             "explanation": "Same.", "document_id": 3, "filename": "rivers.pdf", "chunk_id": 9, "page": 4,
             "passage": "Rivers carry sediment.", "number": 2, "cite_key": "rivers2020"},
            {"id": "source-b", "verdict": "contradicts", "start": 20, "end": 30, "quote": "Floods rare",
             "explanation": "Says common.", "document_id": 3, "filename": "rivers.pdf", "chunk_id": null,
             "page": null, "passage": "", "number": null},
            // A supported claim without a number can't be cited: dropped, the rest kept.
            {"id": "source-c", "verdict": "supports", "start": 0, "end": 3, "quote": "x", "document_id": 1},
            {"id": "source-d", "verdict": "unrelated", "start": 0, "end": 3, "quote": "x", "document_id": 1}
        ],
        "claims_checked": 4,
        "note": "Sources were searched by keywords."
    }))
    .unwrap();
    assert_eq!(result.issues.len(), 2);
    assert_eq!(result.claims_checked, 4);
    let supported = &result.issues[0];
    assert_eq!(supported.kind, IssueType::Source);
    let source = supported.source.as_ref().unwrap();
    assert_eq!((source.document_id, source.chunk_id, source.page, source.number), (3, Some(9), Some(4), Some(2)));
    assert_eq!(source.cite_key.as_deref(), Some("rivers2020"));
    assert_eq!(result.issues[1].kind, IssueType::Claim);
    assert_eq!(result.issues[1].source.as_ref().unwrap().verdict, Verdict::Contradicts);
    assert!(normalize::corroboration_result(&json!({})).is_err());
}

#[test]
fn citations_and_essay_imports() {
    let list = normalize::citations(&json!({"citations": [
        {"id": 1, "document_id": 3, "number": 1, "claim": "A claim.", "passage": " ", "page": 2,
         "origin": "essay", "cite_key": "flores2021", "bib_file": "references.bib", "bib_registered": true},
        {"id": 2, "document_id": 3, "number": 0, "claim": "bad number"}
    ]}))
    .unwrap();
    assert_eq!(list.len(), 1);
    assert_eq!(list[0].origin, CitationOrigin::Essay);
    assert_eq!(list[0].passage, None);
    assert_eq!(list[0].bib_file.as_deref(), Some("references.bib"));
    assert!(list[0].bib_registered);
    let import = normalize::citation_import(&json!({
        "essay_file": "main.tex",
        "imported": [{"id": 1}],
        "already_imported": 2,
        "unmatched": [{"key": "ghost", "title": null, "reason": "not_in_bibliography"},
                      {"key": "missing", "title": "A paper", "reason": "not_uploaded"}]
    }))
    .unwrap();
    assert_eq!((import.imported, import.already_imported), (1, 2));
    assert!(!import.unmatched[0].in_bibliography);
    assert!(import.unmatched[1].in_bibliography);
}
