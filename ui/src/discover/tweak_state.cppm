export module waywallen.vui_ui:discover.tweak_state;
import :discover.model;
import rstd;
import rstd.json;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::collections::HashMap;
using rstd::path::Path;
using rstd::path::PathBuf;
using rstd::sync::Arc;
namespace json = rstd::json;

namespace waywallen::vui_ui {
namespace {
using FilterSelections = HashMap<String, DiscoverFilters>;
using BrowserChoices = HashMap<String, String>;
using SourceBrowserChoices = HashMap<String, BrowserChoices>;

auto has_value(const Vec<String> &values, ref<str> id) -> bool {
    for (const auto &candidate : values)
        if (candidate.as_str() == id)
            return true;
    return false;
}
} // namespace

export class DiscoverTweakState {
    friend struct DiscoverTweakStorage;
    friend class DiscoverBrowserPreferences;
    String selected_source_id_;
    HashMap<String, Vec<String>> hidden_badges_ = HashMap<String, Vec<String>>::make();
    FilterSelections filters_ = FilterSelections::make();
    SourceBrowserChoices browser_helpers_ = SourceBrowserChoices::make();

  public:
    using Ptr = Arc<DiscoverTweakState>;

    auto selected_source_id() const -> ref<str> { return selected_source_id_.as_str(); }

    auto browser_helper(ref<str> source, ref<str> action) const -> ref<str> {
        if (auto choices = browser_helpers_.get(source))
            if (auto helper = (*choices)->get(action))
                return (*helper)->as_str();
        return {};
    }

    auto badge_visible(ref<str> source_id, ref<str> badge_id) const -> bool {
        const auto badges = hidden_badges_.get(source_id);
        return !badges || !has_value(**badges, badge_id);
    }

    auto visible_badges(const DiscoverSource &source, const DiscoverRow &row) const -> Vec<String> {
        Vec<String> labels;
        if (row.source_id != source.id)
            return labels;
        const auto hidden = hidden_badges_.get(source.id);
        for (const auto &badge : row.badges) {
            if (hidden && has_value(**hidden, badge.id.as_str()))
                continue;
            for (const auto &definition : source.badges) {
                if (definition.id != badge.id)
                    continue;
                labels.push(badge.text.clone());
                break;
            }
        }
        return labels;
    }
};

namespace {
constexpr auto filename = "discover-tweak.json"_str;
constexpr auto version = u64(1);
constexpr auto maximum_size = usize(128 * 1024);

auto read_values(const json::Value &list) -> Vec<String> {
    Vec<String> values;
    if (auto entries = list.as_array()) {
        for (const auto &entry : **entries) {
            const auto value = entry.as_str();
            if (value && !value->is_empty() && !has_value(values, *value))
                values.push(String::make(*value));
        }
    }
    return values;
}

auto write_values(const Vec<String> &values) -> json::Value {
    json::Array list;
    for (const auto &value : values)
        list.push(json::Value::String(value.clone()));
    return json::Value::Array(rstd::move(list));
}

auto read_filter_selection(const json::Value &fields) -> DiscoverFilters {
    DiscoverFilters filters;
    filters.required = read_values(fields["required"_str]);
    filters.excluded = read_values(fields["excluded"_str]);
    filters.excluded.retain([&](const String &value) {
        return !has_value(filters.required, value.as_str());
    });
    if (const auto modes = fields["match_modes"_str].as_object()) {
        for (auto [filter, entry] : (*modes)->iter()) {
            const auto mode = entry->as_str();
            if (!filter->is_empty() && mode && !mode->is_empty())
                (void)filters.match_modes.insert(filter->clone(), String::make(*mode));
        }
    }
    return filters;
}

auto write_filter_selection(const DiscoverFilters &filters) -> json::Value {
    auto modes = json::Map::make();
    for (auto [filter, mode] : filters.match_modes.iter())
        (void)modes.insert(filter->clone(), json::Value::String(mode->clone()));
    auto fields = json::Map::make();
    (void)fields.insert("required"_Str, write_values(filters.required));
    (void)fields.insert("excluded"_Str, write_values(filters.excluded));
    (void)fields.insert("match_modes"_Str, json::Value::Object(rstd::move(modes)));
    return json::Value::Object(rstd::move(fields));
}

void update_filter_selection(FilterSelections &all, ref<str> source, const DiscoverFilters &filters,
                             bool selection_changed, bool modes_changed) {
    const auto old = all.get(source);
    auto next = old ? (*old)->clone() : DiscoverFilters {};
    if (selection_changed) {
        next.required = filters.required.clone();
        next.excluded = filters.excluded.clone();
    }
    if (modes_changed)
        next.match_modes = filters.match_modes.clone();
    (void)all.insert(String::make(source), rstd::move(next));
}

auto settings_path() -> Result<PathBuf, String> {
    if (const auto dirs = rstd::dirs::BaseDirs::detect()) {
        if (const auto config = dirs->config_dir())
            return Ok(PathBuf::from(*config).join("waywallen-vui"_str).join(filename));
    }
    return Err("Could not locate UI configuration directory."_Str);
}
} // namespace

struct DiscoverTweakStorage {
    static auto load(ref<Path> path) -> Result<DiscoverTweakState, String> {
        auto info = rstd::fs::symlink_metadata(path);
        if (!info) {
            const auto error = info.unwrap_err();
            if (error.kind() == rstd::io::ErrorKind { rstd::io::ErrorKind::NotFound })
                return Ok(DiscoverTweakState {});
            return Err(rstd::format("Could not read Discover preferences: {}", error));
        }
        if (!info->is_file())
            return Err("Discover preferences must be a regular file."_Str);
        auto file = rstd::fs::File::open(path);
        if (!file)
            return Err(rstd::format("Could not open Discover preferences: {}", file.unwrap_err()));
        Vec<u8> bytes;
        auto read = rstd::io::read_to_end_limited(*file, bytes, maximum_size);
        if (!read)
            return Err(rstd::format("Could not read Discover preferences: {}", read.unwrap_err()));
        const auto text = rstd::str_::from_utf8(bytes.as_slice());
        if (!text)
            return Err("Discover preferences are not UTF-8. The file was not changed."_Str);
        const auto fields = json::from_str(*text);
        if (!fields || !fields->is_object() || (*fields)["version"_str].as_u64() != Some(version))
            return Err("Unknown Discover preferences format. The file was not changed."_Str);

        DiscoverTweakState result;
        if (auto source = (*fields)["selected_source_id"_str].as_str())
            result.selected_source_id_ = String::make(*source);
        if (auto hidden = (*fields)["hidden_badges"_str].as_object()) {
            for (auto [source, list] : (*hidden)->iter()) {
                if (source->is_empty())
                    continue;
                auto values = read_values(*list);
                if (!values.is_empty())
                    (void)result.hidden_badges_.insert(source->clone(), rstd::move(values));
            }
        }
        if (const auto filters = (*fields)["filters"_str].as_object()) {
            for (auto [source, selection] : (*filters)->iter()) {
                if (!source->is_empty() && selection->is_object())
                    (void)result.filters_.insert(source->clone(), read_filter_selection(*selection));
            }
        }
        if (const auto sources = (*fields)["browser_helpers"_str].as_object()) {
            for (auto [source, value] : (*sources)->iter()) {
                const auto actions = value->as_object();
                if (source->is_empty() || !actions)
                    continue;
                auto choices = BrowserChoices::make();
                for (auto [action, entry] : (*actions)->iter()) {
                    const auto helper = entry->as_str();
                    if (!action->is_empty() && helper && !helper->is_empty())
                        (void)choices.insert(action->clone(), String::make(*helper));
                }
                if (!choices.is_empty())
                    (void)result.browser_helpers_.insert(source->clone(), rstd::move(choices));
            }
        }
        return Ok(rstd::move(result));
    }

    static auto save(ref<Path> path, const DiscoverTweakState &state) -> Result<empty, String> {
        auto hidden = json::Map::make();
        for (auto [source, ids] : state.hidden_badges_.iter())
            (void)hidden.insert(source->clone(), write_values(*ids));
        auto filters = json::Map::make();
        for (auto [source, selection] : state.filters_.iter())
            (void)filters.insert(source->clone(), write_filter_selection(*selection));
        auto helpers = json::Map::make();
        for (auto [source, choices] : state.browser_helpers_.iter()) {
            auto actions = json::Map::make();
            for (auto [action, helper] : choices->iter())
                (void)actions.insert(action->clone(), json::Value::String(helper->clone()));
            (void)helpers.insert(source->clone(), json::Value::Object(rstd::move(actions)));
        }
        auto fields = json::Map::make();
        (void)fields.insert("version"_Str, json::Value::Number(json::Number::from_u64(version)));
        (void)fields.insert("selected_source_id"_Str,
                            json::Value::String(state.selected_source_id_.clone()));
        (void)fields.insert("hidden_badges"_Str, json::Value::Object(rstd::move(hidden)));
        (void)fields.insert("filters"_Str, json::Value::Object(rstd::move(filters)));
        (void)fields.insert("browser_helpers"_Str, json::Value::Object(rstd::move(helpers)));
        auto text = json::to_string(json::Value::Object(rstd::move(fields)));
        if (text.len() > maximum_size)
            return Err("Discover preferences are too large."_Str);
        auto directory = rstd::fs::create_dir_all(path.parent().unwrap());
        if (!directory)
            return Err(rstd::format("Could not create UI configuration directory: {}",
                                    directory.unwrap_err()));
        auto written = rstd::fs::write_atomic(path, text.as_str().as_bytes());
        if (!written)
            return Err(
                rstd::format("Could not save Discover preferences: {}", written.unwrap_err()));
        return Ok(empty {});
    }

    static auto update(auto change) -> Result<DiscoverTweakState, String> {
        auto path = settings_path();
        if (!path)
            return Err(rstd::move(path).unwrap_err());
        auto state = load(path->as_path());
        if (!state || !change(*state))
            return state;
        auto written = save(path->as_path(), *state);
        if (!written)
            return Err(rstd::move(written).unwrap_err());
        return state;
    }

    static auto select(ref<str> source_id) -> Result<DiscoverTweakState, String> {
        return update([&](DiscoverTweakState &state) {
            if (source_id.is_empty() || state.selected_source_id() == source_id)
                return false;
            state.selected_source_id_ = String::make(source_id);
            return true;
        });
    }

    static auto set_filters(ref<str> source, const DiscoverFilters &filters,
                            bool selection_changed, bool modes_changed) -> Result<DiscoverTweakState, String> {
        return update([&](DiscoverTweakState &state) {
            update_filter_selection(state.filters_, source, filters, selection_changed, modes_changed);
            return true;
        });
    }

    static auto set_browser_helper(ref<str> source, ref<str> action, ref<str> helper)
        -> Result<DiscoverTweakState, String> {
        return update([&](DiscoverTweakState &state) {
            if (source.is_empty() || action.is_empty() || helper.is_empty() ||
                state.browser_helper(source, action) == helper)
                return false;
            if (auto choices = state.browser_helpers_.get_mut(source)) {
                (void)(*choices)->insert(String::make(action), String::make(helper));
            } else {
                auto first = BrowserChoices::make();
                (void)first.insert(String::make(action), String::make(helper));
                (void)state.browser_helpers_.insert(String::make(source), rstd::move(first));
            }
            return true;
        });
    }

    static auto set_badge(ref<str> source_id, ref<str> badge_id, bool visible)
        -> Result<DiscoverTweakState, String> {
        return update([&](DiscoverTweakState &state) {
            if (source_id.is_empty() || badge_id.is_empty() ||
                state.badge_visible(source_id, badge_id) == visible)
                return false;
            auto badges = state.hidden_badges_.get_mut(source_id);
            if (!visible) {
                if (badges)
                    (*badges)->push(String::make(badge_id));
                else {
                    Vec<String> first;
                    first.push(String::make(badge_id));
                    (void)state.hidden_badges_.insert(String::make(source_id), rstd::move(first));
                }
            } else {
                (*badges)->retain([&](const String &value) {
                    return value.as_str() != badge_id;
                });
                if ((*badges)->is_empty())
                    (void)state.hidden_badges_.remove(source_id);
            }
            return true;
        });
    }
};

export auto read_discover_tweak_state() -> Result<DiscoverTweakState, String> {
    auto path = settings_path();
    if (!path)
        return Err(rstd::move(path).unwrap_err());
    return DiscoverTweakStorage::load(path->as_path());
}

export auto save_discover_badge_visibility(ref<str> source_id, ref<str> badge_id, bool visible)
    -> Result<DiscoverTweakState, String> {
    return DiscoverTweakStorage::set_badge(source_id, badge_id, visible);
}

export auto save_discover_browser_helper(ref<str> source, ref<str> action, ref<str> helper)
    -> Result<DiscoverTweakState, String> {
    return DiscoverTweakStorage::set_browser_helper(source, action, helper);
}

export class DiscoverBrowserPreferences {
    String selected_source_id_;
    FilterSelections filters_ = FilterSelections::make();

  public:
    using Ptr = rstd::rc::Rc<DiscoverBrowserPreferences>;

    DiscoverBrowserPreferences() = default;
    explicit DiscoverBrowserPreferences(const DiscoverTweakState &stored)
        : selected_source_id_(stored.selected_source_id_.clone()) {
        for (auto [source, filters] : stored.filters_.iter())
            (void)filters_.insert(source->clone(), filters->clone());
    }

    auto selected_source_id() const -> ref<str> { return selected_source_id_.as_str(); }

    auto filters_for(ref<str> source) const -> Option<ref<DiscoverFilters>> { return filters_.get(source); }

    auto select(ref<str> source) -> Result<empty, String> {
        if (source.is_empty() || source == selected_source_id())
            return Ok(empty {});
        auto saved = DiscoverTweakStorage::select(source);
        if (!saved)
            return Err(rstd::move(saved).unwrap_err());
        selected_source_id_ = String::make(source);
        return Ok(empty {});
    }

    auto set_filters(ref<str> source, const DiscoverFilters &filters, bool selection_changed, bool modes_changed)
        -> Result<empty, String> {
        if (source.is_empty() || (!selection_changed && !modes_changed))
            return Ok(empty {});
        update_filter_selection(filters_, source, filters, selection_changed, modes_changed);
        auto saved = DiscoverTweakStorage::set_filters(source, filters, selection_changed, modes_changed);
        if (!saved)
            return Err(rstd::move(saved).unwrap_err());
        return Ok(empty {});
    }
};

export auto load_discover_browser_preferences() -> DiscoverBrowserPreferences::Ptr {
    auto stored = read_discover_tweak_state();
    if (!stored) {
        rstd::io::eprintln("Discover: {}", stored.unwrap_err());
        return rstd::rc::make_rc<DiscoverBrowserPreferences>();
    }
    return rstd::rc::make_rc<DiscoverBrowserPreferences>(*stored);
}
} // namespace waywallen::vui_ui
