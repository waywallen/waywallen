use std::sync::{OnceLock, RwLock};

use super::translations::TRANSLATIONS;

/// One language's messages, sorted by the English label.
pub(super) type TranslationTable = &'static [(&'static str, &'static str)];

fn normalize_language_tag(language: &str) -> String {
    language
        .split(['.', '@'])
        .next()
        .unwrap_or_default()
        .replace('-', "_")
        .to_ascii_lowercase()
}

fn translations_for(language: &str) -> Option<TranslationTable> {
    let mut normalized = normalize_language_tag(language);
    if normalized.is_empty() {
        return None;
    }

    match normalized.as_str() {
        "zh" | "zh_hans" | "zh_hans_cn" => normalized = "zh_cn".to_string(),
        "pt" => normalized = "pt_br".to_string(),
        _ => {}
    }

    loop {
        if let Some(table) = TRANSLATIONS
            .iter()
            .find_map(|&(tag, table)| (tag == normalized.as_str()).then_some(table))
        {
            return Some(table);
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

fn active_translations() -> Option<TranslationTable> {
    let selected = language_override().read().unwrap().clone();
    match selected {
        Some(language) => translations_for(&language),
        None => locale_language().as_deref().and_then(translations_for),
    }
}

/// Translate a tray label, falling back to the English source string.
pub fn tr(msgid: &'static str) -> &'static str {
    let Some(table) = active_translations() else {
        return msgid;
    };
    match table.binary_search_by_key(&msgid, |(id, _)| *id) {
        Ok(index) => table[index].1,
        Err(_) => msgid,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn translation_tables_are_sorted() {
        for &(locale, table) in TRANSLATIONS {
            assert!(
                table.windows(2).all(|w| w[0].0 < w[1].0),
                "{locale} labels must be sorted for binary_search"
            );
            assert!(table.iter().all(|(_, text)| !text.is_empty()));
        }
    }

    #[test]
    fn translation_selection_accepts_bcp47_and_locale_tags() {
        assert!(translations_for("de-DE").is_some());
        assert!(translations_for("ru_RU.UTF-8").is_some());
        assert_eq!(translations_for("it_IT.UTF-8"), translations_for("it"));
        assert!(translations_for("it-CH").is_some());
        assert!(translations_for("zh-CN").is_some());
        assert_eq!(translations_for("zh-Hans"), translations_for("zh-CN"));
        assert!(translations_for("en-US").is_none());
    }

    #[test]
    fn translation_selection_does_not_fall_back_to_another_region() {
        assert_eq!(translations_for("zh"), translations_for("zh-CN"));
        assert!(translations_for("zh").is_some());
        assert_eq!(translations_for("pt"), translations_for("pt-BR"));
        assert!(translations_for("pt").is_some());
        for language in ["zh-TW", "zh-HK", "zh-SG", "zh-Hant-TW", "pt-PT"] {
            assert!(translations_for(language).is_none(), "{language}");
        }
        assert_eq!(translations_for("de-AT"), translations_for("de"));
        assert_eq!(translations_for("ru-BY"), translations_for("ru"));
    }

    #[test]
    fn missing_message_falls_back_to_source() {
        let ru = translations_for("ru").unwrap();
        assert!(ru
            .binary_search_by_key(&"not a tray label", |(id, _)| *id)
            .is_err());
    }
}
