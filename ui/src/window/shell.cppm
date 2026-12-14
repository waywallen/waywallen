export module waywallen.vui_ui:window.shell;
import :icons.slots;
import :backend.connection;
import :backend.plugin_translation;
import :backend.renderer_plugins;
import :discover.acquisition;
import :discover.acquisition_view;
import :discover.detail_feed;
import :discover.detail_info;
import :discover.detail_page;
import :discover.filter_dialog;
import :discover.manage_feed;
import :discover.manage_page;
import :discover.model;
import :discover.page;
import :discover.tweak_state;
import :displays.page;
import :images.thumbnails;
import :library.badge_controls;
import :library.browser_controls;
import :library.detail_feed;
import :library.detail_info;
import :library.detail_page;
import :library.detail_presets;
import :library.filter_overlay;
import :library.filter_rules;
import :library.filter_settings;
import :library.management;
import :library.model;
import :library.page;
import :library.removal;
import :library.selection;
import :library.selection_sheet;
import :library.view_options;
import :l10n.discover;
import :l10n.library;
import :l10n.playlists;
import :l10n.plugins;
import :l10n.remote;
import :l10n.settings;
import :l10n.window;
import :playlists.edit_feed;
import :playlists.editor;
import :playlists.sheet;
import :playlists.feed;
import :plugins.page;
import :plugins.settings_feed;
import :plugins.settings_page;
import :presentation.now_playing;
import :presentation.targets;
import :settings.overlay;
import :status.page;
import :status.feed;
import :ui.sheet;
import :ui.window_insets;
import :window.navigation;
import :window.now_playing;
import :window.playback_island;
import rstd;
import vui;
import vui.host.chrome;
import vui.material3;
import vui.material3.adaptive;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace cx = vui::compose;
namespace mat = vui::material3;
using vui::Alignment;
using vui::NodeStyleBuilder;
using vui::Scalar;

namespace waywallen::vui_ui {
export struct LibraryPageInputs {
    vui::state::Value<LibrarySnapshot::Ptr> snapshot;
    vui::state::Value<NowPlayingSnapshot::Ptr> now_playing;
    cx::Action<void(ref<str>)> search;
    cx::Action<void(ref<str>)> search_edited;
    cx::Action<void()> more;
    cx::Action<void()> refresh;
    cx::Action<void()> scan;
    vui::state::Value<bool> scan_pending;
    rstd::rc::Rc<const OpenWallpaper> open;
    DetailPageInputs detail;
    FilterOverlayInputs filters;
    LibraryControlsInputs controls;
    LibraryManagementInputs management;
    mat::ClickAction refresh_library_sources;
    BadgeControls badges;
    vui::state::Value<Scalar> scale;
    ThumbnailStore *images;
    LibrarySelectionCardActions selection;
    LibrarySelectionSheetActions selection_sheet;
    mat::ClickAction discard_selection;
};

export struct DiscoverTweakScope {
    using Ptr = rstd::rc::Rc<const DiscoverTweakScope>;

    String source_id;
    TweakControlsInputs controls;
};

export struct DiscoverRouteInputs {
    DiscoverPageInputs page;
    DiscoverPageInputs artist_page;
    vui::state::Value<DiscoverTweakScope::Ptr> tweak_scope, artist_tweak_scope;
    vui::state::Value<rstd::sync::Arc<DiscoverTweakState>> tweak_preferences;
    vui::state::Value<PluginTranslations::Ptr> translations;
    cx::Action<void(ref<str>, ref<str>, bool)> set_badge_visibility;
    vui::state::Value<DiscoverDetail::Ptr> detail;
    vui::state::Value<DiscoverDetail::Ptr> artist_detail;
    vui::state::Value<Option<DiscoverArtist::Ptr>> artist;
    vui::state::Value<bool> artist_active;
    DiscoverDetailActions detail_actions;
    DiscoverDetailActions artist_detail_actions;
    cx::Action<void()> close_artist;
    cx::Action<void(bool)> set_visible;
    vui::state::Value<AcquisitionSnapshot::Ptr> acquisition;
    cx::Action<void(AcquisitionIntent)> submit_acquisition;
    vui::state::Value<RemoteManageSnapshot::Ptr> management;
    RemoteManageActions manage_actions;
    mat::ClickAction refresh_artist_helpers;
};

export struct PlaylistWindowInputs {
    vui::state::Value<PlaylistSnapshot::Ptr> state;
    cx::Action<void(int)> step;
    cx::Action<void(PlaylistPane)> set_pane;
    PlaylistActions actions;
    vui::state::Value<PlaylistEditSnapshot::Ptr> editor;
    PlaylistEditorActions editor_actions;
};

export struct PluginWindowInputs {
    PluginManageInputs page;
    vui::state::Value<bool> picking_file;
    mat::ClickAction refresh, close;
    PluginSettingsInputs settings;
    mat::ClickAction close_settings;
};

namespace {
namespace words = l10n::window;

[[vui::compose]]
auto top_notices(Scalar width, mat::SnackbarHostState state) -> cx::Element {
    const auto caption_height = cx::read(window_insets_local()).top;
    auto notices = mat::snackbar_host({
                                          .state = rstd::move(state),
                                          .options = {
                                              .content = Some(cx::ContentFor<const mat::SnackbarData &> { [width]
                                                                                                          [[vui::compose]] (const mat::SnackbarData &data) {
                                                                                                              const auto theme = mat::current_theme();
                                                                                                              auto message_format = theme.typography.get(mat::TypographyRole::BodyMedium).format();
                                                                                                              message_format.tab_stop_distance = Some(Scalar(80));
                                                                                                              return mat::snackbar_message({
                                                                                                                  .data = rstd::as<rstd::clone::Clone>(data).clone(),
                                                                                                                  .options = { .width = mat::SnackbarWidth::FitContent,
                                                                                                                               .minimum_width = 200,
                                                                                                                               .maximum_width = width - 48,
                                                                                                                               .message_format = Some(vui::TextFormatValue(message_format)) },
                                                                                                              });
                                                                                                          } }),
                                              .recommended_timeout = Some(cx::Action<vui::Serial(vui::Serial, bool)> {
                                                  [](vui::Serial duration, bool closable) {
                                                      return rstd::cmp::min(duration, vui::Serial(closable ? 6'000'000'000 : 3'000'000'000));
                                                  } }),
                                          },
                                      })
                       .style(NodeStyleBuilder {}.max_width(width - 48).build());
    return cx::Column { cx::native(vui::LayoutKind::Leaf)
                            .style(NodeStyleBuilder {}.height(caption_height + 32).hit_test_visible(false).build()),
                        rstd::move(notices) }
        .style(NodeStyleBuilder {}.horizontal(Alignment::Center).vertical(Alignment::Start).hit_self(false).build());
}

using Page = RootPage;
enum class ShellDialog { None,
                         Plugins,
                         Settings,
                         About };
enum class DiscoverOwner { None,
                           Browser,
                           Artist };
struct DiscoverTweakPresentation {
    DiscoverTweakScope::Ptr scope;
    DiscoverSnapshot::Ptr browser;
    bool artist {};

    DiscoverTweakPresentation(DiscoverTweakScope::Ptr current, DiscoverSnapshot::Ptr snapshot, bool author = false)
        : scope(rstd::move(current)), browser(rstd::move(snapshot)), artist(author) {}
    DiscoverTweakPresentation(const DiscoverTweakPresentation &old)
        : scope(old.scope), browser(old.browser.clone()), artist(old.artist) {}
    DiscoverTweakPresentation(DiscoverTweakPresentation &&) = default;
    auto operator=(DiscoverTweakPresentation &&) -> DiscoverTweakPresentation & = default;
    auto operator=(const DiscoverTweakPresentation &old) -> DiscoverTweakPresentation & {
        return *this = DiscoverTweakPresentation(old);
    }

    auto operator==(const DiscoverTweakPresentation &other) const -> bool {
        return artist == other.artist && DiscoverTweakScope::Ptr::ptr_eq(scope, other.scope) &&
               DiscoverSnapshot::Ptr::ptr_eq(browser, other.browser);
    }
};
struct InfoWallpaper {
    Option<DetailSnapshot::Ptr> detail;
    auto operator==(const InfoWallpaper &other) const -> bool {
        return bool(detail) == bool(other.detail) &&
               (!detail || rstd::addressof(**detail) == rstd::addressof(**other.detail));
    }
};
constexpr Scalar wide_page_inset = 12, detail_width = 280, detail_spacing = 24;

auto detail_docks(Scalar page_width, bool compact) -> bool {
    const auto padding = compact ? 0 : 2 * wide_page_inset;
    return page_width - padding >= mat::adaptive::ExpandedWidthLowerBound;
}

struct DetailSites {
    vui::Size frame, list;
    Scalar inset;
    bool docked;

    DetailSites(vui::Size size, bool compact, bool open)
        : frame(size), inset(compact ? 0 : wide_page_inset), docked(open && detail_docks(size.width, compact)) {
        list = { size.width - 2 * inset - (docked ? detail_width + detail_spacing : 0), size.height - 2 * inset };
    }
};

[[vui::compose]]
auto detail_frame(DetailSites sites, cx::Element list, const cx::MovableContent &detail) -> cx::Element {
    const auto theme = mat::current_theme();
    const auto pane_style = [&](Scalar width) {
        return NodeStyleBuilder {}.width(width).height(sites.list.height).background(theme.colors.surface).clip({ true, { 0, 0, width, sites.list.height }, sites.inset == 0 ? 0 : theme.shapes.large.radii.top_left }).build();
    };
    auto panes = cx::elements({ cx::Column { rstd::move(list) }.style(pane_style(sites.list.width)) });
    if (sites.docked)
        panes.push(cx::Stack { detail() }.style(pane_style(detail_width)));
    return cx::Stack { cx::row(rstd::move(panes)).gap(detail_spacing) }.style(
        NodeStyleBuilder {}.width(sites.frame.width).height(sites.frame.height).padding(sites.inset).build());
}

[[vui::compose]]
auto detail_sheet(bool host, bool show, cx::MovableContent detail, mat::ClickAction close,
                  mat::SheetModalOptions modal = {}) -> cx::Element {
    if (!host)
        return {};
    using Sheet = mat::BottomSheetValue;
    return mat::modal_bottom_sheet({
        .value = show ? Sheet::Expanded : Sheet::Hidden,
        .on_value_change = cx::Action<void(Sheet)> { [close](Sheet value) {
            if (value == Sheet::Hidden)
                close();
        } },
        .options = { .max_width = 400,
                     .allow_partial = false,
                     .wide_side_margin = Some(Scalar(24)),
                     .top_margin = 72,
                     .nested_drag = true,
                     .hide_motion = mat::MotionRole::DefaultSpatial },
        .modal = rstd::move(modal),
        .sheet = cx::Content { [detail] {
            return detail();
        } },
    });
}

[[vui::compose]]
auto discover_tweak_badges(DiscoverSnapshot::Source source, DiscoverTweakState::Ptr preferences,
                           PluginTranslations::Ptr translations,
                           cx::Action<void(ref<str>, ref<str>, bool)> set_visibility) -> cx::Element {
    const auto theme = mat::current_theme();
    const auto locale = cx::current_locale().message_locale;
    Vec<cx::Element> chips;
    for (const auto &definition : source->badges.as_slice()) {
        const bool selected = preferences->badge_visible(source->id.as_str(), definition.id.as_str());
        auto label = translations->translate(definition.label, locale.as_str());
        auto toggle = mat::ClickAction { [set_visibility, source_id = source->id.clone(), badge_id = definition.id.clone(), selected] {
            set_visibility(source_id.as_str(), badge_id.as_str(), !selected);
        } };
        chips.push(mat::filter_chip({
                                        .label = rstd::move(label),
                                        .selected = selected,
                                        .on_click = rstd::move(toggle),
                                        .show_selection_indicator = true,
                                    })
                       .key(cx::Key { definition.id.as_str() }));
    }
    return cx::Column {
        cx::text(l10n::library::badges_title().as_str())
            .format(theme.typography.get(mat::TypographyRole::LabelMedium).format())
            .color(theme.colors.on_surface_variant),
        cx::flow_row(rstd::move(chips), { .column_spacing = 6, .row_spacing = 6 })
            .style(NodeStyleBuilder {}.horizontal(Alignment::Stretch).build()),
    }
        .gap(8);
}

[[vui::compose]]
auto discover_tweak_overlay(bool open, const DiscoverTweakPresentation &presented,
                            const DiscoverRouteInputs &route, mat::ClickAction close) -> cx::Element {
    const auto browser = open ? cx::read(presented.artist ? route.artist_page.snapshot : route.page.snapshot)
                              : presented.browser.clone();
    auto source = browser->find_source(presented.scope->source_id.as_str());
    Option<cx::Content> badges;
    if (source && !(*source)->badges.is_empty()) {
        badges = Some(cx::Content { [source = rstd::move(source).unwrap(),
                                     preferences = cx::read(route.tweak_preferences),
                                     translations = cx::read(route.translations),
                                     set_visibility = route.set_badge_visibility] [[vui::compose]] {
            return discover_tweak_badges(source.clone(), preferences.clone(), translations.clone(), set_visibility);
        } });
    }
    return tweak_controls_overlay(open, presented.scope->controls, rstd::move(badges), rstd::move(close));
}

auto detail_actions_with_acquisition(const DiscoverDetailActions &base, const DiscoverDetail &detail,
                                     const DiscoverSnapshot &browser, AcquisitionSnapshot::Ptr snapshot,
                                     PluginTranslations::Ptr translations,
                                     cx::Action<void(AcquisitionIntent)> submit) -> DiscoverDetailActions {
    auto actions = base;
    if (detail.row) {
        if (auto source = browser.find_source((*detail.row)->source_id.as_str());
            source && (*source)->acquisition != AcquisitionCapability::None) {
            actions.acquisition = rstd::rc::make_rc<AcquisitionActions>(
                                      rstd::move(snapshot),
                                      rstd::move(source).unwrap(),
                                      rstd::move(translations),
                                      submit)
                                      .to_const();
        }
    }
    return actions;
}

auto discover_panel(DiscoverRouteInputs route, bool artist,
                    vui::state::Value<RendererPluginsSnapshot::Ptr> renderers,
                    rstd::rc::Rc<const mat::ClickAction> open_info) -> cx::MovableContent {
    auto page = artist ? route.artist_page : route.page;
    auto labels = rstd::rc::make_rc<DiscoverDetailLabels>(
                      DiscoverDetailLabels { route.translations, renderers, page.snapshot })
                      .to_const();
    const auto item = artist ? route.artist_detail : route.detail;
    const auto base = artist ? route.artist_detail_actions : route.detail_actions;
    return cx::MovableContent { [route = rstd::move(route), page, item, base, open_info, labels]
                                [[vui::compose]] () -> cx::Element {
                                    const auto current = cx::read(item);
                                    const auto detail = sheet_snapshot(current, current->row.is_some());
                                    if (!detail->row)
                                        return {};
                                    const auto &browser = cx::read(page.snapshot);
                                    auto actions = detail_actions_with_acquisition(base, *detail, *browser, cx::read(route.acquisition), cx::read(route.translations), route.submit_acquisition);
                                    actions.open_info = open_info;
                                    actions.labels = labels;
                                    return mat::tooltip_host({
                                        .content = cx::Content { [detail = detail.clone(),
                                                                  images = page.images,
                                                                  scale = page.scale,
                                                                  actions = rstd::move(actions)] [[vui::compose]] {
                                            return discover_detail_content(
                                                detail.clone(),
                                                images,
                                                cx::read(scale),
                                                actions);
                                        } },
                                    });
                                } };
}

[[vui::compose]]
auto artist_browser(vui::Size size, const DiscoverRouteInputs &route, DiscoverArtist::Ptr artist,
                    DiscoverDetail::Ptr detail) -> cx::Element {
    const auto &inputs = route.artist_page;
    const auto &data = cx::read(inputs.snapshot);
    const auto locale = cx::current_locale().message_locale;
    const auto translations = cx::read(route.translations);
    const auto source = data->find_source(artist->source_id.as_str());
    auto caption = source ? (*source)->display_name(*translations, locale.as_str()) : String {};
    return cx::Column {
        mat::tooltip_host({
            .content = cx::Content { [caption = rstd::move(caption),
                                      artist = artist.clone(),
                                      inputs,
                                      open = route.detail_actions.open_link] [[vui::compose]] {
                return discover_artist_heading(
                    caption.as_str(),
                    artist.clone(),
                    inputs.images,
                    cx::read(inputs.scale),
                    open);
            } },
        }),
        cx::with_constraints(
            cx::Key { "artist-browser-viewport"_str },
            [inputs, detail = detail.clone()](cx::CompositionContext &,
                                              vui::LayoutConstraints limits) {
                const vui::Size viewport { limits.max_width.unwrap_or(limits.min_width),
                                           limits.max_height.unwrap_or(limits.min_height) };
                return discover_page(viewport, inputs, detail->row);
            })
            .style(NodeStyleBuilder {}
                       .horizontal(Alignment::Stretch)
                       .vertical(Alignment::Stretch)
                       .build())
            .weight(1),
    }
        .style(NodeStyleBuilder {}.width(size.width).height(size.height).build());
}

[[vui::compose]]
auto discover_stack(vui::Size size, bool compact, const DiscoverRouteInputs &route,
                    cx::MovableContent browser_panel, cx::MovableContent artist_panel) -> cx::Element {
    const auto browser_id = *cx::require(cx::remember_ref<vui::PageId>([] {
                                             return vui::new_page_id();
                                         }).get());
    auto pages = rstd::rc::make_rc<Vec<cx::PageEntry>>();
    pages.get()->push({ browser_id, cx::Content { [size, compact, route, browser_panel] [[vui::compose]] {
                            const auto &detail = cx::read(route.detail);
                            const DetailSites sites { size, compact, detail->row.is_some() };
                            auto body = detail_frame(sites, discover_page(sites.list, route.page, detail->row), browser_panel);
                            const auto page = cx::current_page();
                            cx::Element parked_detail;
                            if (detail->row && !sites.docked && page &&
                                (page->phase == cx::PagePhase::Exiting || page->phase == cx::PagePhase::Covered))
                                parked_detail = cx::Stack { browser_panel() }.style(NodeStyleBuilder {}.visible(false).build());
                            return cx::Stack { rstd::move(body), rstd::move(parked_detail) }
                                .style(NodeStyleBuilder {}.width(size.width).height(size.height).hit_self(false).build());
                        } },
                        cx::PageRetention::KeepMounted });
    const auto &artist = cx::read(route.artist);
    if (artist) {
        const auto artist_id = *cx::require(cx::remember_ref<vui::PageId>([] {
                                                return vui::new_page_id();
                                            }).get());
        pages.get()->push({ artist_id, cx::Content { [size, compact, route, artist = (*artist).clone(), artist_panel] [[vui::compose]] {
                                const auto &detail = cx::read(route.artist_detail);
                                const auto header_height = compact ? mat::top_app_bar_collapsed_height() : 0;
                                const DetailSites sites { { size.width, size.height - header_height }, compact, detail->row.is_some() };
                                auto body = detail_frame(sites, artist_browser(sites.list, route, artist.clone(), detail.clone()), artist_panel);
                                if (!compact)
                                    return body;
                                const auto theme = mat::current_theme();
                                auto header = mat::top_app_bar({
                                    .title = l10n::remote::artist(),
                                    .options = { .container_color = Some(vui::Color(theme.colors.surface)) },
                                    .navigation = Some(mat::ButtonSlot {
                                        [back = route.close_artist](const mat::ButtonContentScope &) {
                                            return mat::icon_button({
                                                .label = l10n::discover::back(),
                                                .on_click = back,
                                                .content = icons::slot(icons::arrow_back()),
                                            });
                                        } }),
                                });
                                return cx::Column { rstd::move(header), rstd::move(body) }
                                    .style(NodeStyleBuilder {}.width(size.width).height(size.height).build());
                            } } });
    }
    const auto motion = cx::remember_ref<cx::NavDisplayOptions>([] {
        cx::NavDisplayOptions options;
        options.transitions.push = Some(mat::horizontal_shared_axis_forward_transition());
        options.transitions.pop = Some(mat::horizontal_shared_axis_backward_transition());
        options.transitions.pop->visual.exit_rendering = cx::ExitRendering::SnapshotIfPossible;
        return options;
    });
    return cx::nav_display({ pages.to_const(), {} },
                           cx::PopAction { [back = route.close_artist](const cx::PopRequest &) {
                               back();
                               return cx::PopDecision::Accepted;
                           } },
                           *cx::require(motion.get()))
        .style(NodeStyleBuilder {}.width(size.width).height(size.height).clip({ true, { 0, 0, size.width, size.height }, 0 }).hit_self(false).build());
}

[[vui::compose]]
auto page_content(Page page, vui::Size size, bool compact_window, vui::state::Value<DaemonView> connection,
                  const LibraryPageInputs &library, const DiscoverRouteInputs &discover,
                  DisplaysPageInputs displays, StatusPageInputs diagnostics,
                  const PlaylistWindowInputs &playlists,
                  bool show_tweak, mat::ClickAction toggle_tweak, mat::ClickAction close_tweak,
                  mat::ClickAction show_library_manager,
                  const cx::MovableContent &detail_panel, const cx::MovableContent &remote_panel,
                  const cx::MovableContent &artist_panel) -> cx::Element {
    const auto theme = mat::current_theme();
    auto body = theme.typography.get(mat::TypographyRole::BodyMedium).format();
    body.wrap = vui::TextWrap::WordOrCharacter;
    auto snapshot = cx::snapshot(connection);
    const auto &status = snapshot.value();
    if (page == Page::Status) {
        diagnostics.can_quit = status.phase == DaemonPhase::Ready && status.session_bus;
        return status_page(size, compact_window, diagnostics);
    }
    if (page == Page::Displays && status.phase == DaemonPhase::Ready) {
        displays.refresh_available = status.session_bus;
        if (const auto targets = cx::read(displays.targets); const auto &backend = targets->backend) {
            const auto desktop = backend->desktop.as_str();
            displays.rename_supported = desktop == "hyprland"_str || desktop == "sway"_str || desktop == "niri"_str;
        }
        return displays_page(size, compact_window, displays);
    }
    if (page == Page::Wallpapers && status.phase == DaemonPhase::Ready) {
        const auto &playlist_view = cx::read(playlists.state);
        const bool plays = playlist_view->has_active_playlists();
        auto toggle_playlists = mat::ClickAction { [set_pane = playlists.set_pane, pane = playlist_view->pane, close_tweak] {
            if (pane == PlaylistPane::Closed) {
                close_tweak();
                set_pane(PlaylistPane::List);
            } else {
                set_pane(PlaylistPane::Closed);
            }
        } };
        auto filter_open = cx::state(false);
        const bool filter_visible = filter_open.get();
        auto launch_filters =
            cx::Action<void()> { [filter_open, refresh = library.filters.refresh_options] {
                refresh();
                (void)filter_open.set(true);
            } };
        auto close_filters = cx::Action<void()> { [filter_open] {
            (void)filter_open.set(false);
        } };
        auto sort_open = cx::state(false);
        const auto sort_anchor = cx::node();
        const bool show_sort = sort_open.get();
        const auto &browser = cx::read(library.filters.state);
        const bool active_filters = browser->loaded && browser->has_other_filters();
        const bool hidden_libraries = !browser->hidden_libraries().is_empty();
        const bool scan_available = !status.scanning && !cx::read(library.scan_pending);
        auto close_sort = mat::ClickAction { [sort_open] {
            (void)sort_open.set(false);
        } };
        LibraryToolbar toolbar {
            .sort = Some(cx::Content { [browser = browser.clone(), sort_anchor, sort_open] [[vui::compose]] () {
                return library_sort_chip(browser, sort_anchor, mat::ClickAction { [sort_open] {
                                             (void)sort_open.set(true);
                                         } });
            } }),
            .actions = Some(cx::Content { [plays, toggle_playlists, toggle_tweak, show_tweak, launch_filters, active_filters, show_library_manager, hidden_libraries, scan = library.scan, scan_available] [[vui::compose]] () {
                Vec<mat::ButtonGroupItem> items;
                items.push(library_toolbar_item(WallpaperToolbarIcon::Playlists, l10n::playlists::title(), toggle_playlists, plays));
                items.push(library_toolbar_item(WallpaperToolbarIcon::Tweak, l10n::library::browse_tweak(), toggle_tweak, show_tweak));
                items.push(library_toolbar_item(WallpaperToolbarIcon::Filter, words::filters(), launch_filters, active_filters));
                items.push(library_toolbar_item(WallpaperToolbarIcon::Manage, l10n::library::manage_title(), show_library_manager, hidden_libraries));
                items.push(library_toolbar_item(WallpaperToolbarIcon::Refresh, l10n::library::refresh(), scan, false, scan_available));
                return library_toolbar_actions(rstd::move(items));
            } }),
            .scanning = status.scanning,
            .scanning_label = words::status_scanning(),
        };
        const auto has_detail = cx::read(library.detail.detail)->row.is_some();
        const DetailSites sites { size, compact_window, has_detail };
        auto content = library_page(sites.list,
                                    library.snapshot,
                                    library.search,
                                    library.more,
                                    library.refresh,
                                    library.open,
                                    library.badges.settings,
                                    library.images,
                                    cx::read(library.controls.tweak.view),
                                    Some(cx::Action<void(ref<str>)>(library.search_edited)),
                                    rstd::move(toolbar),
                                    Some(LibrarySelectionCardActions(library.selection)));
        if (!browser->loaded && !browser->error.is_empty()) {
            content =
                cx::Column {
                    cx::text(words::filters_load_failed().as_str())
                        .format(theme.typography.get(mat::TypographyRole::TitleMedium).format())
                        .color(theme.colors.on_surface),
                    mat::button({
                        .label = words::retry(),
                        .on_click = library.filters.retry,
                        .variant = mat::ButtonVariant::Text,
                    }),
                }
                    .gap(12)
                    .style(NodeStyleBuilder {}.padding(24).build());
        }
        auto body = detail_frame(sites, rstd::move(content), detail_panel);
        body = library_selection_sheet(size, rstd::move(body), cx::read(library.selection.state), playlist_view.clone(), library.selection_sheet);
        auto sort = library_sort_menu(show_sort, sort_anchor, library.controls, close_sort);
        return cx::fragment({
            cx::window_popup_host(rstd::move(body), { rstd::move(sort) }),
            filter_visible ? cx::overlay_portal(filter_overlay(size, library.filters, close_filters))
                           : cx::Element {},
        });
    }
    if (page == Page::Discover && status.phase == DaemonPhase::Ready)
        return discover_stack(size, compact_window, discover, remote_panel, artist_panel);
    const auto app_bar_height = mat::top_app_bar_collapsed_height();
    auto heading = words::status_connecting();
    auto detail = words::status_waiting();
    switch (status.phase) {
    case DaemonPhase::Discovering:
    case DaemonPhase::Connecting:
        break;
    case DaemonPhase::Starting:
        heading = words::status_starting();
        break;
    case DaemonPhase::Offline:
        heading = words::status_offline();
        detail = words::status_retrying();
        break;
    case DaemonPhase::Incompatible:
        heading = words::status_incompatible();
        detail = words::status_incompatible_help();
        break;
    case DaemonPhase::Ready:
        heading = words::status_ready();
        detail = words::status_unavailable();
        break;
    }
    auto lines = cx::elements({
        cx::text(heading.as_str())
            .format(theme.typography.get(mat::TypographyRole::TitleMedium).format())
            .color(theme.colors.on_surface),
        cx::text(detail.as_str()).format(body).color(theme.colors.on_surface_variant),
    });
    if (!status.message.is_empty())
        lines.push(cx::text(status.message.as_str()).format(body).color(theme.colors.on_surface_variant));
    auto message =
        cx::column(rstd::move(lines))
            .style(NodeStyleBuilder {}
                       .gap(8)
                       .padding(24)
                       .max_width(480)
                       .horizontal(Alignment::Center)
                       .vertical(Alignment::Center)
                       .build());
    auto toolbar = mat::TopAppBarArgs { .title = root_page_title(page) };
    auto unavailable =
        cx::Column {
            mat::top_app_bar(rstd::move(toolbar)),
            cx::Stack { rstd::move(message) }.style(
                NodeStyleBuilder {}.width(size.width).height(size.height - app_bar_height).build()),
        }
            .style(NodeStyleBuilder {}
                       .width(size.width)
                       .height(size.height)
                       .background(theme.colors.surface)
                       .build());
    return unavailable;
}
} // namespace

export [[vui::compose]]
auto shell(vui::host::WindowCaption *caption, vui::state::Value<vui::Size> viewport, vui::state::Value<DaemonView> connection,
           LibraryPageInputs library, DiscoverRouteInputs discover,
           DisplaysPageInputs displays, StatusPageInputs diagnostics, PlaylistWindowInputs playlists,
           PluginWindowInputs plugins,
           vui::state::Value<mat::Theme> appearance,
           vui::state::Value<cx::LocaleContext> language, SettingsOverlayInputs settings,
           mat::SnackbarHostState notices) -> cx::Element {
    const auto size = cx::read(viewport);
    auto selection = cx::state(Page::Wallpapers);
    const auto selected = selection.get();
    const auto close_playlist_editor = playlists.editor_actions.close;
    playlists.editor_actions.close = mat::ClickAction { [close_playlist_editor, return_to_list = playlists.actions.back_to_list] {
        close_playlist_editor();
        return_to_list();
    } };
    const auto logs_open = cx::state(false);
    const auto close_logs = mat::ClickAction { [logs_open] {
        (void)logs_open.set(false);
    } };
    const auto kill_target = cx::state(None<StatusKillTarget>());
    const auto close_kill = mat::ClickAction { [kill_target] {
        (void)kill_target.set(None<StatusKillTarget>());
    } };
    diagnostics.open_logs = mat::ClickAction { [logs_open] {
        (void)logs_open.set(true);
    } };
    diagnostics.confirm_kill = cx::Action<void(StatusKillTarget)> { [kill_target](StatusKillTarget target) {
        (void)kill_target.set(Some(rstd::move(target)));
    } };
    const auto discover_scope = cx::read(discover.tweak_scope);
    const auto artist_scope = cx::read(discover.artist_tweak_scope);
    const auto discover_browser = cx::read(discover.page.snapshot);
    const auto artist_browser = cx::read(discover.artist_page.snapshot);
    auto discover_tweak_target = cx::state(DiscoverTweakPresentation { discover_scope, discover_browser.clone() });
    auto discover_tweak_open = cx::state(false);
    const auto presented_tweak = discover_tweak_target.get();
    const bool requested_tweak = discover_tweak_open.get();
    const bool is_artist = cx::read(discover.artist).is_some();
    const auto filter_owner = cx::state(DiscoverOwner::None);
    const auto active_filter_owner = filter_owner.get();
    const auto discover_owner = is_artist ? DiscoverOwner::Artist : DiscoverOwner::Browser;
    const bool show_discover_filters = active_filter_owner == discover_owner && selected == Page::Discover && cx::snapshot(connection).value().phase == DaemonPhase::Ready;
    const auto close_discover_filters = mat::ClickAction { [filter_owner] {
        (void)filter_owner.set(DiscoverOwner::None);
    } };
    if (active_filter_owner != DiscoverOwner::None && !show_discover_filters)
        cx::effect({ cx::Key { "dismiss-obsolete-discover-filters"_str } }, [close_discover_filters](cx::CommittedContext &) {
            close_discover_filters();
            return cx::EffectLease {};
        });
    discover.page.open_filters = mat::ClickAction { [filter_owner] {
        (void)filter_owner.set(DiscoverOwner::Browser);
    } };
    discover.artist_page.open_filters = mat::ClickAction { [filter_owner] {
        (void)filter_owner.set(DiscoverOwner::Artist);
    } };
    const auto current_scope = is_artist ? artist_scope : discover_scope;
    const bool show_discover_tweak = requested_tweak && selected == Page::Discover &&
                                     cx::snapshot(connection).value().phase == DaemonPhase::Ready && presented_tweak.artist == is_artist &&
                                     DiscoverTweakScope::Ptr::ptr_eq(current_scope, presented_tweak.scope);
    auto close_discover_tweak = mat::ClickAction { [discover_tweak_open] {
        (void)discover_tweak_open.set(false);
    } };
    if (requested_tweak && !show_discover_tweak) {
        cx::effect({ cx::Key { "dismiss-obsolete-discover-tweak"_str } },
                   [close_discover_tweak](cx::CommittedContext &) {
                       close_discover_tweak();
                       return cx::EffectLease {};
                   });
    }
    const auto bind_tweak = [&](DiscoverPageInputs &page, DiscoverTweakScope::Ptr scope, DiscoverSnapshot::Ptr snapshot, LibraryViewOptions view, bool artist) {
        const bool shown = show_discover_tweak && presented_tweak.artist == artist;
        page.view_options = view;
        page.tweak_preferences = discover.tweak_preferences;
        page.tweak_open = shown;
        page.tweak = mat::ClickAction { [discover_tweak_open, discover_tweak_target, close_discover_tweak, scope, snapshot = rstd::move(snapshot), artist, shown] {
            if (shown) {
                close_discover_tweak();
            } else if (discover_tweak_target.set({ scope, snapshot.clone(), artist }).is_ok()) {
                (void)discover_tweak_open.set(true);
            }
        } };
    };
    bind_tweak(discover.page,
               discover_scope,
               discover_browser.clone(),
               cx::read(discover_scope->controls.view),
               false);
    bind_tweak(discover.artist_page,
               artist_scope,
               artist_browser.clone(),
               cx::read(artist_scope->controls.view),
               true);
    auto tweak = cx::state(false);
    auto badge_rules = cx::state(false);
    const auto show_tweak = selected == Page::Wallpapers && tweak.get();
    const auto show_badge_rules = show_tweak && badge_rules.get();
    auto open_badge_rules = mat::ClickAction { [badge_rules] {
        (void)badge_rules.set(true);
    } };
    auto close_badge_rules = mat::ClickAction { [badge_rules] {
        (void)badge_rules.set(false);
    } };
    auto toggle_tweak = mat::ClickAction { [tweak, close_playlists = playlists.actions.close] {
        if (auto current = vui::state::read(tweak.value())) {
            if (!current->value())
                close_playlists();
            (void)tweak.set(!current->value());
        }
    } };
    auto close_tweak = mat::ClickAction { [tweak, close_badge_rules] {
        close_badge_rules();
        (void)tweak.set(false);
    } };
    const auto removal = cx::state(RemovalRequest {});
    const auto remove_batch = library.selection_sheet.remove;
    library.selection_sheet.remove = cx::Action<void(u64)> { [removal](u64 serial) {
        (void)removal.set(RemovalRequest { .batch = serial });
    } };
    const auto request_remove = cx::Action<void(u64)> { [removal](u64 serial) {
        (void)removal.set(RemovalRequest { .detail = serial });
    } };
    auto info_wallpaper = cx::state(InfoWallpaper {});
    auto sheet_visible = cx::state(false);
    auto info_above_sheet = cx::state(false);
    auto close_info = mat::ClickAction { [info_wallpaper] {
        (void)info_wallpaper.set(InfoWallpaper {});
    } };
    auto open_info = cx::Action<void(DetailSnapshot::Ptr)> { [info_wallpaper, sheet_visible, info_above_sheet](
                                                                 DetailSnapshot::Ptr item) {
        if (auto current = vui::state::read(sheet_visible.value()))
            (void)info_above_sheet.set(current->value());
        (void)info_wallpaper.set(InfoWallpaper { Some(rstd::move(item)) });
    } };
    const DetailDialogs dialogs { open_info, request_remove };
    const auto panel = cx::remember_ref<cx::MovableContent>(
        [inputs = library.detail, scale = library.scale, images = library.images, connection, dialogs] {
            return cx::MovableContent { [inputs, scale, images, connection, dialogs] [[vui::compose]] () -> cx::Element {
                const bool ready = cx::snapshot(connection).value().phase == DaemonPhase::Ready;
                return mat::tooltip_host({
                    .content =
                        cx::Content { [scale, images, ready, inputs, dialogs] [[vui::compose]] {
                            return wallpaper_detail_content(
                                cx::read(scale),
                                images,
                                ready,
                                inputs,
                                dialogs);
                        } },
                });
            } };
        });
    const auto detail_panel = *cx::require(panel.get());
    const auto remote_info_owner = cx::state(DiscoverOwner::None);
    const auto close_remote_info = mat::ClickAction { [remote_info_owner] {
        (void)remote_info_owner.set(DiscoverOwner::None);
    } };
    const auto remote = cx::remember_ref<cx::MovableContent>(
        [route = discover, remote_info_owner, renderers = library.detail.renderer_plugins] {
            return discover_panel(route, false, renderers, rstd::rc::make_rc<mat::ClickAction>(mat::ClickAction { [remote_info_owner] {
                                                               (void)remote_info_owner.set(DiscoverOwner::Browser);
                                                           } }).to_const());
        });
    const auto artist = cx::remember_ref<cx::MovableContent>(
        [route = discover, remote_info_owner, renderers = library.detail.renderer_plugins] {
            return discover_panel(route, true, renderers, rstd::rc::make_rc<mat::ClickAction>(mat::ClickAction { [remote_info_owner] {
                                                              (void)remote_info_owner.set(DiscoverOwner::Artist);
                                                          } }).to_const());
        });
    const auto remote_panel = *cx::require(remote.get());
    const auto artist_panel = *cx::require(artist.get());
    auto select = cx::Action<void(Page)> {
        [selection, close = library.detail.close, close_tweak, show_discover = discover.set_visible, close_remote_info, close_artist = discover.close_artist, close_logs, close_kill, close_playlists = playlists.actions.close, close_playlist_editor, discard_selection = library.discard_selection, close_plugin_settings = plugins.close_settings](Page page) {
            auto current = vui::state::read(selection.value());
            if (current.is_err())
                return;
            if (page == current->value()) {
                if (page == Page::Discover)
                    close_artist();
                return;
            }
            const auto previous = current->value();
            if (page != Page::Wallpapers) {
                close();
                close_tweak();
                close_playlists();
                close_playlist_editor();
                discard_selection();
            }
            if (previous == Page::Status) {
                close_logs();
                close_kill();
                close_plugin_settings();
            }
            (void)selection.set(page);
            if (page == Page::Discover || previous == Page::Discover) {
                close_remote_info();
                show_discover(page == Page::Discover);
            }
        }
    };
    const auto library_manager_open = cx::state(false);
    const bool show_library_manager = library_manager_open.get();
    const auto open_library_manager = mat::ClickAction {
        [library_manager_open, refresh = library.refresh_library_sources] {
            refresh();
            (void)library_manager_open.set(true);
        }
    };
    const auto close_library_manager = mat::ClickAction { [library_manager_open] {
        (void)library_manager_open.set(false);
    } };
    auto popup = cx::state(ShellDialog::None);
    auto set_dialog = cx::Action<void(ShellDialog)> { [popup, close_plugins = plugins.close](ShellDialog next) {
        if (auto current = vui::state::read(popup.value());
            current && current->value() == ShellDialog::Plugins && next != ShellDialog::Plugins)
            close_plugins();
        (void)popup.set(next);
    } };
    auto show_plugins = mat::ClickAction { [set_dialog, refresh = plugins.refresh] {
        refresh();
        set_dialog(ShellDialog::Plugins);
    } };
    auto show_settings = mat::ClickAction { [set_dialog, refresh = settings.refresh] {
        refresh();
        set_dialog(ShellDialog::Settings);
    } };
    auto show_about = mat::ClickAction { [set_dialog] {
        set_dialog(ShellDialog::About);
    } };
    auto close_popup = mat::ClickAction { [set_dialog] {
        set_dialog(ShellDialog::None);
    } };
    const auto chrome = cx::read(caption->value());
    const Scalar caption_height = chrome.visible ? 44 : 0;
    cx::OptionalContent title_bar;
    if (chrome.visible) {
        PlaybackIslandInputs playback {
            .playlists = playlists.state,
            .playing = library.now_playing,
            .daemon = connection,
            .status = diagnostics.state,
            .images = library.images,
            .step = playlists.step,
            .toggle = diagnostics.toggle,
        };
        title_bar = [caption, chrome, caption_height, size, playback, show_plugins, show_settings] [[vui::compose]] {
            Vec<mat::WindowTitleBarAction> actions;
            actions.push({ l10n::plugins::title(), icons::extension(), show_plugins });
            actions.push({ l10n::window::settings(), icons::settings(), show_settings });
            return mat::window_title_bar({
                .title = "Waywallen"_Str,
                .width = size.width,
                .controls = caption->controls(chrome),
                .actions = rstd::move(actions),
                .center = [playback, size] [[vui::compose]] (Scalar available) {
                    return playback_island(playback, available, size);
                },
                .height = caption_height,
                .center_min_width = playback_island_min_width,
            });
        };
    }
    diagnostics.open_plugins = show_plugins;
    diagnostics.show_window_actions = !chrome.visible;
    diagnostics.open_settings = show_settings;
    diagnostics.open_about = show_about;
    const auto dialog = popup.get();
    auto navigation = cx::Content {
        [size, title_bar, selected, selection, select, connection, library, discover = rstd::move(discover), displays, diagnostics, playlists, plugins, settings, notices, logs_open, kill_target, close_logs, close_kill, dialog, show_plugins, show_settings, show_about, close_popup, show_tweak, toggle_tweak, detail_panel, remote_panel, artist_panel, close_tweak, info_wallpaper, close_info, sheet_visible, info_above_sheet, show_badge_rules, open_badge_rules, close_badge_rules, show_discover_tweak, presented_tweak, close_discover_tweak, show_discover_filters, is_artist, close_discover_filters, remote_info_owner, close_remote_info, discover_owner, show_library_manager, open_library_manager, close_library_manager] [[vui::compose]] () -> cx::Element {
            auto surface = root_navigation(size,
                                           { selection.value(), select, settings.preferences, settings.updates, show_plugins, show_settings, show_about, discover.artist_active, discover.close_artist, { library.now_playing, library.images, [discard = library.discard_selection, open = library.open, close_tweak](LibrarySnapshot::Row row) {
                                                                                                                                                                                                             discard();
                                                                                                                                                                                                             close_tweak();
                                                                                                                                                                                                             (*open.get())(rstd::move(row));
                                                                                                                                                                                                         } } },
                                           title_bar,
                                           cx::ContentFor<Page, vui::Size> { [size, connection, library, discover, displays, diagnostics, playlists, show_tweak, toggle_tweak, close_tweak, open_library_manager, detail_panel, remote_panel, artist_panel] [[vui::compose]] (Page page, vui::Size content_size) -> cx::Element {
                                               return page_content(page, content_size, size.width < 600, connection, library, discover, displays, diagnostics, playlists, show_tweak, toggle_tweak, close_tweak, open_library_manager, detail_panel, remote_panel, artist_panel);
                                           } },
                                           cx::ContentFor<Scalar> { [size, settings, dialog, close_popup, show_tweak, close_tweak, playlists, plugins, diagnostics, logs_open, kill_target, close_logs, close_kill, images = library.images, library_scale = library.scale, filter_options = library.filters.options, detail_panel, remote_panel, artist_panel, selected, connection, detail = library.detail, controls = library.controls, badges = library.badges, info_wallpaper, close_info, sheet_visible, info_above_sheet, show_badge_rules, open_badge_rules, close_badge_rules, discover, show_discover_tweak, presented_tweak, close_discover_tweak, show_discover_filters, is_artist, close_discover_filters, remote_info_owner, close_remote_info, discover_owner, show_library_manager, management = library.management, close_library_manager] [[vui::compose]] (Scalar page_width) -> cx::Element {
                                               const auto &snapshot = cx::read(detail.detail);
                                               const auto connection_state = cx::snapshot(connection);
                                               const auto &daemon = connection_state.value();
                                               const bool ready = daemon.phase == DaemonPhase::Ready;
                                               const bool use_sheet = !detail_docks(page_width, size.width < 600);
                                               const bool library_host = selected == Page::Wallpapers && (!ready || use_sheet);
                                               const bool sheet = library_host && snapshot->row.is_some();
                                               cx::effect({ cx::Key { vui::Serial(sheet) } },
                                                          [sheet, sheet_visible, info_above_sheet](cx::CommittedContext &) {
                                                              (void)sheet_visible.set(sheet);
                                                              if (!sheet)
                                                                  (void)info_above_sheet.set(false);
                                                              return cx::EffectLease {};
                                                          });
                                               auto detail_layer = detail_sheet(library_host, sheet, detail_panel, detail.close, { .focus_first_item = false })
                                                                       .key(cx::Key { "wallpaper-detail-sheet"_str });
                                               const bool discover_visible = selected == Page::Discover && ready;
                                               const bool discover_host = discover_visible && use_sheet;
                                               const bool discover_open = discover_visible &&
                                                                          cx::read(is_artist ? discover.artist_detail : discover.detail)->row;
                                               auto remote_layer = detail_sheet(discover_host && !is_artist, discover_open, remote_panel, discover.detail_actions.close)
                                                                       .key(cx::Key { "discover-detail-sheet"_str });
                                               auto artist_layer = detail_sheet(discover_host && is_artist, discover_open, artist_panel, discover.artist_detail_actions.close)
                                                                       .key(cx::Key { "artist-detail-sheet"_str });
                                               cx::Element remote_info_layer;
                                               const auto info_owner = remote_info_owner.get();
                                               if (info_owner != DiscoverOwner::None) {
                                                   if (info_owner == discover_owner && discover_open) {
                                                       remote_info_layer = mat::tooltip_host({
                                                           .content = cx::Content { [size,
                                                                                     discover,
                                                                                     renderer_types =
                                                                                         detail.renderer_plugins,
                                                                                     close_remote_info,
                                                                                     is_artist] [[vui::compose]] {
                                                               const auto &item = cx::read(
                                                                   is_artist ? discover.artist_detail : discover.detail);
                                                               if (!item->row)
                                                                   return cx::Element {};
                                                               const auto &page = is_artist ? discover.artist_page : discover.page;
                                                               const auto &browser = cx::read(page.snapshot);
                                                               auto source = browser->find_source((*item->row)->source_id.as_str());
                                                               return remote_info(size, item.clone(), rstd::move(source), cx::read(discover.acquisition), cx::read(renderer_types), cx::read(discover.translations), close_remote_info, discover.detail_actions.open_link);
                                                           } },
                                                       });
                                                   } else {
                                                       cx::on_commit([close_remote_info](cx::CommittedContext &) -> cx::ComposeResult<empty> {
                                                           close_remote_info();
                                                           return Ok(empty {});
                                                       });
                                                   }
                                               }
                                               const auto info_state = cx::snapshot(info_wallpaper);
                                               const auto &info = info_state.value().detail;
                                               auto info_layer = info ? wallpaper_info(size, info->clone(), detail.labels, close_info)
                                                                            .key(cx::Key { "wallpaper-info-popup"_str })
                                                                      : cx::Element {};
                                               const bool above = info_above_sheet.get();
                                               Option<cx::Content> rules;
                                               if (show_badge_rules)
                                                   rules = Some(
                                                       cx::Content { [size, badges, close_badge_rules] [[vui::compose]] {
                                                           return mat::tooltip_host({
                                                               .content =
                                                                   cx::Content {
                                                                       [size, badges, close_badge_rules] [[vui::compose]] {
                                                                           return badge_rules_popup(
                                                                               size,
                                                                               badges,
                                                                               close_badge_rules);
                                                                       } },
                                                           });
                                                       } });
                                               cx::Element filters_layer;
                                               if (show_discover_filters) {
                                                   const auto &page = is_artist ? discover.artist_page : discover.page;
                                                   const auto data = cx::read(page.snapshot);
                                                   if (auto source = data->find_source(data->source_id.as_str()); source && !(*source)->needs_login) {
                                                       const auto scope = cx::group(cx::Key { data->source_id.as_str() });
                                                       auto locale = cx::current_locale().message_locale;
                                                       filters_layer = discover_filter_dialog(size.width, data.clone(), source.unwrap(), page.snapshot, cx::read(page.translations), locale, page.apply_filters, close_discover_filters);
                                                   }
                                               }
                                               auto manage_actions = discover.manage_actions;
                                               if (is_artist)
                                                   manage_actions.refresh_helpers = discover.refresh_artist_helpers;
                                               const auto &manage_browser = is_artist ? discover.artist_page : discover.page;
                                               auto manage_layer = remote_manage(size, cx::read(manage_browser.snapshot), cx::read(discover.management), cx::read(discover.translations), manage_browser.images, cx::read(manage_browser.scale), rstd::move(manage_actions));
                                               const auto &playlist_view = cx::read(playlists.state);
                                               cx::Element playlists_layer, hidden_layer, playlist_edit_layer;
                                               if (selected == Page::Wallpapers && ready) {
                                                   playlists_layer = playlist_sheet(size, playlist_view.clone(), playlists.actions);
                                                   hidden_layer = hidden_wallpapers(size, playlist_view.clone(), images, cx::read(library_scale), playlists.actions);
                                               }
                                               if (selected == Page::Wallpapers) {
                                                   const auto &editing = cx::read(playlists.editor);
                                                   if (editing->opened)
                                                       playlist_edit_layer = playlist_editor(size, editing.clone(), cx::read(detail.renderer_plugins), images, cx::read(library_scale), playlists.editor_actions, cx::read(discover.translations), cx::read(filter_options));
                                               }
                                               cx::Element plugin_layer;
                                               if (dialog == ShellDialog::Plugins) {
                                                   auto inputs = plugins.page;
                                                   inputs.can_pick_zip = inputs.can_pick_zip && !cx::read(plugins.picking_file);
                                                   plugin_layer = plugin_manage_overlay(size, inputs, close_popup);
                                               }
                                               const auto &kill = kill_target.get();
                                               const auto &component_settings = cx::read(plugins.settings.state);
                                               if (component_settings->saved)
                                                   cx::effect({ cx::Key { "plugin-settings-saved"_str } },
                                                              [close = plugins.close_settings](cx::CommittedContext &) {
                                                                  close();
                                                                  return cx::EffectLease {};
                                                              });
                                               if (!ready && kill)
                                                   cx::effect({ cx::Key { "dismiss-obsolete-kill"_str } }, [close_kill](cx::CommittedContext &) {
                                                       close_kill();
                                                       return cx::EffectLease {};
                                                   });
                                               return cx::fragment({
                                                   above ? rstd::move(detail_layer) : rstd::move(info_layer),
                                                   above ? rstd::move(info_layer) : rstd::move(detail_layer),
                                                   rstd::move(remote_layer),
                                                   rstd::move(artist_layer),
                                                   rstd::move(remote_info_layer).key(cx::Key { "discover-info-popup"_str }),
                                                   library_controls_overlay(show_tweak, controls, badges, open_badge_rules, close_tweak, rstd::move(rules)),
                                                   discover_tweak_overlay(show_discover_tweak, presented_tweak, discover, close_discover_tweak)
                                                       .key(cx::Key { "discover-tweak-sheet"_str }),
                                                   rstd::move(filters_layer).key(cx::Key { "discover-filter-dialog"_str }),
                                                   rstd::move(manage_layer).key(cx::Key { "discover-manage-popup"_str }),
                                                   show_library_manager ? library_management_dialog(size, management, close_library_manager)
                                                                              .key(cx::Key { "library-management-popup"_str })
                                                                        : cx::Element {},
                                                   rstd::move(playlists_layer).key(cx::Key { "playlist-overlay"_str }),
                                                   rstd::move(hidden_layer).key(cx::Key { "hidden-wallpapers-page"_str }),
                                                   rstd::move(playlist_edit_layer).key(cx::Key { "playlist-editor-page"_str }),
                                                   selected == Page::Status && logs_open.get()
                                                       ? status_log_dialog(size, diagnostics, close_logs).key(cx::Key { "status-logs"_str })
                                                       : cx::Element {},
                                                   selected == Page::Status && ready && kill
                                                       ? status_kill_dialog(*kill, diagnostics, close_kill).key(cx::Key { "status-kill"_str })
                                                       : cx::Element {},
                                                   rstd::move(plugin_layer).key(cx::Key { "plugin-manager-page"_str }),
                                                   selected == Page::Status && component_settings->schema && !component_settings->saved
                                                       ? plugin_settings_overlay(size, plugins.settings, plugins.close_settings)
                                                             .key(cx::Key { component_settings->component_name.as_str() })
                                                       : cx::Element {},
                                                   dialog == ShellDialog::Settings || dialog == ShellDialog::About
                                                       ? settings_overlay(size, settings, close_popup, dialog == ShellDialog::About, daemon.daemon_version.as_str())
                                                       : cx::Element {},
                                               });
                                           } });
            return cx::Stack { rstd::move(surface), top_notices(size.width, notices) };
        }
    };
    auto themed_body = cx::Content {
        [selected, connection, detail = library.detail, navigation = rstd::move(navigation), removal, remove_batch, batch = library.selection.state]
        [[vui::compose]] () -> cx::Element {
            const auto &snapshot = cx::read(detail.detail);
            const bool active = selected == Page::Wallpapers && snapshot->row.is_some();
            const bool connected = cx::snapshot(connection).value().phase == DaemonPhase::Ready;
            auto send = cx::Action<void(WallpaperPresetCommand)> {
                [edit = detail.edit_preset, row = snapshot->row.clone()](WallpaperPresetCommand command) {
                    if (row)
                        edit((*row)->id.as_str(), rstd::move(command));
                }
            };
            auto body = detail_presets(snapshot.clone(), active, connected, rstd::move(send), detail.refresh, detail.preset_notice, navigation);
            return removal_host(rstd::move(body), removal, connected && selected == Page::Wallpapers, snapshot.clone(), detail.mutate, batch, remove_batch);
        }
    };
    auto content = mat::with_theme({
        .theme = cx::read(appearance),
        .content = cx::Content { [body = rstd::move(themed_body)] [[vui::compose]] {
            return mat::color_picker_host({
                .content = cx::Content { [body] [[vui::compose]] {
                    return mat::dropdown_menu_host({
                        .content = cx::Content { [body] [[vui::compose]] {
                            return mat::tooltip_host({ .content = body });
                        } },
                    });
                } },
            });
        } },
    });
    auto window = cx::provide({ window_insets_local().provides(vui::Insets { .top = caption_height }) },
                              rstd::move(content));
    return cx::with_locale(cx::snapshot(language).value().clone(), rstd::move(window));
}
} // namespace waywallen::vui_ui
