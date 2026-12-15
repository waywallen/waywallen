export module waywallen.vui_ui:library.badge_settings;
import liunicode;
import rstd;
import rstd.json;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::path::Path;
using rstd::path::PathBuf;
using rstd::slice;
using rstd::time::SystemTime;
using JsonValue = rstd::json::Value;

export namespace waywallen::vui_ui {
enum class BadgeField { Tag,
                        ContentRating,
                        WallpaperType,
                        Resolution };

inline constexpr BadgeField badge_fields[] { BadgeField::Tag, BadgeField::ContentRating, BadgeField::WallpaperType, BadgeField::Resolution };

struct BadgeResolution {
    ref<str> name;
    u32 long_edge, short_edge;
};

inline constexpr BadgeResolution badge_resolutions[] {
    { "1080P"_str, u32(1920), u32(1080) },
    { "2K"_str, u32(2560), u32(1440) },
    { "4K"_str, u32(3840), u32(2160) },
    { "5K"_str, u32(5120), u32(2880) },
    { "8K"_str, u32(7680), u32(4320) },
};

inline auto badge_resolution(ref<str> name) -> Option<BadgeResolution> {
    for (const auto &tier : badge_resolutions)
        if (tier.name == name)
            return Some(BadgeResolution(tier));
    return None<BadgeResolution>();
}

inline constexpr auto badge_value_limit = usize(256);
inline constexpr auto badge_text_limit = usize(64);

struct BadgeRule {
    String id;
    bool enabled { true };
    BadgeField field { BadgeField::Tag };
    String value;
    String text;
    Option<BadgeResolution> resolution;
    Vec<unsigned> pattern;

    auto clone() const -> BadgeRule {
        return { id.clone(), enabled, field, value.clone(), text.clone(), resolution, pattern.clone() };
    }
};
} // namespace waywallen::vui_ui

export template <>
struct rstd::Impl<rstd::clone::Clone, waywallen::vui_ui::BadgeRule>
    : rstd::DefaultInImpl<rstd::clone::Clone, waywallen::vui_ui::BadgeRule> {
    auto clone() const -> waywallen::vui_ui::BadgeRule { return this->self().clone(); }
};

namespace waywallen::vui_ui {
namespace {
constexpr auto settings_file = "wallpaper-badges.json"_str;
constexpr auto max_file_size = usize(128 * 1024);
constexpr auto settings_version = u64(2);

auto field_name(BadgeField field) -> ref<str> {
    switch (field) {
    case BadgeField::Tag:
        return "tag"_str;
    case BadgeField::ContentRating:
        return "content_rating"_str;
    case BadgeField::WallpaperType:
        return "wp_type"_str;
    case BadgeField::Resolution:
        return "resolution"_str;
    }
    return ""_str;
}

auto field_from_name(ref<str> name) -> Option<BadgeField> {
    for (auto field : badge_fields)
        if (field_name(field) == name)
            return Some(field);
    return None<BadgeField>();
}

auto js_space(char32_t cp) -> bool {
    return (cp >= 0x09 && cp <= 0x0d) || cp == 0x20 || cp == 0xa0 || cp == 0x1680 ||
           (cp >= 0x2000 && cp <= 0x200a) || cp == 0x2028 || cp == 0x2029 || cp == 0x202f ||
           cp == 0x205f || cp == 0x3000 || cp == 0xfeff;
}

auto trim_js(ref<str> value) -> ref<str> {
    auto points = value.char_indices();
    auto first = value.len();
    auto last = first;
    while (auto point = points.next()) {
        if (js_space(rstd::get<1>(*point).to_primitive()))
            continue;
        if (first == value.len())
            first = rstd::get<0>(*point);
        last = value.len() - points.as_str().len();
    }
    return value.get(first, last).unwrap();
}

auto valid_string(ref<str> value, usize limit, bool badge_text) -> bool {
    if (trim_js(value).is_empty())
        return false;
    auto units = usize(0);
    for (auto item : value.chars()) {
        const auto cp = item.to_primitive();
        if (badge_text && (cp <= 0x1f || cp == 0x7f))
            return false;
        units += usize(cp > 0xffff ? 2 : 1);
        if (units > limit)
            return false;
    }
    return true;
}

auto valid_rule(BadgeField field, ref<str> value, ref<str> text) -> bool {
    if (field == BadgeField::Resolution)
        return badge_resolution(value).is_some() && valid_string(text, badge_text_limit, true);
    return !field_name(field).is_empty() && valid_string(value, badge_value_limit, false) &&
           valid_string(text, badge_text_limit, true);
}

auto lowercase_points(ref<str> value) -> Vec<unsigned> {
    const auto points = liunicode::decode_utf8(value).unwrap();
    return liunicode::convert_case(points.as_slice(), liunicode::Case::Lower).unwrap();
}

auto matches_pattern(slice<unsigned> value, slice<unsigned> pattern) -> bool {
    usize index {}, step {}, retry {};
    Option<usize> star;
    while (index < value.len()) {
        if (step < pattern.len() && pattern[step] == '*') {
            star = Some(step++);
            retry = index;
        } else if (step < pattern.len() && (pattern[step] == '?' || pattern[step] == value[index])) {
            ++index;
            ++step;
        } else if (star) {
            step = *star + usize(1);
            index = ++retry;
        } else {
            return false;
        }
    }
    while (step < pattern.len() && pattern[step] == '*')
        ++step;
    return step == pattern.len();
}

auto settings_dir() -> Result<PathBuf, String> {
    if (const auto dirs = rstd::dirs::BaseDirs::detect())
        if (const auto config = dirs->config_dir())
            return Ok(PathBuf::from(*config).join("waywallen-vui"_str));
    return Err("Could not locate UI configuration directory."_Str);
}
} // namespace

export class BadgeSettings {
    Vec<BadgeRule> rules_;
    bool enabled_ { true };
    u64 serial_ {};

    explicit BadgeSettings(bool enabled) : enabled_(enabled) {}

    static auto make_rule(String id, bool enabled, BadgeField field, ref<str> value, ref<str> text) -> BadgeRule {
        auto rule = BadgeRule { rstd::move(id), enabled, field, String::make(value), String::make(text), {}, {} };
        if (field == BadgeField::Resolution)
            rule.resolution = badge_resolution(value);
        else
            rule.pattern = lowercase_points(value);
        return rule;
    }

    void add_resolution_defaults() {
        auto add = [&](ref<str> id, ref<str> name) {
            if (rules_.len() >= max_rules)
                return;
            for (const auto &rule : rules_.as_slice())
                if (rule.id.as_str() == id || rule.text.as_str() == name ||
                    (rule.resolution && rule.resolution->name == name))
                    return;
            rules_.push(make_rule(String::make(id), true, BadgeField::Resolution, name, name));
        };
        add("resolution-4k"_str, "4K"_str);
        add("resolution-8k"_str, "8K"_str);
    }

    auto best_resolution(u32 width, u32 height) const -> Option<usize> {
        const auto longer = rstd::cmp::max(width, height);
        const auto shorter = rstd::cmp::min(width, height);
        Option<usize> best;
        for (auto i = usize(0); i < rules_.len(); ++i) {
            const auto &rule = rules_[i];
            if (!rule.enabled || !rule.resolution)
                continue;
            const auto &tier = *rule.resolution;
            if (longer >= tier.long_edge && shorter >= tier.short_edge &&
                (!best || tier.long_edge > rules_[*best].resolution->long_edge))
                best = Some(i);
        }
        return best;
    }

    auto find_rule(ref<str> id) const -> Option<usize> {
        for (auto i = usize(0); i < rules_.len(); ++i)
            if (rules_[i].id.as_str() == id)
                return Some(i);
        return None<usize>();
    }

    auto create_id() -> String {
        const auto now = SystemTime::now().as_unix_time();
        while (true) {
            auto id = rstd::format("{}-{}-{}", now.seconds, now.nanoseconds, ++serial_);
            if (!find_rule(id.as_str()))
                return id;
        }
    }

    static auto load(ref<Path> path) -> Result<BadgeSettings, String>;

    friend auto read_badge_settings() -> Result<BadgeSettings, String>;
    friend auto save_badge_settings(const BadgeSettings &value) -> Result<empty, String>;

  public:
    static constexpr auto max_rules = usize(32);

    BadgeSettings() {
        rules_.push(make_rule("ai"_Str, true, BadgeField::Tag, "AI-generated"_str, "AI"_str));
        add_resolution_defaults();
    }

    auto clone() const -> BadgeSettings {
        auto result = BadgeSettings(enabled_);
        result.rules_ = rules_.clone();
        result.serial_ = serial_;
        return result;
    }

    auto rules() const -> slice<BadgeRule> { return rules_.as_slice(); }
    auto enabled() const -> bool { return enabled_; }
    void set_enabled(bool enabled) { enabled_ = enabled; }

    auto can_upsert(ref<str> id, BadgeField field, ref<str> value, ref<str> text) const -> bool {
        return (rules_.len() < max_rules || (!id.is_empty() && find_rule(id))) &&
               valid_rule(field, trim_js(value), trim_js(text));
    }

    auto upsert(ref<str> id, BadgeField field, ref<str> value, ref<str> text) -> bool {
        if (!can_upsert(id, field, value, text))
            return false;
        const auto index = find_rule(id);
        const bool enabled = !index || rules_[*index].enabled;
        auto next = make_rule(id.is_empty() ? create_id() : String::make(id), enabled, field, trim_js(value), trim_js(text));
        if (index)
            rules_[*index] = rstd::move(next);
        else
            rules_.push(rstd::move(next));
        return true;
    }

    auto set_rule_enabled(ref<str> id, bool enabled) -> bool {
        const auto index = find_rule(id);
        if (!index)
            return false;
        rules_[*index].enabled = enabled;
        return true;
    }

    auto remove(ref<str> id) -> bool {
        auto first = find_rule(id);
        if (!first)
            return false;
        const auto key = String::make(id);
        for (auto i = rules_.len(); i > *first;) {
            --i;
            if (rules_[i].id.as_str() != key.as_str())
                continue;
            rules_.remove(i);
        }
        return true;
    }

    auto labels_for(slice<String> tags, ref<str> content_rating, ref<str> wallpaper_type, u32 width, u32 height) const -> Vec<String> {
        Vec<String> labels;
        if (!enabled_)
            return labels;
        const auto resolution = best_resolution(width, height);
        Option<Vec<Vec<unsigned>>> lowered_tags;
        Option<Vec<unsigned>> lowered_rating, lowered_type;
        for (auto i = usize(0); i < rules_.len(); ++i) {
            const auto &rule = rules_[i];
            if (!rule.enabled)
                continue;
            auto pattern = rule.pattern.as_slice();
            bool matched = false;
            if (rule.field == BadgeField::Resolution) {
                matched = resolution == Some(i);
            } else if (rule.field == BadgeField::Tag) {
                if (!lowered_tags) {
                    lowered_tags.insert(Vec<Vec<unsigned>>::with_capacity(tags.len()));
                    for (const auto &tag : tags)
                        lowered_tags->push(lowercase_points(tag.as_str()));
                }
                for (const auto &tag : *lowered_tags) {
                    if (!matches_pattern(tag.as_slice(), pattern))
                        continue;
                    matched = true;
                    break;
                }
            } else {
                const auto rating = rule.field == BadgeField::ContentRating;
                auto &lowered = rating ? lowered_rating : lowered_type;
                if (!lowered)
                    lowered.insert(lowercase_points(rating ? content_rating : wallpaper_type));
                matched = matches_pattern(lowered->as_slice(), pattern);
            }
            if (!matched)
                continue;
            bool duplicate = false;
            for (const auto &label : labels)
                if (rule.text.as_str() == label.as_str()) {
                    duplicate = true;
                    break;
                }
            if (!duplicate)
                labels.push(rule.text.clone());
        }
        return labels;
    }
};

auto BadgeSettings::load(ref<Path> path) -> Result<BadgeSettings, String> {
    auto metadata = rstd::fs::symlink_metadata(path);
    if (!metadata) {
        const auto error = metadata.unwrap_err();
        if (error.kind() == rstd::io::ErrorKind { rstd::io::ErrorKind::NotFound })
            return Ok(BadgeSettings {});
        return Err(rstd::format("Could not read badge settings: {}", error));
    }
    if (!metadata->file_type().is_file())
        return Err("Badge settings must be a regular file."_Str);
    auto file = rstd::fs::File::open(path);
    if (!file)
        return Err(rstd::format("Could not open badge settings: {}", file.unwrap_err()));
    Vec<u8> bytes;
    auto read = rstd::io::read_to_end_limited(*file, bytes, max_file_size);
    if (!read)
        return Err(rstd::format("Could not read badge settings: {}", read.unwrap_err()));
    const auto source = rstd::str_::from_utf8(bytes.as_slice());
    if (!source)
        return Err("Badge settings are not UTF-8. The file was not changed."_Str);
    const auto json = rstd::json::from_str(*source);
    if (!json || !json->is_object())
        return Ok(BadgeSettings(true));
    const auto version = json->get("version"_str);
    const auto legacy = !version || (**version).as_u64() == Some(u64(1));
    if (!legacy && (**version).as_u64() != Some(settings_version))
        return Err("Unknown badge settings version. The file was not changed."_Str);
    auto result = BadgeSettings((*json)["enabled"_str].as_bool().unwrap_or(true));
    const auto rows = (*json)["rules"_str].as_array();
    if (!rows)
        return Ok(rstd::move(result));
    const auto &array = **rows;
    for (auto i = usize(0); i < array.len() && i < max_rules; ++i) {
        const auto &item = array[i];
        const auto id = item["id"_str].as_str();
        const auto name = item["field"_str].as_str();
        const auto field = name ? field_from_name(*name) : None<BadgeField>();
        const auto value = item["value"_str].as_str();
        const auto text = item["text"_str].as_str();
        if (!id || id->is_empty() || !field || !value || !text || !valid_rule(*field, *value, *text))
            continue;
        result.rules_.push(make_rule(String::make(*id), item["enabled"_str].as_bool().unwrap_or(true), *field, *value, *text));
    }
    if (legacy)
        result.add_resolution_defaults();
    return Ok(rstd::move(result));
}

export auto read_badge_settings() -> Result<BadgeSettings, String> {
    auto dir = settings_dir();
    if (!dir)
        return Err(rstd::move(dir).unwrap_err());
    return BadgeSettings::load(dir->join(settings_file).as_path());
}

export auto save_badge_settings(const BadgeSettings &value) -> Result<empty, String> {
    auto dir = settings_dir();
    if (!dir)
        return Err(rstd::move(dir).unwrap_err());
    const auto path = dir->join(settings_file);
    auto existing = BadgeSettings::load(path.as_path());
    if (!existing)
        return Err(rstd::move(existing).unwrap_err());

    auto array = rstd::json::Array::make();
    for (const auto &rule : value.rules()) {
        auto item = JsonValue::Null();
        item["id"_str] = JsonValue::String(rule.id.clone());
        item["enabled"_str] = JsonValue::Bool(rule.enabled);
        item["field"_str] = JsonValue::String(String::make(field_name(rule.field)));
        item["value"_str] = JsonValue::String(rule.value.clone());
        item["text"_str] = JsonValue::String(rule.text.clone());
        array.push(rstd::move(item));
    }
    auto json = JsonValue::Null();
    json["version"_str] = JsonValue::Number(rstd::json::Number::from_u64(settings_version));
    json["enabled"_str] = JsonValue::Bool(value.enabled());
    json["rules"_str] = JsonValue::Array(rstd::move(array));
    const auto output = rstd::json::to_string(json);
    if (output.len() > max_file_size)
        return Err("Badge settings are too large."_Str);

    auto created = rstd::fs::create_dir_all(dir->as_path());
    if (!created)
        return Err(rstd::format("Could not create UI configuration directory: {}", created.unwrap_err()));
    auto written = rstd::fs::write_atomic(path.as_path(), output.as_str().as_bytes());
    if (!written)
        return Err(rstd::format("Could not save badge settings: {}", written.unwrap_err()));
    return Ok(empty {});
}
} // namespace waywallen::vui_ui
