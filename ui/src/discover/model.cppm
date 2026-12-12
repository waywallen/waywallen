export module waywallen.vui_ui:discover.model;
import :backend.plugin_translation;
import :discover.value_labels;
import :images.thumbnail_request;
import rstd;

using namespace rstd::prelude;

export namespace waywallen::vui_ui
{
struct DiscoverSortChoice {
    String     key;
    PluginText label;
};

struct DiscoverSort {
    String                  key;
    PluginText              label;
    Vec<DiscoverSortChoice> choices;

    auto default_key() const -> ref<str> {
        return choices.is_empty() ? key.as_str() : choices[usize()].key.as_str();
    }
};

struct DiscoverSortSelection {
    const DiscoverSort*       group {};
    const DiscoverSortChoice* choice {};
};

struct DiscoverChoice {
    String     value;
    PluginText label;
};

enum class DiscoverFilterKind
{
    Select,
    MultiSelect,
    Toggle
};

struct DiscoverFilter {
    String              id;
    PluginText          title;
    PluginText          description;
    PluginText          confirmation;
    String              default_mode;
    DiscoverFilterKind  kind {};
    Vec<DiscoverChoice> options;
    Vec<String>         match_modes;
    bool                supports_exclusion {};
};

enum class AcquisitionCapability
{
    None,
    Download,
    Subscription
};

struct DiscoverBadgeDefinition {
    String     id;
    PluginText label;
};

struct DiscoverBadge {
    String id, text;
};

enum class RemoteSettingKind { String, Bool, U32, I32, F32 };
enum class RemoteActionKind { Invoke, Form, Browser, Qr, Unavailable };

struct RemoteSetting {
    String key, group, default_value, min, max, step;
    PluginText label, description, group_label;
    Vec<DiscoverChoice> choices;
    i32 order{};
    RemoteSettingKind kind{};
};

struct RemoteActionField {
    String key;
    PluginText label, description, placeholder;
    bool required{}, secret{};
};

struct RemoteAction {
    String id, group;
    PluginText label, description, group_label, browse_label, browse_description;
    Vec<RemoteActionField> fields;
    RemoteActionKind kind{RemoteActionKind::Unavailable};
    bool enabled{}, visible{}, required_for_browsing{};
};

struct RemoteStatus {
    String id, group;
    PluginText label, value, group_label;
};

struct RemoteBrowserHelper {
    String id, plugin_id, error;
    PluginText label;
    bool available{};
};

struct DiscoverSource {
private:
    static auto display_text(const PluginText& text, const String& fallback,
                             const PluginTranslations& translations, ref<str> locale) -> String {
        auto label = translations.translate(text, locale);
        return label.is_empty() ? fallback.clone() : rstd::move(label);
    }

public:
    String                       id;
    String                       label;
    PluginText                   label_text;
    String                       hint;
    PluginText                   hint_text;
    String                       browse_reason;
    bool                         supports_search {};
    bool                         needs_login {};
    bool                         cursor {};
    Vec<DiscoverSort>            sorts;
    Vec<DiscoverFilter>          filters;
    AcquisitionCapability        acquisition {};
    String                       download_label, download_tooltip;
    PluginText                   download_label_text, download_tooltip_text;
    bool                         download_enabled { true };
    Vec<DiscoverBadgeDefinition> badges;
    String avatar_url;
    Vec<RemoteSetting> settings;
    Vec<RemoteAction> actions;
    Vec<RemoteStatus> statuses;

    auto action(ref<str> id) const -> const RemoteAction* {
        for (const auto& item : actions.as_slice())
            if (item.id.as_str() == id) return rstd::addressof(item);
        return nullptr;
    }

    auto browse_login() const -> const RemoteAction* {
        for (const auto& item : actions.as_slice())
            if (item.visible && item.required_for_browsing &&
                (item.kind == RemoteActionKind::Form || item.kind == RemoteActionKind::Qr ||
                 item.kind == RemoteActionKind::Browser))
                return rstd::addressof(item);
        return nullptr;
    }

    auto display_name(const PluginTranslations& translations, ref<str> locale) const -> String {
        return display_text(label_text, label, translations, locale);
    }

    auto display_download_label(const PluginTranslations& translations, ref<str> locale) const
        -> String {
        return display_text(download_label_text, download_label, translations, locale);
    }

    auto display_download_tooltip(const PluginTranslations& translations, ref<str> locale) const
        -> String {
        return display_text(download_tooltip_text, download_tooltip, translations, locale);
    }

    auto display_hint(const PluginTranslations& translations, ref<str> locale) const -> String {
        return display_text(hint_text, hint, translations, locale);
    }

    auto find_sort(ref<str> effective_key) const -> Option<DiscoverSortSelection> {
        for (const auto& sort : sorts.as_slice()) {
            if (sort.choices.is_empty() && sort.key.as_str() == effective_key)
                return Some(DiscoverSortSelection { rstd::addressof(sort), nullptr });
            for (const auto& choice : sort.choices.as_slice())
                if (choice.key.as_str() == effective_key)
                    return Some(
                        DiscoverSortSelection { rstd::addressof(sort), rstd::addressof(choice) });
        }
        return None();
    }
};

struct DiscoverRow {
    String                   id;
    String                   title;
    String                   source_id;
    String                   wp_type;
    String                   author;
    String                   preview_url;
    ThumbnailRequest         preview_request;
    String                   author_avatar_url;
    Vec<ThumbnailHttpHeader> author_avatar_headers;
    u32                      width {}, height {};
    bool                     downloaded {};
    Vec<DiscoverBadge>       badges;
};

struct DiscoverFilters {
    using Modes = rstd::collections::HashMap<String, String>;

    Vec<String> required;
    Vec<String> excluded;
    Modes       match_modes = Modes::make();

    auto clone() const -> DiscoverFilters {
        return { required.clone(), excluded.clone(), match_modes.clone() };
    }
};

struct DiscoverSnapshot {
    using Ptr    = rstd::sync::Arc<DiscoverSnapshot>;
    using Source = rstd::sync::Arc<DiscoverSource>;
    using Row    = rstd::sync::Arc<DiscoverRow>;
    using BrowserHelpers = rstd::sync::Arc<Vec<RemoteBrowserHelper>>;

    Vec<Source>            sources;
    BrowserHelpers         browser_helpers = BrowserHelpers::make();
    String                 default_browser_helper;
    SourceValueLabels::Ptr value_labels = SourceValueLabels::Ptr::make();
    Vec<Row>               rows;
    String                 source_id;
    String                 query;
    String                 sort_key;
    String                 error;
    DiscoverFilters        filters;
    bool                   loaded {};
    bool                   loading {};
    bool                   searching {};
    bool                   search_failed {};
    u64                    search_error_serial {};
    bool                   has_more {};
    bool                   artist_scoped {};
    String                 artist_id;
    u64                    revision {};
    bool                   availability_pending {};
    String                 availability_error;

    auto find_source(ref<str> id) const -> Option<Source> {
        for (const auto& source : sources.as_slice())
            if (source->id.as_str() == id) return Some(source.clone());
        return None();
    }
};
} // namespace waywallen::vui_ui
