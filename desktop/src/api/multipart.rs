//! A one-file `multipart/form-data` body: the backend reads a single `file`
//! field (`POST /api/projects/:id/documents`).

/// Returns the content type (with its boundary) and the encoded body.
pub fn file_body(filename: &str, bytes: &[u8], boundary: &str) -> (String, Vec<u8>) {
    // Quotes and line breaks would end the header early; the backend keeps
    // the original name only for display, so replacing them is safe.
    let safe_name: String = filename
        .chars()
        .map(|c| match c {
            '"' => '\'',
            '\r' | '\n' => ' ',
            other => other,
        })
        .collect();
    let mut body = Vec::with_capacity(bytes.len() + 256);
    body.extend_from_slice(format!("--{boundary}\r\n").as_bytes());
    body.extend_from_slice(
        format!("Content-Disposition: form-data; name=\"file\"; filename=\"{safe_name}\"\r\n").as_bytes(),
    );
    body.extend_from_slice(b"Content-Type: application/octet-stream\r\n\r\n");
    body.extend_from_slice(bytes);
    body.extend_from_slice(format!("\r\n--{boundary}--\r\n").as_bytes());
    (format!("multipart/form-data; boundary={boundary}"), body)
}

/// A boundary that can't occur in the file: retried until it doesn't.
pub fn boundary_for(bytes: &[u8]) -> String {
    let mut seed = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|elapsed| elapsed.as_nanos() as u64)
        .unwrap_or(0x9e37_79b9_7f4a_7c15);
    loop {
        // xorshift64: enough to make a collision with file content unlikely.
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        let boundary = format!("----cowriter{seed:016x}");
        if !contains(bytes, boundary.as_bytes()) {
            return boundary;
        }
    }
}

fn contains(haystack: &[u8], needle: &[u8]) -> bool {
    haystack.windows(needle.len()).any(|window| window == needle)
}
