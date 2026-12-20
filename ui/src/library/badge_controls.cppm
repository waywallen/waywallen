export module waywallen.vui_ui:library.badge_controls;
import :presentation.error_text;
import :library.badge_settings;
import :icons.slots;
import :l10n.library;
import :ui.window_insets;
import rstd;
import vui;
import vui.material3;
import vui.material3.adaptive;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::rc::Rc;
using rstd::rc::make_rc;
using vui::Alignment;
using vui::Scalar;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
export using BadgeSnapshot = rstd::sync::Arc<BadgeSettings>;

export struct BadgeControls {
    vui::state::Value<BadgeSnapshot> settings;
    vui::state::Value<String> error;
    cx::Action<bool(BadgeSettings)> save;
};

namespace {
namespace words = l10n::library;

[[vui::compose]] auto field_label(BadgeField field) -> String {
    switch (field) {
    case BadgeField::Tag:
        return words::badges_field_tag();
    case BadgeField::ContentRating:
        return words::badges_field_rating();
    case BadgeField::WallpaperType:
        return words::badges_field_type();
    case BadgeField::Resolution:
        return words::detail_resolution();
    }
    return words::badges_field_tag();
}

auto field_key(BadgeField field) -> cx::Key { return cx::Key { vui::Serial(field) }; }

template <class F>
auto change_badges(const BadgeControls &controls, F edit) -> bool {
    auto current = vui::state::read(controls.settings);
    if (!current)
        return false;
    auto value = current->value()->clone();
    return edit(value) && controls.save(rstd::move(value));
}

[[vui::compose]]
auto rule_action(String label, mat::VectorIcon glyph, mat::ClickAction click) -> cx::Element {
    return mat::icon_button({
        .label = rstd::move(label),
        .on_click = click,
        .tooltip = mat::label_tooltip(),
        .content = icons::slot(glyph),
    });
}

[[vui::compose]]
auto badge_switch(String label, bool checked, cx::Action<void(bool)> change) -> cx::Element {
    return cx::stack({ .hit_self = false },
                     { mat::switch_control({
                         .label = rstd::move(label),
                         .checked = checked,
                         .on_change = change,
                     }) })
        .align_y(Alignment::Center);
}

struct Draft {
    String id;
    BadgeField field { BadgeField::Tag };
    String resolution { "4K"_Str };

    auto match_value(ref<str> pattern) const -> ref<str> {
        return field == BadgeField::Resolution ? resolution.as_str() : pattern;
    }

    auto operator==(const Draft &) const -> bool = default;
};

struct Editors {
    vui::TextEdit pattern, badge;

    void load(ref<str> value, ref<str> text) {
        (void)pattern.set_text(value);
        (void)badge.set_text(text);
    }

    void suggest_badge(ref<str> name, ref<str> previous = ""_str) {
        auto current = badge.state();
        if (current && !current->composing && (current->text.text().is_empty() || current->text.text() == previous))
            (void)badge.set_text(name);
    }
};

[[vui::compose]]
auto rule_row(const BadgeRule &rule, const BadgeControls &controls,
              cx::State<Draft> draft, Rc<Editors> editors, const mat::Theme &theme) -> cx::Element {
    auto caption = words::badges_rule(field_label(rule.field).as_str(), rule.value.as_str(), rule.text.as_str());
    auto label = mat::text({
        .value = rstd::move(caption),
        .role = mat::TypographyRole::LabelMedium,
        .color = Some(vui::Color(theme.colors.on_surface)),
        .max_lines = Some(vui::Index(2)),
        .overflow = Some(vui::TextOverflow::Ellipsis),
        .wrap = Some(vui::TextWrap::Word),
    });
    auto edit = mat::ClickAction { [rule = rule.clone(), draft, editors]() mutable {
        auto next = Draft { rule.id.clone(), rule.field };
        if (rule.resolution)
            next.resolution = rule.value.clone();
        editors.get()->load(rule.resolution ? ""_str : rule.value.as_str(), rule.text.as_str());
        (void)draft.set(rstd::move(next));
    } };
    auto remove = mat::ClickAction { [id = rule.id.clone(), draft, editors, controls]() mutable {
        if (!change_badges(controls, [&](BadgeSettings &next) {
                return next.remove(id.as_str());
            }))
            return;
        if (auto current = vui::state::read(draft.value()); current && current->value().id == id) {
            editors.get()->load(""_str, ""_str);
            (void)draft.set(Draft {});
        }
    } };
    return cx::row({ .gap = 6 }, [&](cx::RowScope &row) {
               row.add(badge_switch(
                   rule.text.clone(),
                   rule.enabled,
                   cx::Action<void(bool)> { [controls, id = rule.id.clone()](bool enabled) {
                       (void)change_badges(controls, [&](BadgeSettings &next) {
                           return next.set_rule_enabled(id.as_str(), enabled);
                       });
                   } }));
               row.add(rstd::move(label).modifier(row.weight(1).then(row.align(Alignment::Center))));
               row.add(cx::row({ rule_action(words::badges_edit(), icons::edit(), rstd::move(edit)),
                                 rule_action(words::badges_remove(), icons::icon_delete(), rstd::move(remove)) })
                           .align_y(Alignment::Center));
           })
        .align_x(Alignment::Stretch);
}

[[vui::compose]]
auto rule_form(const BadgeControls &controls) -> cx::Element {
    const auto theme = mat::current_theme();
    const auto settings = cx::snapshot(controls.settings);
    const auto draft = cx::state(Draft {});
    const auto editor_state = cx::remember_ref<Rc<Editors>>([] {
        return make_rc<Editors>(Editors {
            vui::TextEdit::create(""_str, { .max_utf16_units = vui::Index(badge_value_limit.to_primitive()) }).unwrap(),
            vui::TextEdit::create(""_str, { .max_utf16_units = vui::Index(badge_text_limit.to_primitive()) }).unwrap(),
        });
    });
    auto editors = *cx::require(editor_state.get());
    const auto current = cx::snapshot(draft.value());
    const auto pattern = cx::snapshot(editors->pattern.value());
    const auto badge = cx::snapshot(editors->badge.value());
    const bool editing = !current.value().id.is_empty();
    const bool can_submit = settings.value()->can_upsert(current.value().id.as_str(), current.value().field, current.value().match_value(pattern.value().text.text()), badge.value().text.text());

    auto explanation = current.value().field == BadgeField::Resolution ? words::badges_resolution_help() : words::badges_help();
    auto children = cx::elements({ mat::text({
        .value = explanation.clone(),
        .role = mat::TypographyRole::BodySmall,
        .color = Some(vui::Color(theme.colors.on_surface)),
        .wrap = Some(vui::TextWrap::Word),
    }) });
    for (const auto &rule : settings.value()->rules()) {
        auto key = cx::group(cx::Key { rule.id.as_str() });
        children.push(rule_row(rule, controls, draft, editors, theme));
    }
    children.push(cx::native(vui::LayoutKind::Leaf)
                      .modifier(cx::Modifier {}.height(1).background(theme.colors.outline_variant))
                      .align_x(Alignment::Stretch)
                      .hit_test_visible(false));
    Vec<mat::ComboBoxItem> items;
    for (const auto field : badge_fields)
        items.push({ field_key(field), field_label(field) });
    children.push(mat::combo_box({
                                     .label = words::badges_match_field(),
                                     .items = rstd::move(items),
                                     .selected = Some(field_key(current.value().field)),
                                     .on_selected = cx::Action<void(cx::Key)> { [draft, editors](cx::Key key) mutable {
                                         for (auto field : badge_fields) {
                                             if (key != field_key(field))
                                                 continue;
                                             if (auto previous = vui::state::read(draft.value())) {
                                                 const auto &item = previous->value();
                                                 if (field == BadgeField::Resolution)
                                                     editors.get()->suggest_badge(item.resolution.as_str());
                                                 (void)draft.set(
                                                     Draft { item.id.clone(), field, item.resolution.clone() });
                                             }
                                             break;
                                         }
                                     } },
                                 })
                      .align_x(Alignment::Stretch));
    auto field = [] [[vui::compose]] (const vui::TextEdit &text, String label) -> cx::Element {
        return mat::text_field({
                                   .model = text.clone(),
                                   .label = label.clone(),
                                   .semantic_label = rstd::move(label),
                                   .variant = mat::TextFieldVariant::Outlined,
                                   .input = { .propagate_escape = true },
                                   .size = mat::TextFieldSize::ExtraSmall,
                               })
            .align_x(Alignment::Stretch);
    };
    if (current.value().field == BadgeField::Resolution) {
        Vec<mat::ComboBoxItem> choices;
        for (const auto &tier : badge_resolutions)
            choices.push({ cx::Key { tier.name }, rstd::format("{}  ·  {} × {}", tier.name, tier.long_edge, tier.short_edge) });
        children.push(
            mat::combo_box({
                               .label = words::badges_matching_value(),
                               .items = rstd::move(choices),
                               .selected = Some(cx::Key { current.value().resolution.as_str() }),
                               .on_selected = cx::Action<void(cx::Key)> { [draft, editors](cx::Key key) mutable {
                                   if (auto previous = vui::state::read(draft.value())) {
                                       const auto &item = previous->value();
                                       auto name = key.label();
                                       editors.get()->suggest_badge(name.as_str(), item.resolution.as_str());
                                       (void)draft.set(Draft { item.id.clone(), item.field, rstd::move(name) });
                                   }
                               } },
                               .size = mat::TextFieldSize::ExtraSmall,
                           })
                .align_x(Alignment::Stretch));
    } else {
        children.push(field(editors->pattern, words::badges_matching_value()));
    }
    children.push(field(editors->badge, words::badges_badge_text()));
    auto reset = mat::ClickAction { [draft, editors]() mutable {
        editors.get()->load(""_str, ""_str);
        (void)draft.set(Draft {});
    } };
    const auto save = mat::ClickAction { [draft, editors, controls, reset] {
        auto pending = vui::state::read(draft.value());
        auto value = editors->pattern.state();
        auto caption = editors->badge.state();
        if (!pending || !value || !caption || caption->composing ||
            (pending->value().field != BadgeField::Resolution && value->composing))
            return;
        const auto &item = pending->value();
        if (change_badges(controls, [&](BadgeSettings &next) {
                return next.upsert(item.id.as_str(), item.field, item.match_value(value->text.text()), caption->text.text());
            }))
            reset();
    } };
    auto actions = cx::elements({ mat::button({
        .label = editing ? words::badges_save() : words::badges_add(),
        .on_click = save,
        .enabled = can_submit,
        .variant = mat::ButtonVariant::Elevated,
    }) });
    if (editing)
        actions.push(mat::button({
            .label = words::badges_cancel(),
            .on_click = reset,
            .variant = mat::ButtonVariant::Elevated,
        }));
    children.push(cx::row({ .gap = 6 }, rstd::move(actions)));
    const auto error = cx::snapshot(controls.error);
    if (!error.value().is_empty())
        children.push(mat::text({
            .value = error_text(error.value().as_str()),
            .role = mat::TypographyRole::BodySmall,
            .color = Some(vui::Color(theme.colors.error)),
            .wrap = Some(vui::TextWrap::Word),
        }));
    return cx::column({ .gap = 12 }, rstd::move(children)).align_x(Alignment::Stretch);
}
} // namespace

export [[vui::compose]]
auto badge_tweak_section(const BadgeControls &controls, mat::ClickAction open) -> cx::Element {
    const auto theme = mat::current_theme();
    const auto settings = cx::snapshot(controls.settings);
    return cx::column({ .gap = 8 },
                      {
                          mat::text({
                              .value = words::badges_title(),
                              .role = mat::TypographyRole::LabelMedium,
                              .color = Some(vui::Color(theme.colors.on_surface_variant)),
                          }),
                          cx::row({ .gap = 6 },
                                  { badge_switch(words::badges_show(),
                                                 settings.value()->enabled(),
                                                 cx::Action<void(bool)> { [controls](bool enabled) {
                                                     (void)change_badges(controls, [enabled](BadgeSettings &next) {
                                                         next.set_enabled(enabled);
                                                         return true;
                                                     });
                                                 } }),
                                    rule_action(words::badges_edit_rules(), icons::edit(), open) }),
                      })
        .align_x(Alignment::Stretch);
}

export [[vui::compose]]
auto badge_rules_popup(vui::Size window, const BadgeControls &controls, mat::ClickAction close) -> cx::Element {
    const auto theme = mat::current_theme();
    const bool compact = window.width < mat::adaptive::MediumWidthLowerBound;
    auto title = words::badges_rules_title();
    auto bar = mat::top_app_bar({
        .title = title.clone(),
        .options = { .container_color = Some(vui::Color(theme.colors.surface)) },
        .navigation = Some(mat::ButtonSlot { [close](const mat::ButtonContentScope &) {
            return mat::icon_button({
                .label = words::back(),
                .on_click = close,
                .content = icons::slot(icons::arrow_back()),
            });
        } }),
    });
    auto scroll = mat::combo_box_host({
        .content = cx::Content { [controls, compact] [[vui::compose]] {
            return cx::scroll_view(
                rule_form(controls),
                { .motion = { .enabled = true, .synchronous_drag = true },
                  .viewport_layout = { .fit_width = true, .fit_height = !compact } });
        } },
    });
    return window_page_dialog({
        .on_dismiss_request =
            cx::Action<void(vui::PopupCloseReason)> { [close](vui::PopupCloseReason) {
                close();
            } },
        .options = { .presentation = compact ? mat::PageDialogPresentation::FillContent
                                             : mat::PageDialogPresentation::Centered,
                     .modal = !compact,
                     .content_insets = { 16, 8, 16, 16 },
                     .width = compact ? None<Scalar>() : Some(Scalar(400)),
                     .max_height = compact ? None<Scalar>() : Some(window.height * .8),
                     .scrim = compact ? Some(vui::Color { 0, 0, 0, 0 }) : None<vui::Color>(),
                     .shape =
                         Some(mat::ShapeSpec(compact ? theme.shapes.none : theme.shapes.large)),
                     .label = Some(rstd::move(title)),
                     .size_motion = mat::DialogSizeMotion::Height },
        .app_bar =
            [item = rstd::move(bar)] {
                return item;
            },
        .content =
            [item = rstd::move(scroll)] {
                return item;
            },
    });
}
} // namespace waywallen::vui_ui
