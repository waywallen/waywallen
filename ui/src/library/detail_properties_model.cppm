export module waywallen.vui_ui:library.detail_properties_model;
import :backend.plugin_translation;
import :library.detail_properties_condition;
import rstd;
import rstd.json;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::sync::Arc;
namespace json = rstd::json;

namespace waywallen::vui_ui {
export struct WallpaperPropertyEdit {
    String key;
    Option<String> value;
};

export struct WallpaperPropertyColor {
    u8 red {}, green {}, blue {}, alpha { 255 };
    bool has_alpha {};

    static auto from_wire(ref<str> wire) -> WallpaperPropertyColor {
        u8 channels[] { u8(0), u8(0), u8(0), u8(255) };
        usize start {}, offset {}, count {};
        bool valid = true;
        const auto channel = [&] {
            if (start == offset)
                return;
            auto number = rstd::from_str<f64>(wire->get(start, offset).unwrap());
            if (!number || !number->is_finite())
                valid = false;
            else if (count < usize(4)) {
                const auto value = rstd::cmp::max(f64(0), rstd::cmp::min(f64(1), f64(*number)));
                channels[count.to_primitive()] = u8(static_cast<unsigned>(value.to_primitive() * 255 + .5));
            }
            ++count;
        };
        for (const auto character : wire->chars()) {
            const auto next = offset + character.len_utf8();
            if (character.is_whitespace()) {
                channel();
                start = next;
            }
            offset = next;
        }
        channel();
        const bool alpha_supported = count >= usize(4);
        if (!valid || count < usize(3))
            return { .has_alpha = alpha_supported };
        return { channels[0], channels[1], channels[2], channels[3], alpha_supported };
    }

    auto to_wire() const -> String {
        const auto scale = [](u8 channel) {
            return f64(channel.to_primitive() / 255.0);
        };
        if (has_alpha)
            return rstd::format("{:.4f} {:.4f} {:.4f} {:.4f}", scale(red), scale(green), scale(blue), scale(alpha));
        return rstd::format("{:.4f} {:.4f} {:.4f}", scale(red), scale(green), scale(blue));
    }
};

export enum class WallpaperPropertyKind { Group,
                                          GroupEnd,
                                          Image,
                                          Divider,
                                          Text,
                                          Boolean,
                                          Slider,
                                          Color,
                                          Choice,
                                          String,
                                          SceneTexture,
                                          Unsupported };
export enum class BuiltinProperty { None,
                                    Scheme,
                                    Audio,
                                    Speed,
                                    Parallax };

export struct WallpaperPropertyChoice {
    json::Value raw;
    String wire;
    PluginText label;
};

export struct WallpaperPropertyImage {
    String path;
    bool fit {};
};

export struct WallpaperPropertyDivider {
    bool harmonic_drift {};
    Option<WallpaperPropertyColor> color;
};

export struct WallpaperProperty {
    String key, type, default_wire, suffix;
    PluginText label;
    BuiltinProperty builtin {};
    WallpaperPropertyKind kind {};
    WallpaperPropertyCondition condition;
    Option<json::Value> default_value;
    Vec<WallpaperPropertyChoice> choices;
    WallpaperPropertyImage image;
    WallpaperPropertyDivider divider;
    usize group_size {};
    f64 order, minimum, maximum { 1 }, step;
    int precision {};

    auto editable_value() const -> bool {
        return kind != WallpaperPropertyKind::Group && kind != WallpaperPropertyKind::GroupEnd &&
               kind != WallpaperPropertyKind::Image && kind != WallpaperPropertyKind::Divider &&
               kind != WallpaperPropertyKind::Text;
    }
};

namespace {
auto field(const json::Value &object, ref<str> key) -> const json::Value & {
    static const auto missing = json::Value::Null();
    const auto found = object.get(key);
    return found ? **found : missing;
}

auto as_string(const json::Value &value, ref<str> fallback = ""_str) -> ref<str> {
    const auto text = value.as_str();
    return text && !(*text)->is_empty() ? *text : fallback;
}

auto number(const json::Value &value, f64 fallback = f64(0)) -> f64 {
    const auto result = value.as_f64();
    return result ? *result : fallback;
}

auto as_number(ref<str> wire) -> Option<json::Value> {
    const auto parsed = rstd::from_str<f64>(wire->trim());
    if (!parsed || !parsed->is_finite())
        return None();
    const auto represented = json::Number::from_f64(*parsed);
    return represented ? Some(json::Value::Number(*represented)) : None<json::Value>();
}

auto boolean(const json::Value &value) -> bool {
    const auto result = value.as_bool();
    return result && *result;
}

auto property_label(ref<str> fallback, const json::Value &translated) -> PluginText {
    auto plugin = as_string(field(translated, "pluginId"_str));
    auto key = as_string(field(translated, "msgid"_str));
    if (plugin->is_empty() || key->is_empty())
        return { .literal = String::make(fallback) };
    Vec<String> arguments;
    if (const auto list = field(translated, "arguments"_str).as_array())
        for (const auto &arg : **list)
            arguments.push(String::make(as_string(arg)));
    return { .literal = String::make(fallback),
             .message = Some(PluginMessage { String::make(plugin), String::make(key), rstd::move(arguments) }) };
}

auto wire_value(const json::Value &value) -> String {
    if (value.is_boolean())
        return boolean(value) ? "true"_Str : "false"_Str;
    if (auto n = value.as_f64())
        return rstd::format("{:.17g}", *n);
    if (auto string = value.as_str())
        return String::make(*string);
    if (auto items = value.as_array()) {
        String result;
        for (const auto &item : **items) {
            if (!result.is_empty())
                result.push_ascii(u8(' '));
            result.push_str(rstd::format("{:.4f}", number(item)).as_str());
        }
        return result;
    }
    return {};
}

auto kind_of(ref<str> type) -> WallpaperPropertyKind {
    if (type == "group"_str)
        return WallpaperPropertyKind::Group;
    if (type == "groupend"_str)
        return WallpaperPropertyKind::GroupEnd;
    if (type == "image"_str)
        return WallpaperPropertyKind::Image;
    if (type == "divider"_str)
        return WallpaperPropertyKind::Divider;
    if (type == "text"_str)
        return WallpaperPropertyKind::Text;
    if (type == "bool"_str)
        return WallpaperPropertyKind::Boolean;
    if (type == "slider"_str)
        return WallpaperPropertyKind::Slider;
    if (type == "color"_str)
        return WallpaperPropertyKind::Color;
    if (type == "combo"_str)
        return WallpaperPropertyKind::Choice;
    if (type == "textinput"_str)
        return WallpaperPropertyKind::String;
    if (type == "scenetexture"_str)
        return WallpaperPropertyKind::SceneTexture;
    return WallpaperPropertyKind::Unsupported;
}

struct Predefined {
    ref<str> key, type, initial;
    BuiltinProperty index;
};

constexpr Predefined predefined[] {
    { "waywallen.scheme_color"_str, "color"_str, "0.0000 0.0000 0.0000 1.0000"_str, BuiltinProperty::Scheme },
    { "waywallen.enable_audio"_str, "bool"_str, "true"_str, BuiltinProperty::Audio },
    { "waywallen.playback_speed"_str, "slider"_str, "100"_str, BuiltinProperty::Speed },
    { "waywallen.mouse_parallax"_str, "bool"_str, "true"_str, BuiltinProperty::Parallax },
};

auto parse_property(ref<str> key, const json::Value &specification, const Predefined *builtin = nullptr)
    -> WallpaperProperty {
    WallpaperProperty row {
        .key = String::make(key),
        .label = property_label(as_string(field(specification, "text"_str), builtin ? ""_str : key),
                                field(specification, "localized_text"_str)),
        .builtin = builtin ? builtin->index : BuiltinProperty::None,
        .order = number(field(specification, "order"_str), number(field(specification, "index"_str))),
        .minimum = number(field(specification, "min"_str)),
        .maximum = number(field(specification, "max"_str), f64(1)),
        .step = number(field(specification, "step"_str)),
    };
    for (auto c : as_string(field(specification, "type"_str), builtin ? builtin->type : "text"_str)->chars()) {
        const auto value = c.to_primitive();
        if (value >= 'A' && value <= 'Z')
            row.type.push_ascii(u8(value + 'a' - 'A'));
        else
            row.type.push(c);
    }
    row.kind = kind_of(row.type.as_str());
    row.suffix = String::make(as_string(field(specification, "suffix"_str)));
    if (!builtin)
        row.condition = WallpaperPropertyCondition(as_string(field(specification, "condition"_str)));
    if (row.kind == WallpaperPropertyKind::Image) {
        const auto path = as_string(field(specification, "image"_str));
        if (path.starts_with("/"_str) && !path.contains("\0"_str))
            row.image.path = String::make(path);
        row.image.fit = as_string(field(specification, "alignment"_str)) == "fit"_str;
    }
    if (row.kind == WallpaperPropertyKind::Divider) {
        row.divider.harmonic_drift = as_string(field(specification, "style"_str)) == "harmonicdrift"_str;
        const auto color = as_string(field(specification, "color"_str));
        if (!color.is_empty())
            row.divider.color = Some(WallpaperPropertyColor::from_wire(color));
    }
    if (!row.editable_value())
        return row;
    if (row.kind == WallpaperPropertyKind::Slider) {
        const auto fraction = field(specification, "fraction"_str).as_bool();
        const bool integer = fraction && !*fraction;
        const bool fractional = fraction && *fraction;
        row.precision = fractional || row.maximum <= f64(10) ? 3 : 0;
        if (integer) {
            row.precision = 0;
        } else if (auto explicit_precision = field(specification, "precision"_str).as_f64()) {
            const auto value = explicit_precision->to_primitive();
            row.precision = value < 0 ? 0 : (value > 15 ? 15 : static_cast<int>(value));
        } else if (row.step > f64(0)) {
            auto decimal = rstd::format("{:.15f}", row.step);
            bool after_point = false;
            int digits {}, significant {};
            for (auto byte : decimal.as_str()->as_bytes()) {
                if (after_point) {
                    ++digits;
                    if (byte != u8('0'))
                        significant = digits;
                }
                if (byte == u8('.'))
                    after_point = true;
            }
            row.precision = significant == 0 && row.step < f64(1) ? 15 : significant;
        }
        if (row.step <= f64(0))
            row.step = f64(integer || (!fractional && row.precision == 0) ? 1 : 0);
    }
    if (row.kind == WallpaperPropertyKind::Choice) {
        if (const auto choices = field(specification, "options"_str).as_array(); !builtin && choices)
            for (const auto &choice : **choices) {
                auto &actual = field(choice, "value"_str);
                auto value = wire_value(actual);
                auto label = property_label(as_string(field(choice, "label"_str), value.as_str()),
                                            field(choice, "localized_label"_str));
                row.choices.push({ actual.clone(), rstd::move(value), rstd::move(label) });
            }
        if (row.choices.is_empty())
            row.kind = WallpaperPropertyKind::Unsupported;
    }
    if (const auto value = specification.get("value"_str)) {
        row.default_value = Some((*value)->clone());
        if (!(*value)->is_null()) {
            if (row.kind == WallpaperPropertyKind::Boolean)
                row.default_wire = boolean(**value) ? "true"_Str : "false"_Str;
            else if (row.kind == WallpaperPropertyKind::Slider)
                row.default_wire = rstd::format("{:.17g}", number(**value));
            else
                row.default_wire = wire_value(**value);
        }
    }
    if (builtin && row.default_wire.is_empty())
        row.default_wire = String::make(builtin->initial);
    if (builtin && !row.default_value) {
        if (row.kind == WallpaperPropertyKind::Boolean)
            row.default_value = Some(json::Value::Bool(row.default_wire.as_str() == "true"_str));
        else if (row.kind == WallpaperPropertyKind::Slider)
            row.default_value = as_number(row.default_wire.as_str());
        else
            row.default_value = Some(json::Value::String(row.default_wire.clone()));
    }
    return row;
}

auto condition_value(const WallpaperProperty &row, ref<str> wire) -> Option<json::Value> {
    if (row.kind == WallpaperPropertyKind::Choice)
        for (const auto &option : row.choices) {
            if (option.wire.as_str() == wire)
                return Some(option.raw.clone());
        }
    if (row.kind == WallpaperPropertyKind::Boolean || (row.default_value && row.default_value->is_boolean())) {
        if (wire == "true"_str)
            return Some(json::Value::Bool(true));
        if (wire == "false"_str)
            return Some(json::Value::Bool(false));
        return None();
    }
    if (row.kind == WallpaperPropertyKind::Slider || (row.default_value && row.default_value->is_number()))
        return as_number(wire);
    return Some(json::Value::String(String::make(wire)));
}
} // namespace

export struct WallpaperPropertySchema {
    using Ptr = Arc<WallpaperPropertySchema>;
    Vec<WallpaperProperty> rows;

    static auto read(ref<str> serialized) -> Ptr {
        auto parsed = json::from_str(serialized);
        auto record = parsed ? rstd::move(parsed).unwrap() : json::Value::Null();
        Vec<WallpaperProperty> rows, user;
        for (const auto &builtin : predefined)
            if (builtin.index == BuiltinProperty::Scheme || record.get(builtin.key))
                rows.push(parse_property(builtin.key, field(record, builtin.key), &builtin));
        if (auto fields = record.as_object())
            for (auto [key, specification] : (*fields)->iter()) {
                bool builtin = false;
                for (const auto &item : predefined)
                    if (key->as_str() == item.key) {
                        builtin = true;
                        break;
                    }
                if (!builtin)
                    user.push(parse_property(key->as_str(), *specification));
            }
        rstd::slice_::sort_by(user.as_mut_slice().as_mut_ref(), [](const WallpaperProperty &a, const WallpaperProperty &b) {
            return a.order < b.order ? rstd::strong_ordering::less : (a.order > b.order ? rstd::strong_ordering::greater : rstd::strong_ordering::equal);
        });
        Option<usize> group;
        for (auto row : rstd::move(user).into_iter()) {
            if (row.kind == WallpaperPropertyKind::GroupEnd) {
                group = None();
                continue;
            }
            if (row.kind == WallpaperPropertyKind::Image && row.image.path.is_empty())
                continue;
            if (row.kind == WallpaperPropertyKind::Group)
                group = Some(rows.len());
            else if (group)
                ++rows[*group].group_size;
            rows.push(rstd::move(row));
        }
        return Arc<WallpaperPropertySchema>::make(WallpaperPropertySchema { rstd::move(rows) });
    }
};

export class WallpaperPropertyProjection {
    json::Map overrides_;

  public:
    using Ptr = Arc<WallpaperPropertyProjection>;
    WallpaperPropertySchema::Ptr schema;
    Vec<bool> matches;

    WallpaperPropertyProjection(WallpaperPropertySchema::Ptr parsed, const Option<Arc<json::Value>> &snapshot,
                                slice<WallpaperPropertyEdit> pending) : schema(rstd::move(parsed)) {
        if (snapshot) {
            if (const auto fields = (*snapshot)->as_object())
                for (auto [key, value] : (*fields)->iter())
                    if (value->is_string())
                        overrides_.insert(key->clone(), value->clone());
        }
        for (const auto &edit : pending) {
            if (edit.value)
                overrides_.insert(edit.key.clone(), json::Value::String(edit.value->clone()));
            else
                (void)overrides_.remove(edit.key.as_str());
        }
        json::Map values;
        for (const auto &row : schema->rows) {
            if (!row.editable_value())
                continue;
            const auto current = overrides_.get(row.key.as_str());
            if (current) {
                auto value = condition_value(row, as_string(**current));
                if (value)
                    values.insert(row.key.clone(), rstd::move(value).unwrap());
            } else if (row.default_value) {
                values.insert(row.key.clone(), row.default_value->clone());
            }
        }
        for (const auto &row : schema->rows)
            matches.push(row.condition.visible(values));
        for (usize i; i < schema->rows.len(); ++i) {
            const auto &row = schema->rows[i];
            if (row.kind != WallpaperPropertyKind::Group || !matches[i])
                continue;
            matches[i] = false;
            for (usize child = i + usize(1); child <= i + row.group_size; ++child)
                if (matches[child]) {
                    matches[i] = true;
                    break;
                }
        }
    }

    auto wire(const WallpaperProperty &row) const -> ref<str> {
        if (const auto value = overrides_.get(row.key.as_str()))
            return *(*value)->as_str();
        return row.default_wire.as_str();
    }

    auto changed(const WallpaperProperty &row) const -> bool {
        return row.editable_value() && overrides_.get(row.key.as_str()).is_some();
    }
};
} // namespace waywallen::vui_ui
