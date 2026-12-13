export module waywallen.vui_ui:library.badge_controls;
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
using vui::NodeStyleBuilder;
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
    }
    return words::badges_field_tag();
}

auto field_key(BadgeField field) -> cx::Key { return cx::Key { vui::Serial(field) }; }
constexpr BadgeField fields[] { BadgeField::Tag, BadgeField::ContentRating, BadgeField::WallpaperType };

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
    auto button = mat::icon_button({
        .label = label.clone(),
        .on_click = click,
        .content = icons::slot(glyph),
    });
    return mat::tooltip_box({
        .anchor = rstd::move(button),
        .content = mat::TooltipContent { [label = rstd::move(label)](const mat::TooltipScope &) {
            return mat::plain_tooltip({ .label = label.clone() });
        } },
    });
}

[[vui::compose]]
auto badge_switch(String label, bool checked, cx::Action<void(bool)> change) -> cx::Element {
    return cx::Stack { mat::switch_control({
                           .label = rstd::move(label),
                           .checked = checked,
                           .on_change = change,
                       }) }
        .style(NodeStyleBuilder {}.vertical(Alignment::Center).hit_self(false).build());
}

struct Draft {
    String id;
    BadgeField field { BadgeField::Tag };
    bool enabled { true };

    auto operator==(const Draft &) const -> bool = default;
};

struct Editors {
    vui::TextEdit pattern, badge;

    void load(ref<str> value, ref<str> text) {
        (void)pattern.set_text(value);
        (void)badge.set_text(text);
    }
};

[[vui::compose]]
auto rule_row(const BadgeRule &rule, const BadgeControls &controls,
              cx::State<Draft> draft, Rc<Editors> editors, const mat::Theme &theme) -> cx::Element {
    auto caption = words::badges_rule(field_label(rule.field).as_str(), rule.value.as_str(), rule.text.as_str());
    auto format = theme.typography.get(mat::TypographyRole::LabelMedium).format();
    format.max_lines = 2;
    format.overflow = vui::TextOverflow::Ellipsis;
    format.wrap = vui::TextWrap::Word;
    auto label = cx::text(caption.as_str()).format(format).color(theme.colors.on_surface).style(NodeStyleBuilder {}.vertical(Alignment::Center).hit_test_visible(false).build()).weight(1);
    auto edit = mat::ClickAction { [rule = rule.clone(), draft, editors]() mutable {
        editors.get()->load(rule.value.as_str(), rule.text.as_str());
        (void)draft.set({ rule.id.clone(), rule.field, rule.enabled });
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
    return cx::Row {
        badge_switch(rule.text.clone(), rule.enabled, cx::Action<void(bool)> { [controls, id = rule.id.clone()](bool enabled) {
                         (void)change_badges(controls, [&](BadgeSettings &next) {
                             return next.set_rule_enabled(id.as_str(), enabled);
                         });
                     } }),
        rstd::move(label),
        cx::Row { rule_action(words::badges_edit(), icons::edit(), rstd::move(edit)),
                  rule_action(words::badges_remove(), icons::icon_delete(), rstd::move(remove)) }
            .layout(vui::LayoutStyle { .vertical = Alignment::Center }),
    }
        .layout(vui::LayoutStyle { .gap = 6, .horizontal = Alignment::Stretch });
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
    const bool can_submit = (editing || settings.value()->rules().len() < BadgeSettings::max_rules) &&
                            !badge_text_is_blank(pattern.value().text.text()) && !badge_text_is_blank(badge.value().text.text());

    auto help = theme.typography.get(mat::TypographyRole::BodySmall).format();
    help.wrap = vui::TextWrap::Word;
    auto children = cx::elements({ cx::text(words::badges_help().as_str()).format(help).color(theme.colors.on_surface) });
    for (const auto &rule : settings.value()->rules()) {
        auto key = cx::group(cx::Key { rule.id.as_str() });
        children.push(rule_row(rule, controls, draft, editors, theme));
    }
    children.push(cx::native(vui::LayoutKind::Leaf).style(NodeStyleBuilder {}.height(1).horizontal(Alignment::Stretch).background(theme.colors.outline_variant).hit_test_visible(false).build()));
    Vec<mat::ComboBoxItem> items;
    for (const auto field : fields)
        items.push({ field_key(field), field_label(field) });
    children.push(
        mat::combo_box({
                           .label = words::badges_match_field(),
                           .items = rstd::move(items),
                           .selected = Some(field_key(current.value().field)),
                           .on_selected = cx::Action<void(cx::Key)> { [draft](cx::Key key) {
                               for (auto field : fields) {
                                   if (key != field_key(field))
                                       continue;
                                   if (auto previous = vui::state::read(draft.value()))
                                       (void)draft.set(Draft { previous->value().id.clone(),
                                                               field,
                                                               previous->value().enabled });
                                   break;
                               }
                           } },
                       })
            .layout(vui::LayoutStyle { .horizontal = Alignment::Stretch }));
    auto field = [] [[vui::compose]] (const vui::TextEdit &text, String label) -> cx::Element {
        return mat::text_field({
                                   .model = text.clone(),
                                   .label = label.clone(),
                                   .semantic_label = rstd::move(label),
                                   .variant = mat::TextFieldVariant::Outlined,
                                   .input = { .propagate_escape = true },
                                   .size = mat::TextFieldSize::ExtraSmall,
                               })
            .layout(vui::LayoutStyle { .horizontal = Alignment::Stretch });
    };
    children.push(field(editors->pattern, words::badges_matching_value()));
    children.push(field(editors->badge, words::badges_badge_text()));
    auto reset = mat::ClickAction { [draft, editors]() mutable {
        editors.get()->load(""_str, ""_str);
        (void)draft.set(Draft {});
    } };
    const auto save = mat::ClickAction { [draft, editors, controls, reset] {
        auto pending = vui::state::read(draft.value());
        auto value = editors->pattern.state();
        auto caption = editors->badge.state();
        if (!pending || !value || !caption || value->composing || caption->composing)
            return;
        const auto &item = pending->value();
        if (change_badges(controls, [&](BadgeSettings &next) {
                return next.upsert(item.id.as_str(), item.field, value->text.text(), caption->text.text(), item.enabled);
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
    children.push(cx::row(rstd::move(actions)).gap(6));
    const auto error = cx::snapshot(controls.error);
    if (!error.value().is_empty())
        children.push(cx::text(error.value().as_str()).format(help).color(theme.colors.error));
    return cx::column(rstd::move(children)).layout(vui::LayoutStyle { .gap = 12, .horizontal = Alignment::Stretch });
}
} // namespace

export [[vui::compose]]
auto badge_tweak_section(const BadgeControls &controls, mat::ClickAction open) -> cx::Element {
    const auto theme = mat::current_theme();
    const auto settings = cx::snapshot(controls.settings);
    return cx::Column {
        cx::text(words::badges_title().as_str()).format(theme.typography.get(mat::TypographyRole::LabelMedium).format()).color(theme.colors.on_surface_variant),
        cx::Row { badge_switch(words::badges_show(), settings.value()->enabled(), cx::Action<void(bool)> { [controls](bool enabled) {
                                   (void)change_badges(controls, [enabled](BadgeSettings &next) {
                                       next.set_enabled(enabled);
                                       return true;
                                   });
                               } }),
                  rule_action(words::badges_edit_rules(), icons::edit(), open) }
            .gap(6),
    }
        .layout(vui::LayoutStyle { .gap = 8, .horizontal = Alignment::Stretch });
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
                     .label = Some(rstd::move(title)) },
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
