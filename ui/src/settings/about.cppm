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
using vui::Scalar;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
namespace {
namespace about_tr = l10n::settings;
using AboutRole = mat::TypographyRole;

auto about_text(ref<str> text, AboutRole role, Color color, bool center = false) -> cx::Element {
    return mat::text({
        .value = String::make(text),
        .role = role,
        .color = Some(vui::Color(color)),
        .alignment = center ? Some(vui::TextAlignment::Center) : None<vui::TextAlignment>(),
        .wrap = Some(vui::TextWrap::WordOrCharacter),
    });
}

[[vui::compose]] auto web_button(String label, ref<str> url) -> cx::Element {
    return mat::button({
        .label = rstd::move(label),
        .on_click = mat::ClickAction { [url, open = cx::read(external_link_local())] {
            open(url);
        } },
        .variant = mat::ButtonVariant::Text,
    });
}

auto centered(cx::Element child) -> cx::Element { return rstd::move(child).align_x(Alignment::Center); }

auto about_spacer(Scalar height) -> cx::Element {
    return cx::stack({ .modifier = cx::Modifier {}.height(height), .hit_self = false }, {});
}

auto release_dot(Scalar diameter, Color color) -> cx::Element {
    return cx::stack(
               { .modifier = cx::Modifier {}.size(diameter, diameter).background(color, diameter / 2), .hit_self = false },
               {})
        .align_x(Alignment::Center);
}

auto release_rail(bool first, bool last, const mat::Theme &theme) -> cx::Element {
    auto dot = first ? release_dot(12, theme.colors.primary)
                     : cx::stack({ .modifier = cx::Modifier {}.size(12, 12), .hit_self = false },
                                 { release_dot(12, theme.colors.outline),
                                   release_dot(8, theme.colors.surface).align_y(Alignment::Center) })
                           .align_x(Alignment::Center);
    auto dot_column = cx::column({ about_spacer(6), rstd::move(dot) });
    cx::Element line;
    if (!last) {
        line = cx::column({ .horizontal = Some(Alignment::Center) }, [&](cx::ColumnScope &column) {
                   column.add(about_spacer(10));
                   column.add(cx::stack(
                       { .modifier = column.weight(1).width(2).background(theme.colors.outline_variant), .hit_self = false },
                       {}));
               }).align_y(Alignment::Stretch);
    }
    return cx::stack(
               { .modifier = cx::Modifier {}.width(20), .hit_self = false },
               { rstd::move(line), rstd::move(dot_column) })
        .align_y(Alignment::Stretch);
}

auto release_section_view(const ReleaseNoteSection &section, const mat::Theme &theme) -> cx::Element {
    Vec<cx::Element> rows;
    if (!section.title.is_empty())
        rows.push(about_text(section.title.as_str(), AboutRole::LabelLarge, theme.colors.on_surface_variant));
    for (const auto &item : section.items) {
        auto bullet = cx::column({ .modifier = cx::Modifier {}.width(8) },
                                 { about_spacer(5), release_dot(4, theme.colors.on_surface_variant) });
        rows.push(cx::row({ .gap = 8 }, [&](cx::RowScope &row) {
            row.add(rstd::move(bullet));
            row.add(about_text(item.as_str(), AboutRole::BodyMedium, theme.colors.on_surface).modifier(row.weight(1)));
        }));
    }
    return cx::column({ .gap = 6 }, rstd::move(rows));
}

auto release_view(const ReleaseNote &release, bool first, bool last, const mat::Theme &theme) -> cx::Element {
    Vec<cx::Element> sections;
    sections.push(cx::row({ .gap = 12 }, [&](cx::RowScope &row) {
        row.add(about_text(
                    release.version.as_str(),
                    AboutRole::TitleMedium,
                    first ? theme.colors.primary : theme.colors.on_surface)
                    .modifier(row.weight(1)));
        row.add(about_text(release.date.as_str(), AboutRole::LabelMedium, theme.colors.on_surface_variant)
                    .align_y(Alignment::Center));
    }));
    for (const auto &section : release.sections)
        sections.push(release_section_view(section, theme));
    return cx::row({ .gap = 12 }, [&](cx::RowScope &row) {
        row.add(release_rail(first, last, theme));
        row.add(cx::column(
            { .modifier = row.weight(1).padding(vui::Insets { 0, 0, 0, last ? Scalar(0) : Scalar(24) }), .gap = 12 },
            rstd::move(sections)));
    });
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
            return about_text(
                about_tr::about_release_notes_unavailable().as_str(),
                AboutRole::BodyMedium,
                theme.colors.error);
        }));
    }
    return cx::lazy_column(
               { .padding = { 20, 0, 20, 0 }, .estimated_extent = 220, .modifier = cx::Modifier {}.height(height) },
               rstd::move(items))
        .align_x(Alignment::Stretch);
}

[[vui::compose]] auto changelog_dialog(vui::Size viewport, mat::ClickAction close,
                                       const mat::Theme &theme) -> cx::Element {
    const auto width = max(Scalar(1), min(Scalar(448), viewport.width - 48));
    const auto height = max(Scalar(1), min(Scalar(640), viewport.height - 48) - 152);
    return mat::alert_dialog({
        .on_dismiss_request = cx::Action<void(vui::PopupCloseReason)> { [close](vui::PopupCloseReason) {
            close();
        } },
        .options = { .width = Some(Scalar(width)),
                     .layout = { .padding = { 0, 24, 0, 24 },
                                 .header_padding = { 24, 0, 24, 0 },
                                 .actions_padding = { 24, 0, 24, 0 } } },
        .title = Some(mat::DialogSlot { [](const mat::DialogContentStyle &) {
            return mat::text({ .value = about_tr::about_changelog() });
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
            .on_click = mat::ClickAction { [release = release.clone(), open = cx::read(external_link_local())] {
                open(release->url.as_str());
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
    auto version = centered(about_text(
        about_tr::version(ui_version).as_str(),
        AboutRole::BodyMedium,
        theme.colors.on_surface_variant,
        true));
    if (!daemon_version.is_empty() && daemon_version != ui_version) {
        const int order = version_order(daemon_version, ui_version);
        const auto warning = order < 0   ? about_tr::about_daemon_older(daemon_version)
                             : order > 0 ? about_tr::about_daemon_newer(daemon_version)
                                         : about_tr::about_daemon_version(daemon_version);
        version = cx::column({ .gap = 4 },
                             { rstd::move(version),
                               centered(about_text(warning.as_str(), AboutRole::BodyMedium, theme.colors.on_surface_variant, true)) });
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

    return cx::column({ .gap = 16 },
                      {
                          centered(brand_logo(96)),
                          centered(about_text("waywallen"_str, AboutRole::HeadlineLarge, theme.colors.on_surface, true)),
                          rstd::move(version),
#if LITO_FEAT_UPDATE_CHECK
                          centered(update_button(updates, check)),
#endif
                          centered(web_button("hypengw"_Str, "https://github.com/hypengw"_str)),
                          centered(about_text(
                              about_tr::product_description().as_str(),
                              AboutRole::BodyLarge,
                              theme.colors.on_surface,
                              true)),
                          centered(about_text(
                              about_tr::about_summary().as_str(),
                              AboutRole::BodyMedium,
                              theme.colors.on_surface_variant,
                              true)),
                          cx::column({ about_spacer(8), mat::list_item_divider(), about_spacer(8) }).align_x(Alignment::Stretch),
                          rstd::move(footer),
                      })
        .max_width(416)
        .align_x(Alignment::Center)
        .align_y(Alignment::Center);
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
    auto view = cx::scroll_view(cx::stack({ about_body(daemon_version, updates, check, show, theme) }),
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
                     .label = Some(about_tr::about()),
                     .size_motion = mat::DialogSizeMotion::Height },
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
