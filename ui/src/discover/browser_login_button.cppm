export module waywallen.vui_ui:discover.browser_login_button;
import :backend.plugin_translation;
import :discover.manage_feed;
import :discover.model;
import :icons.slots;
import :l10n.manage;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using namespace rstd::literals;
using vui::Alignment;
using vui::Scalar;

namespace cx = vui::compose;
namespace mat = vui::material3;
namespace browser_strings = waywallen::vui_ui::l10n::manage;

namespace waywallen::vui_ui {
export using SelectBrowserHelper = cx::Action<void(ref<str>, ref<str>, ref<str>)>;

export struct BrowserLoginButtonActions {
    cx::Action<void(RemoteManageIntent)> invoke;
    mat::ClickAction refresh;
    SelectBrowserHelper select;
};

namespace {
auto login_action(const DiscoverSnapshot::Source &source, ref<str> action, ref<str> helper,
                  const BrowserLoginButtonActions &actions) -> mat::ClickAction {
    return mat::ClickAction { [source = source.clone(), id = String::make(action), helper = String::make(helper), invoke = actions.invoke] {
        invoke({ source.clone(), id.clone(), helper.clone() });
    } };
}
} // namespace

export [[vui::compose]]
auto browser_login_button(DiscoverSnapshot::Source source, ref<str> action, String caption,
                          DiscoverSnapshot::Ptr browser, PluginTranslations::Ptr translations,
                          String preferred_helper, bool enabled, bool centered,
                          BrowserLoginButtonActions actions) -> cx::Element {
    const auto scope = cx::group(cx::Key { source->id.as_str() });
    const auto action_scope = cx::group(cx::Key { action });
    const auto theme = mat::current_theme();
    const auto locale = cx::current_locale().message_locale;
    const auto &helpers = *browser->browser_helpers;
    const auto refreshing = browser->availability_pending;
    const auto anchor = cx::node();
    const auto opened = cx::state(false);
    const auto expanded = opened.get() && !helpers.is_empty() && enabled;
    const auto find = [&](ref<str> id) -> const RemoteBrowserHelper * {
        for (const auto &helper : helpers.as_slice())
            if (helper.id.as_str() == id)
                return rstd::addressof(helper);
        return nullptr;
    };
    const auto name_for = [&](const RemoteBrowserHelper &helper) -> String {
        auto text = translations->translate(helper.label, locale.as_str());
        return text.is_empty() ? helper.id.clone() : rstd::move(text);
    };
    auto *selected = find(preferred_helper.as_str());
    if (!selected)
        selected = find(browser->default_browser_helper.as_str());
    if (!selected && !helpers.is_empty())
        selected = rstd::addressof(helpers[usize()]);

    const auto alignment = centered ? Alignment::Center : Alignment::Start;
    Vec<cx::Element> elements;
    auto selected_error = browser->availability_error.clone();
    if (selected) {
        auto name = name_for(*selected);
        auto tip = browser_strings::browser_tip(name.as_str());
        auto button = mat::split_button({
            .label = rstd::move(caption),
            .trailing_label = tip.clone(),
            .on_click = login_action(source, action, selected->id.as_str(), actions),
            .expanded = expanded,
            .on_expanded_change = cx::Action<void(bool)> { [opened](bool value) {
                (void)opened.set(value);
            } },
            .variant = mat::ButtonVariant::FilledTonal,
            .leading_enabled = enabled && selected->available,
            .trailing_enabled = enabled,
            .modifier = mat::tooltip_trigger(mat::TooltipContent { [tip = rstd::move(tip)](const mat::TooltipScope &) {
                return mat::plain_tooltip({ .label = tip.clone() });
            } }),
        });
        Vec<cx::Element> rows;
        for (const auto &helper : helpers.as_slice()) {
            auto error = helper.available          ? String {}
                         : helper.error.is_empty() ? browser_strings::browser_unavailable()
                                                   : helper.error.clone();
            if (!helper.plugin_id.is_empty())
                error = error.is_empty() ? helper.plugin_id.clone()
                                         : rstd::format("{}\n{}", helper.plugin_id, error);
            rows.push(mat::dropdown_menu_item({
                .label = name_for(helper),
                .on_click = mat::ClickAction { [opened,
                                                source = source.clone(),
                                                id = String::make(action),
                                                choice = helper.id.clone(),
                                                select = actions.select] {
                    select(source->id.as_str(), id.as_str(), choice.as_str());
                    (void)opened.set(false);
                } },
                .enabled = helper.available,
                .selected = Some(helper.id == selected->id),
                .supporting_text = error.is_empty() ? None<String>() : Some(rstd::move(error)),
            }));
        }
        rows.push(mat::dropdown_menu_divider());
        rows.push(mat::dropdown_menu_item({
            .label = browser_strings::refresh_browsers(),
            .on_click = mat::ClickAction { [opened, refresh = actions.refresh] {
                (void)opened.set(false);
                refresh();
            } },
            .enabled = !refreshing,
            .leading = Some(icons::slot(icons::refresh())),
        }));
        auto entries = cx::Content { [group = mat::dropdown_menu_group(
                                          { .items = rstd::move(rows) })] [[vui::compose]] {
            return group;
        } };
        elements.push(mat::hosted_dropdown_menu({
            .expanded = expanded,
            .anchor = anchor,
            .on_dismiss_request = mat::ClickAction { [opened] {
                (void)opened.set(false);
            } },
            .options = { .offset = { 0, 4 },
                         .max_width = Some(Scalar(420)),
                         .outside_press_anchor_inside = true },
            .body = rstd::move(button).reference(anchor).align_x(alignment),
            .content = rstd::move(entries),
        }));
        if (!selected->available) {
            auto error = selected->error.is_empty() ? browser_strings::browser_unavailable() : selected->error.clone();
            selected_error = browser_strings::browser_error(name.as_str(), error.as_str());
        }
    } else {
        elements.push(mat::button({
                                      .label = rstd::move(caption),
                                      .on_click = login_action(source, action, ""_str, actions),
                                      .enabled = enabled,
                                      .variant = mat::ButtonVariant::FilledTonal,
                                  })
                          .align_x(alignment));
    }
    if (!selected_error.is_empty()) {
        elements.push(mat::text({
                                    .value = rstd::move(selected_error),
                                    .role = mat::TypographyRole::BodySmall,
                                    .color = Some(vui::Color(theme.colors.error)),
                                    .alignment = Some(centered ? vui::TextAlignment::Center : vui::TextAlignment::Start),
                                    .wrap = Some(vui::TextWrap::WordOrCharacter),
                                })
                          .align_x(Alignment::Stretch));
        if (!selected) {
            elements.push(mat::button({
                                          .label = browser_strings::refresh_browsers(),
                                          .on_click = actions.refresh,
                                          .enabled = !refreshing,
                                          .variant = mat::ButtonVariant::Text,
                                      })
                              .align_x(alignment));
        }
    }
    return cx::column({ .gap = 6, .hit_self = false }, rstd::move(elements)).align_x(Alignment::Stretch);
}
} // namespace waywallen::vui_ui
