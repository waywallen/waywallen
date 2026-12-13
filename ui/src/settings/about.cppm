export module waywallen.vui_ui:settings.about;
import :desktop.external_link;
import :icons.slots;
import :l10n.settings;
import :settings.release_notes;
import :settings.updates;
import :window.brand;
import :ui.window_insets;
import rstd;
import vui;
import vui.material3;
import vui.material3.adaptive;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::cmp::max;
using rstd::cmp::min;
using vui::Alignment;
using vui::Color;
using vui::NodeStyleBuilder;
using vui::Scalar;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
namespace {
namespace about_tr = l10n::settings;
using AboutRole = mat::TypographyRole;

auto about_text(ref<str> text, AboutRole role, const mat::Theme &theme, Color color,
                bool center = false) -> cx::Element {
    auto format = theme.typography.get(role).format();
    format.wrap = vui::TextWrap::WordOrCharacter;
    if (center)
        format.alignment = vui::TextAlignment::Center;
    return cx::text(text).format(format).color(color);
}

auto web_button(String label, ref<str> url) -> cx::Element {
    return mat::button({
        .label = rstd::move(label),
        .on_click = mat::ClickAction { [url] {
            open_external_web_url(url);
        } },
        .variant = mat::ButtonVariant::Text,
    });
}

auto centered(cx::Element child) -> cx::Element { return rstd::move(child).align_x(Alignment::Center); }

auto about_spacer(Scalar height) -> cx::Element {
    return cx::Stack {}.style(NodeStyleBuilder {}.height(height).hit_self(false).build());
}

auto release_dot(Scalar diameter, Color color) -> cx::Element {
    return cx::Stack {}.style(NodeStyleBuilder {}.width(diameter).height(diameter).horizontal(Alignment::Center).radius(diameter / 2).background(color).hit_self(false).build());
}

auto release_rail(bool first, bool last, const mat::Theme &theme) -> cx::Element {
    auto dot = first ? release_dot(12, theme.colors.primary) : cx::Stack { release_dot(12, theme.colors.outline), release_dot(8, theme.colors.surface).align_y(Alignment::Center) }.style(NodeStyleBuilder {}.width(12).height(12).horizontal(Alignment::Center).hit_self(false).build());
    auto dot_column = cx::Column { about_spacer(6), rstd::move(dot) };
    auto line = last ? cx::Element {} : cx::Column { about_spacer(10), cx::Stack {}.style(NodeStyleBuilder {}.width(2).horizontal(Alignment::Center).background(theme.colors.outline_variant).hit_self(false).build()).weight(1) }.align_y(Alignment::Stretch);
    return cx::Stack { rstd::move(line), rstd::move(dot_column) }.style(
        NodeStyleBuilder {}.width(20).vertical(Alignment::Stretch).hit_self(false).build());
}

auto release_section_view(const ReleaseNoteSection &section, const mat::Theme &theme) -> cx::Element {
    Vec<cx::Element> rows;
    if (!section.title.is_empty())
        rows.push(about_text(section.title.as_str(), AboutRole::LabelLarge, theme, theme.colors.on_surface_variant));
    for (const auto &item : section.items) {
        auto bullet = cx::Column { about_spacer(5), release_dot(4, theme.colors.on_surface_variant) }.width(8);
        rows.push(cx::Row { rstd::move(bullet),
                            about_text(item.as_str(), AboutRole::BodyMedium, theme, theme.colors.on_surface).weight(1) }
                      .gap(8));
    }
    return cx::column(rstd::move(rows)).gap(6);
}

auto release_view(const ReleaseNote &release, bool first, bool last, const mat::Theme &theme) -> cx::Element {
    Vec<cx::Element> sections;
    sections.push(cx::Row {
        about_text(release.version.as_str(), AboutRole::TitleMedium, theme, first ? theme.colors.primary : theme.colors.on_surface).weight(1),
        about_text(release.date.as_str(), AboutRole::LabelMedium, theme, theme.colors.on_surface_variant).align_y(Alignment::Center) }
                      .gap(12));
    for (const auto &section : release.sections)
        sections.push(release_section_view(section, theme));
    auto main = cx::Column { cx::column(rstd::move(sections)).gap(12), about_spacer(last ? 0 : 24) }.weight(1);
    return cx::Row { release_rail(first, last, theme), rstd::move(main) }.gap(12);
}

auto changelog_view(Scalar height, const mat::Theme &theme) -> cx::Element {
    cx::LazyContent items;
    const auto releases = about_release_notes();
    for (usize slot; slot < releases.len(); ++slot) {
        cx::require(items.item([slot, theme, last = slot + usize(1) == releases.len()] {
            return release_view(about_release_notes()[slot], slot == usize {}, last, theme);
        }));
    }
    if (releases.is_empty()) {
        cx::require(items.item([theme] {
            return about_text(about_tr::about_release_notes_unavailable().as_str(), AboutRole::BodyMedium, theme, theme.colors.error);
        }));
    }
    return cx::lazy_column({ .padding = { 20, 0, 20, 0 }, .estimated_extent = 220 }, rstd::move(items))
        .style(NodeStyleBuilder {}.height(height).horizontal(Alignment::Stretch).build());
}

[[vui::compose]] auto changelog_dialog(vui::Size viewport, mat::ClickAction close,
                                       const mat::Theme &theme) -> cx::Element {
    const auto width = max(Scalar(1), min(Scalar(448), viewport.width - 48));
    const auto height = max(Scalar(1), min(Scalar(640), viewport.height - 48) - 152);
    return mat::alert_dialog({
        .on_dismiss_request =
            cx::Action<void(vui::PopupCloseReason)> { [close](vui::PopupCloseReason) {
                close();
            } },
        .options = { .width = Some(Scalar(width)),
                     .layout = { .padding = { 0, 24, 0, 24 },
                                 .header_padding = { 24, 0, 24, 0 },
                                 .actions_padding = { 24, 0, 24, 0 } } },
        .title = Some(mat::DialogSlot { [](const mat::DialogContentStyle &title) {
            return cx::text(about_tr::about_changelog().as_str()).format(title.text.view()).color(title.color);
        } }),
        .content = Some(mat::DialogSlot { [height, theme](const mat::DialogContentStyle &) {
            return changelog_view(height, theme);
        } }),
        .confirm_button =
            [close] {
                return mat::button({
                    .label = about_tr::close(),
                    .on_click = close,
                    .variant = mat::ButtonVariant::Text,
                });
            },
    });
}

#if LITO_FEAT_UPDATE_CHECK
[[vui::compose]] auto update_button(vui::state::Value<AppUpdateSnapshot::Ptr> updates,
                                    mat::ClickAction check) -> cx::Element {
    const auto current = cx::read(updates);
    const auto initial = cx::state(current->completed);
    if (current->available) {
        const auto &release = *current->available;
        return mat::button({
            .label = about_tr::about_update_available(release->version.as_str()),
            .on_click = mat::ClickAction { [release = release.clone()] {
                open_external_web_url(release->url.as_str());
            } },
        });
    }
    auto label = current->checking                     ? about_tr::about_checking_updates()
                 : initial.get() == current->completed ? about_tr::pref_check_for_updates()
                 : current->failed                     ? about_tr::about_check_failed()
                                                       : about_tr::about_up_to_date();
    return mat::button({
        .label = rstd::move(label),
        .on_click = check,
        .enabled = !current->checking,
        .variant = mat::ButtonVariant::FilledTonal,
    });
}
#endif

[[vui::compose]] auto about_body(ref<str> daemon_version, vui::state::Value<AppUpdateSnapshot::Ptr> updates,
                                 mat::ClickAction check, mat::ClickAction show_changelog,
                                 const mat::Theme &theme) -> cx::Element {
    constexpr auto ui_version = LITO_PKG_VERSION ""_str;
    auto version = centered(about_text(about_tr::version(ui_version).as_str(), AboutRole::BodyMedium, theme, theme.colors.on_surface_variant, true));
    if (!daemon_version.is_empty() && daemon_version != ui_version) {
        const int order = version_order(daemon_version, ui_version);
        const auto warning = order < 0   ? about_tr::about_daemon_older(daemon_version)
                             : order > 0 ? about_tr::about_daemon_newer(daemon_version)
                                         : about_tr::about_daemon_version(daemon_version);
        version = cx::Column { rstd::move(version), centered(about_text(warning.as_str(), AboutRole::BodyMedium, theme, theme.colors.on_surface_variant, true)) }.gap(4);
    }

    auto footer =
        cx::flow_row(
            cx::elements({ web_button(about_tr::about_github(), "https://github.com/waywallen"_str),
                           web_button(about_tr::about_issues(),
                                      "https://github.com/waywallen/waywallen/issues"_str),
                           web_button(about_tr::about_donate(), "https://ko-fi.com/hypengw"_str),
                           mat::button({
                               .label = about_tr::about_changelog(),
                               .on_click = show_changelog,
                               .variant = mat::ButtonVariant::Text,
                           }) }),
            { .column_spacing = 8 })
            .align_x(Alignment::Center);

    return cx::Column {
        centered(brand_logo(96)),
        centered(about_text("waywallen"_str, AboutRole::HeadlineLarge, theme, theme.colors.on_surface, true)),
        rstd::move(version),
#if LITO_FEAT_UPDATE_CHECK
        centered(update_button(updates, check)),
#endif
        centered(web_button("hypengw"_Str, "https://github.com/hypengw"_str)),
        centered(about_text(about_tr::product_description().as_str(), AboutRole::BodyLarge, theme, theme.colors.on_surface, true)),
        centered(about_text(about_tr::about_summary().as_str(), AboutRole::BodyMedium, theme, theme.colors.on_surface_variant, true)),
        cx::Column { about_spacer(8), mat::list_item_divider(), about_spacer(8) }.align_x(Alignment::Stretch),
        rstd::move(footer),
    }
        .style(NodeStyleBuilder {}.max_width(416).horizontal(Alignment::Center).vertical(Alignment::Center).gap(16).build());
}
} // namespace

export [[vui::compose]] auto about_overlay(vui::Size viewport, ref<str> daemon_version,
                                           vui::state::Value<AppUpdateSnapshot::Ptr> updates, mat::ClickAction check,
                                           cx::Action<void()> close) -> cx::Element {
    const auto theme = mat::current_theme();
    const auto changelog = cx::state(false);
    const bool compact = viewport.width < mat::adaptive::MediumWidthLowerBound;
    const auto show = mat::ClickAction { [changelog] {
        (void)changelog.set(true);
    } };
    const auto hide = mat::ClickAction { [changelog] {
        (void)changelog.set(false);
    } };
    auto bar = mat::top_app_bar({
        .options = { .container_color = Some(Color(theme.colors.surface)) },
        .navigation = Some(mat::ButtonSlot { [close](const mat::ButtonContentScope &) {
            return mat::icon_button({
                .label = about_tr::back(),
                .on_click = close,
                .content = icons::slot(icons::arrow_back()),
            });
        } }),
    });
    const auto scroll = cx::node();
    auto view = cx::scroll_view(cx::Stack { about_body(daemon_version, updates, check, show, theme) },
                                { .motion = { .enabled = true, .synchronous_drag = true },
                                  .viewport_layout = { .fit_width = true, .fit_height = !compact } })
                    .reference(scroll);
    auto body = mat::interactive_scrollbar({ .viewport = rstd::move(view), .scroll = scroll });
    auto page = window_page_dialog({
        .on_dismiss_request =
            cx::Action<void(vui::PopupCloseReason)> { [close](vui::PopupCloseReason) {
                close();
            } },
        .options = { .presentation = compact ? mat::PageDialogPresentation::FillContent
                                             : mat::PageDialogPresentation::Centered,
                     .modal = !compact,
                     .content_insets = { 16, 0, 16, 24 },
                     .width = compact ? None<Scalar>() : Some(Scalar(448)),
                     .shape =
                         Some(mat::ShapeSpec(compact ? theme.shapes.none : theme.shapes.large)),
                     .label = Some(about_tr::about()) },
        .app_bar =
            [item = rstd::move(bar)] {
                return item;
            },
        .content =
            [item = rstd::move(body)] {
                return item;
            },
    });
    Vec<cx::Element> overlays;
    if (changelog.get())
        overlays.push(changelog_dialog(viewport, hide, theme));
    return cx::window_popup_host(rstd::move(page), rstd::move(overlays));
}
} // namespace waywallen::vui_ui
