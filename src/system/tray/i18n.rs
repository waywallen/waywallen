//! The shell renders daemon-owned tray labels and notifications, so `build.rs`
//! extracts the UI's `TrayMenu` and `DaemonNotification` translations into Rust
//! catalogs to avoid a Qt runtime dependency.

use std::sync::{OnceLock, RwLock};

/// One language's messages as `(msgid, msgstr)` pairs, sorted by `msgid`.
type Catalog = &'static [(&'static str, &'static str)];

include!(concat!(env!("OUT_DIR"), "/tray_i18n_generated.rs"));

fn normalize_language_tag(language: &str) -> String {
    language
        .split(['.', '@'])
        .next()
        .unwrap_or_default()
        .replace('-', "_")
        .to_ascii_lowercase()
}

fn catalog_in(catalogs: &[(&str, Catalog)], language: &str) -> Option<Catalog> {
    let mut normalized = normalize_language_tag(language);
    if normalized.is_empty() {
        return None;
    }

    // Qt drops the default region from BCP 47 tags: `zh_CN` becomes `zh`, `pt_BR` becomes `pt`.
    match normalized.as_str() {
        "zh" => normalized = "zh_cn".to_string(),
        "pt" => normalized = "pt_br".to_string(),
        _ => {}
    }

    loop {
        if let Some(catalog) = catalogs
            .iter()
            .find_map(|&(tag, catalog)| (tag == normalized.as_str()).then_some(catalog))
        {
            return Some(catalog);
        }
        let end = normalized.rfind('_')?;
        normalized.truncate(end);
    }
}

fn locale_language() -> Option<String> {
    for key in ["LC_ALL", "LC_MESSAGES", "LANG"] {
        let value = match std::env::var(key) {
            Ok(value) => value,
            Err(_) => continue,
        };
        if value.is_empty() {
            continue;
        }

        let base = value.split(['.', '@']).next().unwrap_or_default();
        if base.eq_ignore_ascii_case("C") || base.eq_ignore_ascii_case("POSIX") {
            return None;
        }

        let normalized = normalize_language_tag(&value);
        if !normalized.is_empty() {
            return Some(normalized);
        }
    }
    None
}

fn language_override() -> &'static RwLock<Option<String>> {
    static LANGUAGE: OnceLock<RwLock<Option<String>>> = OnceLock::new();
    LANGUAGE.get_or_init(|| RwLock::new(None))
}

/// `system` restores the process locale. Returns whether the selection changed.
pub fn set_language(language: &str) -> bool {
    let normalized = normalize_language_tag(language);
    let next = if language.eq_ignore_ascii_case("system") || normalized.is_empty() {
        None
    } else {
        Some(normalized)
    };

    let mut selected = language_override().write().unwrap();
    if *selected == next {
        return false;
    }
    *selected = next;
    true
}

fn active_catalog(catalogs: &[(&str, Catalog)]) -> Option<Catalog> {
    let selected = language_override().read().unwrap().clone();
    match selected {
        Some(language) => catalog_in(catalogs, &language),
        None => locale_language()
            .as_deref()
            .and_then(|language| catalog_in(catalogs, language)),
    }
}

fn lookup(catalogs: &[(&str, Catalog)], msgid: &'static str) -> &'static str {
    let Some(catalog) = active_catalog(catalogs) else {
        return msgid;
    };
    match catalog.binary_search_by_key(&msgid, |(id, _)| *id) {
        Ok(index) => catalog[index].1,
        Err(_) => msgid,
    }
}

/// Translate a tray label, falling back to the English source string.
pub fn tr(msgid: &'static str) -> &'static str {
    lookup(GENERATED_CATALOGS, msgid)
}

/// Translate a desktop notification string, filling Qt-style `%1`..`%9`
/// placeholders with `args`.
pub fn tr_notification(msgid: &'static str, args: &[&str]) -> String {
    fill_args(lookup(GENERATED_NOTIFICATION_CATALOGS, msgid), args)
}

fn fill_args(text: &str, args: &[&str]) -> String {
    let mut out = String::with_capacity(text.len());
    let mut chars = text.chars().peekable();
    while let Some(ch) = chars.next() {
        let arg = (ch == '%')
            .then(|| chars.peek().and_then(|d| d.to_digit(10)))
            .flatten()
            .and_then(|n| args.get((n as usize).checked_sub(1)?));
        match arg {
            Some(arg) => {
                chars.next();
                out.push_str(arg);
            }
            None => out.push(ch),
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    fn catalog_for(language: &str) -> Option<Catalog> {
        catalog_in(GENERATED_CATALOGS, language)
    }

    #[test]
    fn generated_catalogs_are_sorted() {
        for &(locale, catalog) in GENERATED_CATALOGS
            .iter()
            .chain(GENERATED_NOTIFICATION_CATALOGS)
        {
            assert!(
                catalog.windows(2).all(|w| w[0].0 < w[1].0),
                "{locale} catalog entries must be sorted by msgid for binary_search"
            );
            assert!(catalog.iter().all(|(_, text)| !text.is_empty()));
        }
    }

    #[test]
    fn catalog_selection_accepts_bcp47_and_locale_tags() {
        assert!(catalog_for("de-DE").is_some());
        assert!(catalog_for("ru_RU.UTF-8").is_some());
        assert!(catalog_for("zh-CN").is_some());
        assert!(catalog_for("en-US").is_none());
    }

    #[test]
    fn catalog_selection_does_not_fall_back_to_another_region() {
        assert_eq!(catalog_for("zh"), catalog_for("zh-CN"));
        assert!(catalog_for("zh").is_some());
        assert_eq!(catalog_for("pt"), catalog_for("pt-BR"));
        assert!(catalog_for("pt").is_some());
        for language in ["zh-TW", "zh-HK", "zh-SG", "zh-Hant-TW", "pt-PT"] {
            assert!(catalog_for(language).is_none(), "{language}");
        }
        assert_eq!(catalog_for("de-AT"), catalog_for("de"));
        assert_eq!(catalog_for("ru-BY"), catalog_for("ru"));
    }

    #[test]
    fn missing_message_falls_back_to_source() {
        let ru = catalog_for("ru").unwrap();
        assert!(ru
            .binary_search_by_key(&"not a tray label", |(id, _)| *id)
            .is_err());
    }

    #[test]
    fn notification_catalogs_follow_the_tray_locales() {
        assert!(catalog_in(GENERATED_NOTIFICATION_CATALOGS, "ru_RU.UTF-8").is_some());
        assert!(catalog_in(GENERATED_NOTIFICATION_CATALOGS, "en-US").is_none());
    }

    #[test]
    fn fill_args_replaces_numbered_placeholders() {
        assert_eq!(fill_args("%1: %2", &["a", "b"]), "a: b");
        assert_eq!(fill_args("%2 %1", &["a", "b"]), "b a");
        assert_eq!(fill_args("100% %3 %", &["a"]), "100% %3 %");
    }
}
