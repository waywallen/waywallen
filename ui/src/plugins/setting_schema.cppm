export module waywallen.vui_ui:plugins.setting_schema;
import :backend.plugin_translation;
import rstd;
import waywallen.control;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::sync::Arc;

namespace waywallen::vui_ui {
export enum class RendererSettingControl { Text,
                                           Number,
                                           Switch,
                                           Slider,
                                           Choice,
                                           Resolution,
                                           RenderNode };
export enum class RendererResolution { Auto,
                                       Custom,
                                       Origin,
                                       HD,
                                       FHD,
                                       QHD,
                                       UHD };

export struct RendererSettingRange {
    double minimum {}, maximum {}, step {};
    bool integer {};
};
export struct RendererSettingChoice {
    String value;
    PluginText label;
};
export struct RendererResolutionChoice {
    RendererResolution preset;
    ref<str> value;
};

export struct RendererSetting {
    String key, initial;
    PluginText label, description;
    RendererSettingControl control { RendererSettingControl::Text };
    RendererSettingRange range;
    Vec<RendererSettingChoice> choices;
    Vec<RendererResolutionChoice> resolutions;
    bool identity {}, integer {}, unsigned_number {};
};

export struct RendererSettingGroup {
    String key;
    PluginText label;
    Vec<RendererSetting> fields;
};

export struct RendererSettingSchema {
    using Ptr = Arc<RendererSettingSchema>;
    String component_name;
    Vec<RendererSettingGroup> groups;

    auto field(ref<str> key) const -> const RendererSetting * {
        for (const auto &group : groups)
            for (const auto &row : group.fields)
                if (row.key.as_str() == key)
                    return rstd::addressof(row);
        return nullptr;
    }
};

namespace {
auto dotted_key(ref<str> value) -> bool {
    bool dot {};
    for (auto c : value->chars()) {
        if (c.is_whitespace())
            return false;
        dot = dot || c.to_primitive() == '.';
    }
    return dot;
}

auto readable_key(ref<str> raw) -> String {
    String label;
    bool first = true;
    for (auto c : raw->chars()) {
        if (c.to_primitive() == '_') {
            label.push_ascii(u8(' '));
            first = true;
            continue;
        }
        if (first && c.to_primitive() >= 'a' && c.to_primitive() <= 'z')
            label.push_ascii(u8(c.to_primitive() - 'a' + 'A'));
        else
            label.push(c);
        first = false;
    }
    return label;
}

auto project_label(const Option<Box<control::M_PluginMessage>> &message, ref<str> legacy, String fallback)
    -> PluginText {
    if (message && !(*message)->f_msgid.is_empty() && !(*message)->f_plugin_id.is_empty())
        return read_plugin_text(message, legacy);
    return { .literal = legacy->is_empty() || dotted_key(legacy) ? rstd::move(fallback) : String::make(legacy) };
}

auto finite_number(ref<str> value) -> Option<f64> {
    auto parsed = rstd::from_str<f64>(value);
    return parsed && parsed->is_finite() ? Some(f64(*parsed)) : None<f64>();
}

auto project_field(const control::M_SettingSchema &wire) -> RendererSetting {
    using Type = control::E_SettingValueType;
    const auto type = static_cast<Type>(wire.f_type.to_primitive());
    RendererSetting row {
        .key = wire.f_key.clone(),
        .initial = wire.f_default_value.clone(),
        .label = project_label(wire.f_label, wire.f_label_key.as_str(), readable_key(wire.f_key.as_str())),
        .description = project_label(wire.f_description, wire.f_description_key.as_str(), {}),
        .identity = wire.f_identity,
        .integer = type == Type::v_SETTING_VALUE_TYPE_I32 || type == Type::v_SETTING_VALUE_TYPE_U32,
        .unsigned_number = type == Type::v_SETTING_VALUE_TYPE_U32,
    };
    if (row.key.as_str() == "render_node"_str) {
        row.control = RendererSettingControl::RenderNode;
    } else if (row.key.as_str() == "resolution"_str) {
        row.control = RendererSettingControl::Resolution;
        static constexpr RendererResolutionChoice presets[] {
            { RendererResolution::Auto, "-2"_str },
            { RendererResolution::Custom, "-1"_str },
            { RendererResolution::Origin, "0"_str },
            { RendererResolution::HD, "1"_str },
            { RendererResolution::FHD, "2"_str },
            { RendererResolution::QHD, "3"_str },
            { RendererResolution::UHD, "4"_str },
        };
        auto from = rstd::from_str<i32>(wire.f_min.as_str()).unwrap_or(i32(0));
        auto to = rstd::from_str<i32>(wire.f_max.as_str()).unwrap_or(i32(4));
        for (const auto &preset : presets) {
            if (wire.f_choices.is_empty()) {
                auto value = rstd::from_str<i32>(preset.value).unwrap();
                if (value >= from && value <= to)
                    row.resolutions.push(RendererResolutionChoice(preset));
            } else
                for (const auto &configured : wire.f_choices)
                    if (configured.as_str() == preset.value) {
                        row.resolutions.push(RendererResolutionChoice(preset));
                        break;
                    }
        }
    } else if (!wire.f_choices.is_empty()) {
        row.control = RendererSettingControl::Choice;
        for (usize i {}; i < wire.f_choices.len(); ++i) {
            const auto &choice = wire.f_choices[i];
            const auto *message = i < wire.f_choice_labels.len() ? rstd::addressof(*wire.f_choice_labels[i]) : nullptr;
            PluginText label { .literal = choice.clone() };
            if (message && !message->f_msgid.is_empty() && !message->f_plugin_id.is_empty())
                label = { .message = Some(PluginMessage { message->f_plugin_id.clone(), message->f_msgid.clone(), message->f_arguments.clone() }) };
            row.choices.push({ choice.clone(), rstd::move(label) });
        }
    } else if (type == Type::v_SETTING_VALUE_TYPE_BOOL) {
        row.control = RendererSettingControl::Switch;
    } else if (row.integer || type == Type::v_SETTING_VALUE_TYPE_F32) {
        const auto lower = finite_number(wire.f_min.as_str()), upper = finite_number(wire.f_max.as_str());
        if (lower && upper && *upper > *lower && (!row.integer || *upper - *lower <= f64(1000))) {
            const auto step = finite_number(wire.f_step.as_str());
            row.control = RendererSettingControl::Slider;
            row.range = { lower->to_primitive(), upper->to_primitive(), step && *step > f64(0) ? step->to_primitive() : row.integer ? 1.0
                                                                                                                                    : 0.01,
                          row.integer };
        } else
            row.control = RendererSettingControl::Number;
    }
    return row;
}

auto before(ref<str> left, ref<str> right) -> bool {
    const auto a = left->as_bytes(), b = right->as_bytes();
    const auto count = rstd::cmp::min(a.len(), b.len());
    for (usize i {}; i < count; ++i)
        if (a[i] != b[i])
            return a[i] < b[i];
    return a.len() < b.len();
}
} // namespace

export auto project_renderer_setting_schema(const control::M_RendererPluginInfo &wire) -> RendererSettingSchema::Ptr {
    RendererSettingSchema schema { .component_name = wire.f_name.clone() };
    Vec<const control::M_SettingSchema *> ordered;
    for (const auto &entry : wire.f_settings) {
        if (entry->f_key.is_empty())
            continue;
        usize i {};
        for (; i < ordered.len(); ++i) {
            const auto current = ordered[i];
            if (before(entry->f_group.as_str(), current->f_group.as_str()) || (entry->f_group.as_str() == current->f_group.as_str() && entry->f_order < current->f_order))
                break;
        }
        ordered.insert(i, rstd::addressof(*entry));
    }
    for (const auto *entry : ordered) {
        if (schema.groups.is_empty() || schema.groups.last().unwrap()->key.as_str() != entry->f_group.as_str()) {
            schema.groups.push(RendererSettingGroup { .key = entry->f_group.clone(),
                                                      .label = read_plugin_text(entry->f_group_label, entry->f_group.as_str()) });
        }
        schema.groups.last_mut().unwrap()->fields.push(project_field(*entry));
    }
    return RendererSettingSchema::Ptr::make(rstd::move(schema));
}
} // namespace waywallen::vui_ui
