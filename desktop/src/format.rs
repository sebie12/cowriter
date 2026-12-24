//! Text formatting shared by the views.

use jiff::civil::DateTime;
use jiff::tz::TimeZone;
use jiff::{Timestamp, ZonedDateTime as Zoned};

/// Replaces the home folder with `~`, so the user name isn't shown
/// (`utils/paths.ts`).
pub fn display_path(path: &str) -> String {
    for prefix in ["/home/", "/Users/"] {
        if let Some(rest) = path.strip_prefix(prefix)
            && let Some(user_end) = rest.find('/').or(Some(rest.len())).filter(|end| *end > 0)
        {
            return format!("~{}", &rest[user_end..]);
        }
    }
    if let Some(rest) = path.strip_prefix("/root")
        && (rest.is_empty() || rest.starts_with('/'))
    {
        return format!("~{rest}");
    }
    // C:\Users\name or C:/Users/name
    let bytes = path.as_bytes();
    if bytes.len() > 9 && bytes[0].is_ascii_alphabetic() && bytes[1] == b':' {
        let rest = &path[3..];
        if (bytes[2] == b'\\' || bytes[2] == b'/') && rest.len() > 6 && rest[..5].eq_ignore_ascii_case("users") {
            let sep = rest.as_bytes()[5];
            if sep == b'\\' || sep == b'/' {
                let after = &rest[6..];
                let end = after.find(['\\', '/']).unwrap_or(after.len());
                if end > 0 {
                    return format!("~{}", &after[end..]);
                }
            }
        }
    }
    path.to_owned()
}

/// Parses the backend's timestamps: naive UTC (`2026-01-01T10:00:00.123`)
/// or with an offset.
pub fn parse_timestamp(text: &str) -> Option<Timestamp> {
    if let Ok(timestamp) = text.parse::<Timestamp>() {
        return Some(timestamp);
    }
    let civil: DateTime = text.parse().ok()?;
    civil.to_zoned_datetime(TimeZone::UTC).ok().map(|zoned| zoned.timestamp())
}

/// "Today, 10:46", "Yesterday", or a date ("Dec 3", with the year when it
/// isn't this year), so a bare clock time never leaves the day unclear.
pub fn project_time(updated_at: &str, now: &Zoned) -> String {
    let Some(timestamp) = parse_timestamp(updated_at) else {
        return String::new();
    };
    let local = timestamp.to_zoned_datetime(now.time_zone().clone());
    let today = now.date();
    let date = local.date();
    if date == today {
        return format!("Today, {}", local.strftime("%H:%M"));
    }
    if today.yesterday().is_ok_and(|yesterday| yesterday == date) {
        return "Yesterday".into();
    }
    if date.year() == today.year() {
        local.strftime("%b %-d").to_string()
    } else {
        local.strftime("%b %-d, %Y").to_string()
    }
}

/// The platform's name for the shortcut modifier.
pub const MOD_KEY: &str = if cfg!(target_os = "macos") { "⌘" } else { "Ctrl" };

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn hides_home_folder() {
        assert_eq!(display_path("/home/sebie/thesis"), "~/thesis");
        assert_eq!(display_path("/home/sebie"), "~");
        assert_eq!(display_path("/Users/ana/Docs/x"), "~/Docs/x");
        assert_eq!(display_path("/root/x"), "~/x");
        assert_eq!(display_path("/rooted/x"), "/rooted/x");
        assert_eq!(display_path(r"C:\Users\ana\thesis"), r"~\thesis");
        assert_eq!(display_path("/srv/data"), "/srv/data");
    }

    #[test]
    fn relative_project_times() {
        let now: Zoned = "2026-12-13T12:00:00+00:00[UTC]".parse().unwrap();
        assert_eq!(project_time("2026-12-13T10:46:12.5", &now), "Today, 10:46");
        assert_eq!(project_time("2026-12-12T23:59:00", &now), "Yesterday");
        assert_eq!(project_time("2026-12-03T08:00:00", &now), "Dec 3");
        assert_eq!(project_time("2025-01-20T08:00:00", &now), "Jan 20, 2025");
        assert_eq!(project_time("not a date", &now), "");
    }

    #[test]
    fn converts_to_local_zone() {
        let now: Zoned = "2026-12-13T12:00:00-03:00[America/Sao_Paulo]".parse().unwrap();
        // 01:30 UTC on the 13th is 22:30 on the 12th in São Paulo.
        assert_eq!(project_time("2026-12-13T01:30:00", &now), "Yesterday");
    }
}
