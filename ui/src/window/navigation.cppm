export module waywallen.vui_ui:window.navigation;
import :icons.slots;
import :l10n.discover;
import :l10n.plugins;
import :l10n.settings;
import :l10n.window;
import :settings.preferences;
import :settings.updates;
import :ui.window_insets;
import :window.brand;
import :window.now_playing;
import rstd;
import vui;
import vui.material3;
import vui.material3.adaptive;

using namespace rstd::prelude;
using namespace rstd::literals;
using vui::Alignment;
using vui::NodeStyleBuilder;
using vui::Scalar;
using vui::Size;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
export enum class RootPage { Wallpapers,
                             Discover,
                             Displays,
                             Status };

export [[vui::compose]] auto root_page_title(RootPage page) -> String {
    using namespace l10n::window;
    switch (page) {
    case RootPage::Wallpapers:
        return wallpapers();
    case RootPage::Discover:
        return discover();
    case RootPage::Displays:
        return displays();
    case RootPage::Status:
        return status();
    }
    return wallpapers();
}

export struct RootNavigationInputs {
    vui::state::Value<RootPage> selection;
    cx::Action<void(RootPage)> select;
    vui::state::Value<AppearancePreferences> preferences;
    vui::state::Value<AppUpdateSnapshot::Ptr> updates;
    mat::ClickAction open_plugins, open_settings, open_about;
    vui::state::Value<bool> can_back;
    mat::ClickAction back;
    NowPlayingInputs now_playing;
};

namespace {
constexpr Scalar collapsed_width = 96, expanded_width = 220, embedded_minimum = 1200;
constexpr RootPage root_pages[] { RootPage::Wallpapers, RootPage::Discover, RootPage::Displays, RootPage::Status };
enum class RailMode { Compact,
                      Modal,
                      Embedded };

auto rail_mode(Scalar window_width) -> RailMode {
    if (window_width < mat::adaptive::MediumWidthLowerBound)
        return RailMode::Compact;
    return window_width < embedded_minimum ? RailMode::Modal : RailMode::Embedded;
}

struct RailState {
    RailMode mode;
    bool auto_expand, expanded, drawer_open {}, drawer_presented {};

    void sync(RailMode next, bool automatic) {
        if (mode != next) {
            mode = next;
            expanded = mode == RailMode::Embedded && automatic;
            drawer_open = false;
            if (mode == RailMode::Compact)
                drawer_presented = false;
        } else if (!auto_expand && automatic && mode == RailMode::Embedded) {
            expanded = true;
        }
        auto_expand = automatic;
    }

    friend auto operator==(const RailState &, const RailState &) -> bool = default;
};

template <class F>
void edit_rail(cx::State<RailState> state, F update) {
    auto observed = vui::state::read(state.value());
    if (!observed)
        return;
    auto next = observed->value();
    update(next);
    if (next != observed->value())
        (void)state.set(next);
}

auto page_symbol(RootPage page) -> mat::VectorIcon {
    switch (page) {
    case RootPage::Wallpapers:
        return icons::wallpaper();
    case RootPage::Discover:
        return icons::explore();
    case RootPage::Displays:
        return icons::monitor();
    case RootPage::Status:
        return icons::monitor_heart();
    }
    return icons::wallpaper();
}

[[vui::compose]]
auto rail_logo(vui::state::Value<AppUpdateSnapshot::Ptr> updates, mat::ClickAction open_about) -> cx::Element {
    auto logo = brand_logo(32);
#if LITO_FEAT_UPDATE_CHECK
    const auto current = cx::read(updates);
    if (current->enabled && current->available) {
        auto label = l10n::settings::about_update_available((*current->available)->version.as_str());
        auto semantics = vui::Button::default_semantics();
        semantics.label = l10n::settings::about();
        constexpr vui::Color clear { 0, 0, 0, 0 };
        auto button = cx::button(rstd::move(logo), [open_about] {
            open_about();
        },
                                 { .normal = clear, .pressed = clear, .focused = clear });
        auto anchor = cx::with_pointer_cursors(cx::with_semantics(rstd::move(button), rstd::move(semantics)),
                                               { .hover = Some(vui::CursorShape::PointingHand) });
        return mat::tooltip_box({
            .anchor = mat::badged_box({
                .anchor = rstd::move(anchor),
                .badge = mat::badge({ .semantic_label = label.clone() }),
            }),
            .content = mat::TooltipContent { [label = rstd::move(label)](const mat::TooltipScope &) {
                return mat::plain_tooltip({ .label = label.clone() });
            } },
        });
    }
#endif
    return logo;
}

[[vui::compose]]
auto title_block(bool expanded, bool can_back, mat::ClickAction action,
                 vui::state::Value<AppUpdateSnapshot::Ptr> updates, mat::ClickAction open_about) -> cx::Element {
    const auto theme = mat::current_theme();
    const auto alignment = expanded ? Alignment::Start : Alignment::Center;
    auto label = can_back ? l10n::discover::back() : l10n::window::menu();
    auto icon = mat::icon_button({
        .label = label.clone(),
        .on_click = action,
        .content = icons::slot(can_back   ? icons::arrow_back()
                               : expanded ? icons::menu_open()
                                          : icons::menu()),
    });
    auto button = mat::tooltip_box({
        .anchor = rstd::move(icon),
        .content = mat::TooltipContent { [label = rstd::move(label)](const mat::TooltipScope &) {
            return mat::plain_tooltip({ .label = label.clone() });
        } },
    });
    auto brand = cx::elements({ rail_logo(updates, open_about) });
    if (expanded)
        brand.push(cx::text("waywallen"_str).format(theme.typography.get(mat::TypographyRole::TitleLarge).format()).color(theme.colors.on_surface).style(NodeStyleBuilder {}.vertical(Alignment::Center).build()));
    auto menu = cx::Stack { rstd::move(button) }
                    .style(NodeStyleBuilder {}.horizontal(alignment).transform({ .tx = expanded ? Scalar(24) : 0, .ty = 4 }).build());
    auto wordmark = cx::row(rstd::move(brand))
                        .style(NodeStyleBuilder {}.horizontal(alignment).transform({ .tx = expanded ? Scalar(32) : 0 }).gap(12).build());
    return cx::Column { rstd::move(menu), rstd::move(wordmark) }
        .style(NodeStyleBuilder {}.width(expanded ? expanded_width : collapsed_width).gap(16).build());
}

[[vui::compose]]
auto bottom_bar(RootPage selected, cx::Action<void(RootPage)> select) -> cx::Element {
    Vec<cx::Element> items;
    for (const auto page : root_pages) {
        const auto key = cx::Key { vui::Serial(page) };
        auto group = cx::group(key);
        items.push(
            mat::navigation_bar_item({
                                         .label = root_page_title(page),
                                         .selected = page == selected,
                                         .on_click = mat::ClickAction { [select, page] {
                                             select(page);
                                         } },
                                         .icon = icons::slot(page_symbol(page), page == selected),
                                     })
                .key(key));
    }
    const auto theme = mat::current_theme();
    return mat::navigation_bar({
        .items = rstd::move(items),
        .options = { .container_color = Some(vui::Color(theme.colors.surface_container)) },
    });
}

[[vui::compose]]
auto wide_rail(const RootNavigationInputs &inputs, cx::State<RailState> rail, mat::ClickAction toggle,
               cx::Action<void(RootPage)> select, mat::ClickAction open_plugins,
               mat::ClickAction open_settings, mat::ClickAction open_about)
    -> cx::Element {
    const auto state = rail.get();
    const auto selection = cx::read(inputs.selection);
    const auto caption_height = cx::read(window_insets_local()).top;
    const auto theme = mat::current_theme();
    const bool wide = state.drawer_presented ? state.drawer_open : state.expanded;
    Vec<cx::Element> items;
    for (const auto page : root_pages) {
        const auto key = cx::Key { vui::Serial(page) };
        auto group = cx::group(key);
        items.push(
            mat::wide_navigation_rail_item(
                {
                    .label = root_page_title(page),
                    .selected = page == selection,
                    .on_click = mat::ClickAction { [select, page] {
                        select(page);
                    } },
                    .options = { .icon_position = wide ? mat::NavigationItemIconPosition::Start
                                                       : mat::NavigationItemIconPosition::Top },
                    .icon = icons::slot(page_symbol(page), page == selection),
                })
                .key(key));
    }
    const bool can_back = cx::read(inputs.can_back);
    auto header = mat::tooltip_host({
        .content =
            cx::Content {
                [wide, can_back, click = can_back ? inputs.back : toggle, updates = inputs.updates, open_about] [[vui::compose]] {
                    return title_block(wide, can_back, click, updates, open_about);
                } },
    });
    auto footer = cx::elements({});
    const auto playing = cx::read(inputs.now_playing.snapshot);
    if (!playing->items.is_empty())
        footer.push(now_playing_carousel(playing.clone(), inputs.now_playing, wide, mat::ClickAction { [select] {
                                             select(RootPage::Wallpapers);
                                         } }));
    if (wide) {
        footer.push(mat::wide_navigation_rail_item({
            .label = l10n::plugins::title(),
            .selected = false,
            .on_click = open_plugins,
            .options = { .icon_position = mat::NavigationItemIconPosition::Start },
            .icon = icons::slot(icons::extension()),
        }));
        footer.push(mat::wide_navigation_rail_item({
            .label = l10n::window::settings(),
            .selected = false,
            .on_click = open_settings,
            .options = { .icon_position = mat::NavigationItemIconPosition::Start },
            .icon = icons::slot(icons::settings()),
        }));
        footer.push(mat::wide_navigation_rail_item({
            .label = l10n::settings::about(),
            .selected = false,
            .on_click = open_about,
            .options = { .icon_position = mat::NavigationItemIconPosition::Start },
            .icon = icons::slot(icons::info()),
        }));
    } else if (caption_height == 0) {
        footer.push(mat::icon_button({
            .label = l10n::plugins::title(),
            .on_click = open_plugins,
            .content = icons::slot(icons::extension()),
        }));
        footer.push(mat::icon_button({
            .label = l10n::window::settings(),
            .on_click = open_settings,
            .content = icons::slot(icons::settings()),
        }));
    }
    Option<cx::Element> footer_column;
    if (!footer.is_empty())
        footer_column = Some(cx::column(rstd::move(footer))
                                 .style(NodeStyleBuilder {}.width(wide ? expanded_width : collapsed_width).horizontal(Alignment::Stretch).gap(wide ? 0 : 12).build())
                                 .linear_layout({ .cross_axis_alignment = wide ? None<Alignment>() : Some(Alignment::Center) }));
    auto content = mat::wide_navigation_rail({
        .items = rstd::move(items),
        .expanded = wide,
        .options = { .insets = { .top = state.drawer_presented ? caption_height : 0, .bottom = 12 },
                     .header = Some(rstd::move(header)),
                     .container_color = Some(vui::Color(theme.colors.surface_container)),
                     .expanded_width = Some(Scalar(expanded_width)),
                     .top_padding = 12,
                     .modal = state.drawer_presented,
                     .footer = rstd::move(footer_column),
                     .collapsed_arrangement = Some(mat::WideNavigationRailArrangement::Center),
                     .header_spacing = Some(Scalar(16)) },
    });
    return cx::scroll_view(rstd::move(content), { .axes = { false, true }, .motion = { .enabled = true }, .viewport_layout = { .fit_width = true } })
        .style(NodeStyleBuilder {}.max_width(expanded_width).vertical(Alignment::Stretch).build());
}

[[vui::compose]]
auto page_pane(RootPage page, Size size, const cx::ContentFor<RootPage, Size> &content) -> cx::Element {
    const auto previous = cx::latest(page).get();
    cx::AnimatedContentOptions motion;
    if (previous && previous->value() != page) {
        motion.transition = Some(mat::fade_through_navigation_transition());
        motion.transition->visual.exit_rendering = cx::ExitRendering::SnapshotIfPossible;
    }
    auto body = cx::Content { [content, page, size] {
        return content.compose(cx::Key { "root-page-content"_str }, page, size);
    } };
    return cx::animated_content(cx::Key { vui::Serial(page) }, rstd::move(body), motion)
        .modifier(cx::Modifier {}.clip(0))
        .key(cx::Key { "root-page-motion"_str });
}

auto page_viewport(RootPage page, cx::ContentFor<RootPage, Size> content, cx::ContentFor<Scalar> overlays) -> cx::Element {
    return cx::with_constraints(cx::Key { "root-page-viewport"_str },
                                [page, content, overlays](cx::CompositionContext &, vui::LayoutConstraints limits) {
                                    const Size size { limits.max_width.unwrap_or(limits.min_width),
                                                      limits.max_height.unwrap_or(limits.min_height) };
                                    return cx::fragment({
                                        page_pane(page, size, content),
                                        cx::overlay_portal(overlays.compose(cx::Key { "root-navigation-overlays"_str }, size.width)),
                                    });
                                })
        .style(NodeStyleBuilder {}.vertical(Alignment::Stretch).hit_self(false).build());
}
} // namespace

export [[vui::compose]]
auto root_navigation(Size window, RootNavigationInputs inputs, cx::OptionalContent title_bar,
                     cx::ContentFor<RootPage, Size> content, cx::ContentFor<Scalar> overlays) -> cx::Element {
    const auto mode = rail_mode(window.width);
    const auto automatic = cx::read(inputs.preferences).sidebar_auto_expand;
    const auto rail = cx::state(RailState { mode, automatic, mode == RailMode::Embedded && automatic });
    const auto state = rail.get();
    if (state.mode != mode || state.auto_expand != automatic)
        cx::effect({ cx::Key { vui::Serial(mode) }, cx::Key { vui::Serial(automatic) } },
                   [mode, automatic, rail](cx::CommittedContext &) {
                       edit_rail(rail, [=](RailState &next) {
                           next.sync(mode, automatic);
                       });
                       return cx::EffectLease {};
                   });

    const auto close_drawer = mat::ClickAction { [rail] {
        edit_rail(rail, [](RailState &next) {
            next.drawer_open = false;
        });
    } };
    const auto close_finished = mat::ClickAction { [rail] {
        edit_rail(rail, [](RailState &next) {
            if (!next.drawer_open)
                next.drawer_presented = false;
        });
    } };
    const auto open_drawer = mat::ClickAction { [rail] {
        edit_rail(rail, [](RailState &next) {
            if (next.mode == RailMode::Modal)
                next.drawer_open = next.drawer_presented = true;
        });
    } };
    const auto toggle = mat::ClickAction { [rail] {
        edit_rail(rail, [](RailState &next) {
            if (next.mode == RailMode::Modal) {
                next.drawer_open = !next.drawer_open;
                next.drawer_presented = true;
            } else if (next.mode == RailMode::Embedded) {
                next.expanded = !next.expanded;
            }
        });
    } };
    const auto select = cx::Action<void(RootPage)> { [select = inputs.select, close_drawer](RootPage page) {
        close_drawer();
        select(page);
    } };
    const auto plugins = mat::ClickAction { [open = inputs.open_plugins, close_drawer] {
        close_drawer();
        open();
    } };
    const auto settings = mat::ClickAction { [open = inputs.open_settings, close_drawer] {
        close_drawer();
        open();
    } };
    const auto about = mat::ClickAction { [open = inputs.open_about, close_drawer] {
        close_drawer();
        open();
    } };
    const auto retained = cx::remember_ref<
        cx::MovableContent>([inputs, rail, toggle, select, plugins, settings, about] {
        return cx::MovableContent { [inputs, rail, toggle, select, plugins, settings, about] [[vui::compose]] () -> cx::Element {
            return wide_rail(inputs, rail, toggle, select, plugins, settings, about);
        } };
    });
    const auto shared = *cx::require(retained.get());
    const auto theme = mat::current_theme();
    const auto viewport = cx::node();
    const bool compact = mode == RailMode::Compact;
    const bool floating = !compact && state.drawer_presented;
    Vec<cx::Element> row;
    if (!compact) {
        if (floating)
            row.push(cx::native(vui::LayoutKind::Leaf).style(NodeStyleBuilder {}.width(collapsed_width).vertical(Alignment::Stretch).background(theme.colors.surface_container).build()));
        else
            row.push(shared());
    }
    row.push(page_viewport(cx::read(inputs.selection), rstd::move(content), rstd::move(overlays)).weight(1));
    auto pages = cx::row(rstd::move(row))
                     .style(NodeStyleBuilder {}.horizontal(Alignment::Stretch).vertical(Alignment::Stretch).build());
    cx::OptionalContent bottom;
    if (compact)
        bottom = [selection = inputs.selection, select] [[vui::compose]] {
            return bottom_bar(cx::read(selection), select);
        };
    auto body = mat::scaffold({
                                  .options = { .container_color = Some(vui::Color(theme.colors.surface_container)) },
                                  .top_bar = rstd::move(title_bar),
                                  .bottom_bar = rstd::move(bottom),
                                  .content = [pages](const mat::ScaffoldScope &scope) {
                                      return scope.pad(pages);
                                  },
                              })
                    .layout({ .horizontal = Alignment::Stretch, .vertical = Alignment::Stretch })
                    .reference(viewport);
    Vec<cx::Element> layers;
    if (!compact)
        layers.push(mat::modal_wide_navigation_rail({
            .expanded = state.drawer_open && mode == RailMode::Modal,
            .viewport = viewport,
            .on_dismiss_request = close_drawer,
            .options = { .reveal = mat::ModalNavigationDrawerReveal::Expand,
                         .on_closed = Some(mat::ClickAction(close_finished)),
                         .swipe = mode == RailMode::Modal
                                      ? Some(mat::ModalNavigationDrawerSwipe { open_drawer })
                                      : None() },
            .sheet = cx::Content { [shared, floating]() -> cx::Element {
                return floating ? shared() : cx::Element {};
            } },
        }));
    return cx::window_popup_host(rstd::move(body), rstd::move(layers));
}
} // namespace waywallen::vui_ui
