module waywallen.vui_ui;
import :window;
import :window.brand;
import :window.shell;
import :backend.connection;
import :backend.plugin_translation;
import :backend.plugin_translation_feed;
import :backend.renderer_plugins;
import :desktop.external_link;
import :desktop.file_picker;
import :desktop.ui_instance;
import :desktop.window_state;
import :discover.acquisition;
import :discover.detail_feed;
import :discover.detail_page;
import :discover.feed;
import :discover.manage_feed;
import :discover.manage_page;
import :discover.model;
import :discover.page;
import :discover.tweak_state;
import :discover.value_labels;
import :images.thumbnails;
import :l10n.discover;
import :l10n.detail_properties;
import :l10n.library;
import :l10n.plugins;
import :l10n.remote;
import :l10n.settings;
import :library.badge_controls;
import :library.badge_settings;
import :library.browser_controls;
import :library.detail_feed;
import :library.detail_page;
import :library.detail_presets;
import :library.detail_properties;
import :library.detail_properties_model;
import :library.feed;
import :library.filter_options;
import :library.filter_overlay;
import :library.filter_rules;
import :library.filter_settings;
import :library.management;
import :library.management_state;
import :library.model;
import :library.page;
import :library.scan;
import :library.selection;
import :library.selection_sheet;
import :library.view_options;
import :presentation.apply;
import :presentation.display_commands;
import :presentation.now_playing;
import :presentation.target_layout;
import :presentation.targets;
import :playlists.edit_feed;
import :playlists.editor;
import :playlists.feed;
import :playlists.sheet;
import :playlists.smart_selection;
import :plugins.feed;
import :plugins.page;
import :plugins.settings_feed;
import :displays.canvas_commands;
import :displays.page;
import :settings.image_cache_preferences;
import :settings.language;
import :settings.overlay;
import :settings.page_feed;
import :settings.preferences;
import :settings.theme_colors;
import :settings.updates;
import :status.feed;
import :status.page;
import rstd;
import vui;
import vui.host;
import vui.host.chrome;
import vui.material3;
import vectext;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace cx = vui::compose;
namespace host = vui::host;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
namespace {
using DiscoverTweakCell = vui::state::Cell<DiscoverTweakScope::Ptr>;
enum class CopyFeedback { Shared,
                          Discover };

struct LibraryFolderRequest {
    u64 ticket {};
    Option<cx::Action<void(String)>> receive;
};

struct SceneTextureRequest {
    u64 selection;
    String key;
};

auto make_discover_tweak_scope(vui::state::Graph &owner, ref<str> source_id) -> DiscoverTweakScope::Ptr {
    LibraryViewOptions loaded;
    String load_error;
    auto saved = read_discover_view_options(source_id);
    if (saved.is_ok())
        loaded = saved.unwrap();
    else
        load_error = saved.unwrap_err();
    auto view = rstd::rc::make_rc<vui::state::Cell<LibraryViewOptions>>(owner.cell(loaded).unwrap());
    auto error = rstd::rc::make_rc<vui::state::Cell<String>>(owner.cell(rstd::move(load_error)).unwrap());
    return rstd::rc::make_rc<DiscoverTweakScope>(DiscoverTweakScope {
                                                     .source_id = String::make(source_id),
                                                     .controls = {
                                                         .view = view.get()->value(),
                                                         .view_error = error.get()->value(),
                                                         .save_view = cx::Action<void(LibraryViewOptions)> { [id = String::make(source_id), view, error](
                                                                                                                 LibraryViewOptions next) mutable {
                                                             next = normalize_library_view(next);
                                                             if (auto previous = vui::state::read(view.get()->value()); previous && previous->value() == next)
                                                                 return;
                                                             auto stored = save_discover_view_options(id.as_str(), next);
                                                             if (!stored) {
                                                                 (void)error.get()->set(stored.unwrap_err());
                                                                 return;
                                                             }
                                                             (void)view.get()->set(next);
                                                             (void)error.get()->set(String {});
                                                         } },
                                                     },
                                                 })
        .to_const();
}

auto activate_discover_tweak_scope(vui::state::Graph &owner, DiscoverTweakCell &selected,
                                   const DiscoverTweakCell &other, ref<str> id) -> bool {
    if (auto current = vui::state::read(selected.value()); current && current->value()->source_id.as_str() == id)
        return true;
    if (auto reused = vui::state::read(other.value()); reused && reused->value()->source_id.as_str() == id)
        return selected.set(reused->value()).is_ok();
    return selected.set(make_discover_tweak_scope(owner, id)).is_ok();
}

constexpr auto image_cache_bytes(u32 mib) -> vui::Serial {
    return vui::Serial(mib.to_primitive()) * 1024 * 1024;
}

auto apply_image_preferences(host::Application &app, ThumbnailStore &thumbnails,
                             const ImageCachePreferences &prefs, const ImageCachePreferences *previous = nullptr) -> bool {
    if (!previous || previous->texture_mib != prefs.texture_mib) {
        auto configured = app.set_image_retention_bytes(image_cache_bytes(prefs.texture_mib));
        if (!configured) {
            rstd::io::eprintln("Could not configure the image GPU cache: stage={}", unsigned(configured.unwrap_err().stage));
            return false;
        }
    }
    if ((!previous || previous->decode_mib != prefs.decode_mib) &&
        !thumbnails.set_retained_decode_bytes(image_cache_bytes(prefs.decode_mib)))
        return false;
    if (!previous || previous->preview_quality != prefs.preview_quality || previous->gif_fps != prefs.gif_fps)
        thumbnails.set_preview_options(prefs.preview_quality, prefs.gif_fps);
    return true;
}

using CacheMessage = String (l10n::settings::Messages::*)() const;

template <class View, class Update>
auto publish_cache_update(vui::state::Cell<View> &state, const Option<Update> &update,
                          const mat::SnackbarHostState &notices, CacheMessage cleared,
                          CacheMessage failed) -> bool {
    if (!update)
        return true;
    if (state.set(update->view).is_err())
        return false;
    using Notice = decltype(update->notice);
    if (update->notice == Notice::None)
        return true;
    const bool error = update->notice == Notice::Failed;
    mat::SnackbarRequest request {
        .message_content = [message = error ? failed : cleared](const cx::LocaleContext &context) {
            const auto words = l10n::settings::messages(context.message_locale.as_str());
            return (words.*message)();
        },
    };
    if (error) {
        request.duration = Some(mat::SnackbarDuration::Long);
        request.with_dismiss_action = true;
    }
    (void)notices.show(rstd::move(request));
    return true;
}

auto resolve_theme(const AppearancePreferences &preferences, const host::DesktopAppearance &desktop,
                   const ThemeColorOverrides &overrides) -> mat::Theme {
    const bool dark = preferences.theme == ThemePreference::Dark ||
                      (preferences.theme == ThemePreference::System &&
                       desktop.color_scheme == host::DesktopColorScheme::Dark);
    auto theme = dark ? mat::dark_theme() : mat::light_theme();
    theme.minimum_interactive_size = 32;
    auto rgb = default_accent_rgb;
    if (preferences.accent == AccentPreference::Custom)
        rgb = preferences.accent_rgb;
    else if (desktop.accent_rgb)
        rgb = *desktop.accent_rgb;
    const auto seed = mat::color_from_argb(rgb | u32(0xff000000));
    auto scheme = mat::color_scheme_from_seed(
        seed,
        { .variant = mat::ColorSchemeVariant::Neutral, .dark = dark });
    if (scheme.is_ok())
        theme.colors = rstd::move(scheme).unwrap();
    overrides.apply(theme.colors, dark);
    return theme;
}

auto stopped_playlist_notice(const StoppedPlaylist &playlist, const TargetSnapshot::Ptr &targets)
    -> mat::SnackbarRequest {
    using rstd::sync::Arc;
    return { .message_content = [row = Arc<StoppedPlaylist>::make(playlist.clone()),
                                 targets = targets.clone()](const cx::LocaleContext &context) {
        const auto words = l10n::library::messages(context.message_locale.as_str());
        const auto name = row->name.is_empty()
                              ? words.apply_playlist_number(rstd::format("{}", row->id).as_str())
                              : row->name.clone();
        if (row->all_displays)
            return words.apply_playlist_all_displays(name.as_str());
        String labels;
        for (auto id : row->display_ids) {
            if (!labels.is_empty())
                labels.push_str(", "_str);
            const auto *display = targets ? targets->find_display(id) : nullptr;
            const auto label = display
                                   ? display->display_label()
                                   : words.apply_display_number(rstd::format("{}", id).as_str());
            labels.push_str(label.as_str());
        }
        return words.apply_playlist_displays(name.as_str(), labels.as_str());
    } };
}

auto copyable_error_notice(ref<str> error) -> mat::SnackbarRequest {
    using namespace l10n::library;
    auto notice = mat::SnackbarRequest { .message = String::make(error),
                                         .with_dismiss_action = true,
                                         .duration = Some(mat::SnackbarDuration::Indefinite) };
    if (error->is_empty())
        notice.message_content = [](const cx::LocaleContext &context) {
            return l10n::library::messages(context.message_locale.as_str()).apply_failed();
        };
    notice.action_label_content = [](const cx::LocaleContext &context) {
        return l10n::library::messages(context.message_locale.as_str()).error_copy();
    };
    notice.action_content = Some(mat::SnackbarActionContent {
        [message = String::make(error)](cx::Element button, mat::SnackbarId, cx::Action<void()> complete) {
            return cx::with_clipboard_write(rstd::move(button),
                                            message.is_empty() ? apply_failed() : message.clone(),
                                            cx::ClipboardWriteCompletion { [complete](Result<empty, vui::ClipboardError> result) {
                                                if (result.is_ok())
                                                    complete();
                                            } });
        } });
    return notice;
}

auto control_failure_text(const l10n::remote::Messages &words, ControlErrorKind kind, ref<str> fallback) -> String {
    switch (kind) {
    case ControlErrorKind::TimedOut:
        return words.control_timed_out();
    case ControlErrorKind::Closed:
        return words.control_closed();
    case ControlErrorKind::QueueFull:
        return words.control_queue_full();
    default:
        return String::make(fallback);
    }
}

auto acquisition_notice(AcquisitionNotice notice, const PluginTranslations &translations, ref<str> locale)
    -> Option<mat::SnackbarRequest> {
    auto detail = translations.translate(notice.localized, locale);
    if (detail.is_empty())
        detail = rstd::move(notice.error);
    if (notice.kind == AcquisitionNoticeKind::SubscriptionStatusFailed && detail.is_empty())
        return None();
    if (notice.source)
        detail = (*notice.source)->display_hint(translations, locale);
    return Some(
        mat::SnackbarRequest { .message_content = [kind = notice.kind,
                                                   failure = notice.source ? Option<ControlErrorKind>() : notice.failure,
                                                   raw = rstd::move(detail)](const cx::LocaleContext &context) {
            const auto words = l10n::remote::messages(context.message_locale.as_str());
            const auto detail = failure ? control_failure_text(words, *failure, raw.as_str()) : raw.clone();
            switch (kind) {
            case AcquisitionNoticeKind::DownloadRejected:
                return words.acquire_rejected_notice(detail.as_str());
            case AcquisitionNoticeKind::DownloadFailed:
                return words.acquire_failed_notice(detail.as_str());
            case AcquisitionNoticeKind::Removed:
                return words.acquire_removed_notice();
            case AcquisitionNoticeKind::RemoveFailed:
                return words.acquire_remove_failed_notice(detail.as_str());
            case AcquisitionNoticeKind::SubscriptionChangedFailed:
                return words.acquire_subscription_changed_failed_notice(detail.as_str());
            case AcquisitionNoticeKind::SubscriptionStatusFailed:
                return words.acquire_subscription_status_failed_notice(detail.as_str());
            case AcquisitionNoticeKind::Subscribed:
            case AcquisitionNoticeKind::Unsubscribed: {
                auto text = kind == AcquisitionNoticeKind::Subscribed
                                ? words.acquire_subscription_accepted_notice()
                                : words.acquire_unsubscription_accepted_notice();
                if (!detail.is_empty()) {
                    text.push_str("\n"_str);
                    text.push_str(detail.as_str());
                }
                return text;
            }
            }
            return String {};
        } });
}

auto discover_inputs(rstd::rc::Rc<DiscoverFeed> feed, vui::state::Value<DiscoverSnapshot::Ptr> data,
                     vui::state::Value<PluginTranslations::Ptr> translations,
                     vui::state::Value<vui::Scalar> scale, ThumbnailStore *images,
                     rstd::rc::Rc<DiscoverDetailFeed> details,
                     rstd::rc::Rc<AcquisitionFeed> acquisition,
                     vui::state::Value<AcquisitionSnapshot::Ptr> installations,
                     vui::state::Value<DiscoverTweakState::Ptr> tweak_preferences,
                     cx::Action<void(DiscoverSnapshot::Source)> open_manage,
                     cx::Action<void()> copied,
                     vui::state::Value<RemoteManageSnapshot::Ptr> management,
                     cx::Action<void(RemoteManageIntent)> invoke_browser,
                     cx::Action<void(ref<str>, ref<str>, ref<str>)> choose_helper) -> DiscoverPageInputs {
    DiscoverPageInputs result {
        .snapshot = data,
        .translations = translations,
        .select = cx::Action<void(ref<str>)> { [feed](ref<str> id) mutable {
            feed.get()->select(id);
        } },
        .search = cx::Action<void(ref<str>)> { [feed](ref<str> query) mutable {
            feed.get()->search(query);
        } },
        .sort = cx::Action<void(ref<str>)> { [feed](ref<str> key) mutable {
            feed.get()->sort(key);
        } },
        .apply_filters = cx::Action<void(DiscoverFilters)> { [feed](DiscoverFilters draft) mutable {
            feed.get()->apply_filters(rstd::move(draft));
        } },
        .more = cx::Action<void()> { [feed]() mutable {
            feed.get()->more();
        } },
        .refresh = cx::Action<void()> { [feed]() mutable {
            feed.get()->refresh();
        } },
        .retry = cx::Action<void()> { [feed]() mutable {
            feed.get()->retry();
        } },
        .copied = rstd::move(copied),
        .open = cx::Action<void(DiscoverSnapshot::Row)> {
            [details, acquisition, data](DiscoverSnapshot::Row row) mutable {
                if (auto snapshot = vui::state::read(data))
                    if (auto source = snapshot->value()->find_source(row->source_id.as_str()))
                        acquisition.get()->observe(row.clone(), rstd::move(source).unwrap());
                details.get()->open(rstd::move(row));
            } },
        .scale = scale,
        .images = images,
        .installations = installations,
        .view_options = {},
        .tweak_preferences = tweak_preferences,
        .tweak = mat::ClickAction { [] {} },
        .open_filters = mat::ClickAction { [] {} },
        .open_manage = rstd::move(open_manage),
        .management = management,
        .invoke_browser = rstd::move(invoke_browser),
        .refresh_helpers = mat::ClickAction { [feed]() mutable {
            feed.get()->refresh_availability(true);
        } },
        .select_browser_helper = rstd::move(choose_helper),
    };
    return result;
}
} // namespace
} // namespace waywallen::vui_ui

namespace waywallen::vui_ui {
auto run_window(WindowOptions options) -> int {
    auto runtime =
        rstd::async::RuntimeBuilder::multi_thread().worker_threads(usize(1)).enable_all().build();
    if (!runtime) {
        rstd::io::eprintln("Could not start the Waywallen connection runtime");
        return 1;
    }
    const bool interactive = !options.smoke && !options.library_count && !options.ws_port;
#if defined(__linux__) && !defined(__ANDROID__)
    const bool single_ui_supported = interactive;
#else
    const bool single_ui_supported = false;
#endif
    auto saved_instance = read_single_ui_instance();
    if (!saved_instance)
        rstd::io::eprintln("{}", saved_instance.unwrap_err().as_str());
    const bool single_instance = saved_instance ? saved_instance.unwrap() : default_single_ui_instance;
    auto startup_token = rstd::env::var("XDG_ACTIVATION_TOKEN"_str).unwrap_or(String {});
    UiInstance ui_instance(runtime->handle());
    if (single_ui_supported && !runtime->block_on(ui_instance.claim(single_instance, startup_token.clone())))
        return 0;
    auto initial_activation = interactive && !startup_token.is_empty()
                                  ? Some(rstd::move(startup_token))
                                  : None<String>();
    auto saved_diagnostics = read_diagnostics_panel();
    if (!saved_diagnostics)
        rstd::io::eprintln("{}", saved_diagnostics.unwrap_err().as_str());
    const bool show_diagnostics = options.diagnostics ||
                                  (saved_diagnostics ? saved_diagnostics.unwrap() : default_diagnostics_panel);

    WindowState window_state;
    const vui::Size preferred_size { vui::Scalar(window_state.width()), vui::Scalar(window_state.height()) };
    constexpr auto decoration = host::WindowDecoration::Client;
    constexpr auto app_id = "org.waywallen.waywallen";
    host::Application app;
    auto opened = app.open({ .title = "Waywallen",
                             .width = window_state.width(),
                             .height = window_state.height(),
                             .validation = false,
                             .decoration = decoration,
                             .client_corner_radius = mat::window_corner_radius,
                             .app_id = app_id,
                             .diagnostics = show_diagnostics,
                             .icon = { .name = app_id, .rasterize = brand_icon } });
    if (opened.is_err()) {
        auto error = opened.unwrap_err();
        rstd::io::eprintln(
            "Couldn't open Waywallen: stage={} vk={}",
            unsigned(error.stage),
            int(error.result));
        return 1;
    }
    if (app.window().set_minimum_size(360, 420).is_err())
        return 1;
    auto wake = app.window().event_waker();
    if (!wake) {
        rstd::io::eprintln("Could not obtain the Waywallen window waker");
        return 1;
    }
    ui_instance.set_waker(*wake);

    auto &session = app.session();
    auto &document = session.document();
    auto fonts = Box<vectext::SystemTextService>::make(vui::memory_allocator(vui::MemoryKind::Text));
    if (document
            .set_text_service(Box<vui::TextService>::from_raw(
                rstd::move(fonts).into_raw().template cast<vui::TextService>()))
            .is_err())
        return 1;
    auto root = document.create<vui::Stack>().unwrap();
    document.mount(root).unwrap();
    DaemonConnection connection(runtime->handle(), options.ws_port, *wake);
    PluginTranslationFeed plugin_translation_feed(runtime->handle(), *wake);
    LibraryScan scan(runtime->handle(), *wake);
    auto feed = rstd::rc::make_rc<LibraryFeed>(runtime->handle(), *wake);
    auto initial_discover_prefs = read_discover_tweak_state();
    auto discover_browser_prefs = initial_discover_prefs
                                      ? rstd::rc::make_rc<DiscoverBrowserPreferences>(*initial_discover_prefs)
                                      : rstd::rc::make_rc<DiscoverBrowserPreferences>();
    auto discover = rstd::rc::make_rc<DiscoverFeed>(runtime->handle(), *wake, discover_browser_prefs);
    auto artist_feed = rstd::rc::make_rc<DiscoverFeed>(runtime->handle(), *wake, discover_browser_prefs);
    auto discover_details = rstd::rc::make_rc<DiscoverDetailFeed>(runtime->handle(), *wake);
    auto artist_details = rstd::rc::make_rc<DiscoverDetailFeed>(runtime->handle(), *wake);
    auto acquisition = rstd::rc::make_rc<AcquisitionFeed>(runtime->handle(), *wake);
    auto manage = rstd::rc::make_rc<RemoteManageFeed>(runtime->handle(), *wake);
    auto library_management = rstd::rc::make_rc<LibraryManagementFeed>(runtime->handle(), *wake);
    auto settings_feed = rstd::rc::make_rc<SettingsFeed>(runtime->handle(), *wake);
    auto plugin_settings = rstd::rc::make_rc<PluginSettingsFeed>(runtime->handle(), *wake);
    auto library_selection = rstd::rc::make_rc<LibrarySelectionFeed>(runtime->handle(), *wake);
    auto filters = rstd::rc::make_rc<FilterSettings>(runtime->handle(), *wake);
    auto options_feed = rstd::rc::make_rc<FilterOptionsFeed>(runtime->handle(), *wake);
    auto renderer_feed = rstd::rc::make_rc<RendererPluginsFeed>(runtime->handle(), *wake);
    auto detail = rstd::rc::make_rc<DetailFeed>(runtime->handle(), *wake);
    NowPlayingFeed now_playing(runtime->handle(), *wake);
    auto apply = rstd::rc::make_rc<ApplyFeed>(runtime->handle(), *wake);
    auto playlists = rstd::rc::make_rc<PlaylistFeed>(runtime->handle(), *wake);
    auto playlist_editor = rstd::rc::make_rc<PlaylistEditFeed>(runtime->handle(), *wake);
    auto plugins = rstd::rc::make_rc<PluginManageFeed>(runtime->handle(), *wake);
    DesktopRequests requests { app.window() };
    auto file_picker = rstd::rc::make_rc<DesktopFilePicker>(requests, runtime->handle(), *wake);
    auto folder_picker = rstd::rc::make_rc<DesktopFilePicker>(requests, runtime->handle(), *wake);
    auto texture_picker = rstd::rc::make_rc<DesktopFilePicker>(requests, runtime->handle(), *wake);
    auto texture_request = rstd::rc::make_rc<Option<SceneTextureRequest>>();
    auto folder_request = rstd::rc::make_rc<LibraryFolderRequest>();
    auto choose_library_folder =
        rstd::rc::make_rc<ChooseLibraryFolder>([folder_picker, folder_request](String title, cx::Action<void(String)> receive) mutable {
            const auto ticket = folder_picker.get()->start({ .title = rstd::move(title), .kind = FilePickerKind::Directory });
            if (ticket == u64())
                return cx::EffectLease {};
            folder_request.get()->ticket = ticket;
            folder_request.get()->receive = Some(rstd::move(receive));
            return cx::EffectLease { [folder_picker, folder_request, ticket]() mutable {
                if (folder_request->ticket != ticket)
                    return;
                (void)folder_picker.get()->cancel(ticket);
                *folder_request.get() = {};
            } };
        }).to_const();
    auto diagnostics = rstd::rc::make_rc<StatusFeed>(runtime->handle(), *wake);
    auto display_commands = rstd::rc::make_rc<DisplayCommands>(runtime->handle(), *wake);
    auto canvas_commands = rstd::rc::make_rc<CanvasCommands>(runtime->handle(), *wake);
    auto target_layout_commands = rstd::rc::make_rc<TargetLayoutCommands>(runtime->handle(), *wake);
    PresentationStore presentation;
    ThumbnailStore thumbnails(runtime->handle(), *wake);
    const auto cache_preferences = [&] {
        auto saved = read_image_cache_preferences();
        if (saved.is_ok())
            return saved.unwrap();
        rstd::io::eprintln("{}", saved.unwrap_err().as_str());
        return ImageCachePreferences {};
    }();
    if (!apply_image_preferences(app, thumbnails, cache_preferences))
        return 1;
    using LibraryView = LibrarySnapshot::Ptr;
    vui::state::Graph state;
    auto image_caches = state.cell(cache_preferences).unwrap();
    auto network_cache = state.cell(NetworkThumbnailCacheView {}).unwrap();
    auto local_cache = state.cell(LocalThumbnailCacheView {}).unwrap();
    auto set_image_cache = cx::Action<void(ImageCacheEdit)> {
        [&app, &thumbnails, &image_caches](ImageCacheEdit edit) {
            auto current = vui::state::read(image_caches.value());
            if (!current)
                return;
            const auto &previous = current->value();
            const auto next = edit.apply(previous);
            if (next == previous || !apply_image_preferences(app, thumbnails, next, &previous))
                return;
            (void)image_caches.set(next);
            if (auto saved = save_image_cache_preference(edit); !saved)
                rstd::io::eprintln("{}", saved.unwrap_err().as_str());
        }
    };
    const auto initial_scope = make_discover_tweak_scope(state, ""_str);
    auto discover_scope = state.cell(initial_scope, &DiscoverTweakScope::Ptr::ptr_eq).unwrap();
    auto artist_scope = state.cell(initial_scope, &DiscoverTweakScope::Ptr::ptr_eq).unwrap();
    using DiscoverTweakPrefs = rstd::sync::Arc<DiscoverTweakState>;
    auto discover_tweak_prefs = state.cell(initial_discover_prefs
                                               ? DiscoverTweakPrefs::make(initial_discover_prefs.unwrap())
                                               : DiscoverTweakPrefs::make(),
                                           &DiscoverTweakPrefs::ptr_eq)
                                    .unwrap();
    auto set_discover_badge_visibility = cx::Action<void(ref<str>, ref<str>, bool)> {
        [&discover_tweak_prefs](ref<str> source, ref<str> badge, bool visible) {
            auto saved = save_discover_badge_visibility(source, badge, visible);
            if (saved)
                (void)discover_tweak_prefs.set(DiscoverTweakPrefs::make(saved.unwrap()));
            else
                rstd::io::eprintln("{}", saved.unwrap_err().as_str());
        }
    };
    host::WindowCaption caption(app, state, decoration);
    auto viewport = state.cell(caption.update(preferred_size, 0)).unwrap();
    auto daemon = state.cell(DaemonView {}).unwrap();
    auto scan_pending = state.cell(false).unwrap();
    auto scale = state.cell(vui::Scalar(1)).unwrap();
    host::DesktopAppearance desktop;
    (void)app.window().watch_desktop_appearance();
    auto saved_preferences = read_appearance_preferences();
    AppearancePreferences loaded_preferences;
    String load_error;
    if (saved_preferences.is_ok())
        loaded_preferences = rstd::move(saved_preferences).unwrap();
    else
        load_error = rstd::move(saved_preferences).unwrap_err();
    const auto preferred_locales = host::preferred_locales();
    auto language = state.cell(ui_locale(loaded_preferences.language.as_str(),
                                         preferred_locales.as_slice()))
                        .unwrap();
    const auto theme_colors = read_theme_colors();
    auto initial_theme = resolve_theme(loaded_preferences, desktop, theme_colors);
    auto preferences = state.cell(rstd::move(loaded_preferences)).unwrap();
    auto appearance = state.cell(rstd::move(initial_theme)).unwrap();
    auto preferences_error = state.cell(rstd::move(load_error)).unwrap();
    AppUpdateChecker updates(runtime->handle(), *wake);
    auto update_state = state.cell(updates.snapshot(), &AppUpdateSnapshot::Ptr::ptr_eq).unwrap();
    auto diagnostics_panel = state.cell(show_diagnostics).unwrap();
    auto saved_quit = read_quit_with_daemon();
    if (!saved_quit)
        rstd::io::eprintln("{}", saved_quit.unwrap_err().as_str());
    auto quit_with_daemon = state.cell(saved_quit ? saved_quit.unwrap() : default_quit_with_daemon).unwrap();
    auto single_ui_instance = state.cell(single_instance).unwrap();
    auto set_single_ui_instance = cx::Action<void(bool)> {
        [&single_ui_instance, &ui_instance, &preferences_error, single_ui_supported](bool enabled) {
            if (!single_ui_supported)
                return;
            auto saved = save_single_ui_instance(enabled);
            if (!saved) {
                (void)preferences_error.set(rstd::move(saved).unwrap_err());
                return;
            }
            (void)single_ui_instance.set(enabled);
            ui_instance.set_enabled(enabled);
        }
    };
    auto save_preferences = cx::Action<void(AppearancePreferences)> {
        [&preferences, &appearance, &preferences_error, &desktop, &language, &preferred_locales, &theme_colors](
            AppearancePreferences settings) {
            auto current = vui::state::read(preferences.value());
            if (current.is_err())
                return;
            const auto &previous = current->value();
            if (previous == settings)
                return;
            auto saved = save_appearance_preferences(settings);
            if (saved.is_err()) {
                (void)preferences_error.set(rstd::move(saved).unwrap_err());
                return;
            }
            if (previous.theme != settings.theme || previous.accent != settings.accent ||
                previous.accent_rgb != settings.accent_rgb)
                (void)appearance.set(resolve_theme(settings, desktop, theme_colors));
            if (previous.language.as_str() != settings.language.as_str())
                (void)language.set(ui_locale(settings.language.as_str(), preferred_locales.as_slice()));
            (void)preferences.set(rstd::move(settings));
            (void)preferences_error.set(String {});
        }
    };
    auto library = state.cell(LibraryView::make(), &LibraryView::ptr_eq).unwrap();
    auto playing = state.cell(NowPlayingSnapshot::Ptr::make(), &NowPlayingSnapshot::Ptr::ptr_eq).unwrap();
    auto remote = state.cell(DiscoverSnapshot::Ptr::make(), &DiscoverSnapshot::Ptr::ptr_eq).unwrap();
    auto source_labels = state.cell(SourceValueLabels::Ptr::make(), &SourceValueLabels::Ptr::ptr_eq).unwrap();
    auto plugin_translations = state.cell(PluginTranslations::Ptr::make(), &PluginTranslations::Ptr::ptr_eq).unwrap();
    options_feed.get()->set_label_inputs({ source_labels.value(), plugin_translations.value() });
    auto artist_results = state.cell(DiscoverSnapshot::Ptr::make(), &DiscoverSnapshot::Ptr::ptr_eq).unwrap();
    auto remote_details = state.cell(DiscoverDetail::Ptr::make(), &DiscoverDetail::Ptr::ptr_eq).unwrap();
    auto artist_item = state.cell(DiscoverDetail::Ptr::make(), &DiscoverDetail::Ptr::ptr_eq).unwrap();
    auto acquisition_state = state.cell(AcquisitionSnapshot::Ptr::make(), &AcquisitionSnapshot::Ptr::ptr_eq).unwrap();
    auto installations = state.cell(AcquisitionSnapshot::Ptr::make(), &AcquisitionSnapshot::Ptr::ptr_eq).unwrap();
    auto manage_state = state.cell(RemoteManageSnapshot::Ptr::make(), &RemoteManageSnapshot::Ptr::ptr_eq).unwrap();
    auto library_management_state = state.cell(LibraryManagementSnapshot::Ptr::make(),
                                               &LibraryManagementSnapshot::Ptr::ptr_eq)
                                        .unwrap();
    auto settings_state = state.cell(SettingsSnapshot::Ptr::make(), &SettingsSnapshot::Ptr::ptr_eq).unwrap();
    auto plugin_settings_state = state.cell(PluginSettingsSnapshot::Ptr::make(), &PluginSettingsSnapshot::Ptr::ptr_eq).unwrap();
    auto library_selection_state = state.cell(LibrarySelectionSnapshot::Ptr::make(), &LibrarySelectionSnapshot::Ptr::ptr_eq).unwrap();
    auto playlist_state = state.cell(PlaylistSnapshot::Ptr::make(), &PlaylistSnapshot::Ptr::ptr_eq).unwrap();
    auto playlist_edit_state = state.cell(PlaylistEditSnapshot::Ptr::make(), &PlaylistEditSnapshot::Ptr::ptr_eq).unwrap();
    auto plugins_state = state.cell(PluginManageSnapshot::Ptr::make(), &PluginManageSnapshot::Ptr::ptr_eq).unwrap();
    auto picking_file = state.cell(false).unwrap();
    auto can_pick_texture = state.cell(true).unwrap();
    auto diagnostics_state = state.cell(StatusSnapshot::Ptr::make(), &StatusSnapshot::Ptr::ptr_eq).unwrap();
    using DisplayView = rstd::sync::Arc<DisplayCommandView>;
    auto display_command_state = state.cell(DisplayView::make(), &DisplayView::ptr_eq).unwrap();
    using CanvasView = rstd::sync::Arc<CanvasCommandView>;
    auto canvas_command_state = state.cell(CanvasView::make(), &CanvasView::ptr_eq).unwrap();
    using TargetLayoutView = TargetLayoutCommandView::Ptr;
    auto target_layout_state = state.cell(TargetLayoutView::make(), &TargetLayoutView::ptr_eq).unwrap();
    auto open_manage = cx::Action<void(DiscoverSnapshot::Source)> { [manage](DiscoverSnapshot::Source source) mutable {
        manage.get()->open(rstd::move(source));
    } };
    auto select_browser_helper = cx::Action<void(ref<str>, ref<str>, ref<str>)> {
        [&discover_tweak_prefs](ref<str> source, ref<str> action, ref<str> helper) {
            if (auto saved = save_discover_browser_helper(source, action, helper))
                (void)discover_tweak_prefs.set(DiscoverTweakPrefs::make(saved.unwrap()));
            else
                rstd::io::eprintln("{}", saved.unwrap_err().as_str());
        }
    };
    auto invoke_remote_action = cx::Action<void(RemoteManageIntent)> {
        [manage](RemoteManageIntent intent) mutable {
            manage.get()->invoke(rstd::move(intent));
        }
    };
    auto submit_acquisition = cx::Action<void(AcquisitionIntent)> {
        [acquisition](AcquisitionIntent intent) mutable {
            acquisition.get()->submit(rstd::move(intent));
        }
    };
    using ArtistRoute = Option<DiscoverArtist::Ptr>;
    auto active_artist = rstd::rc::make_rc<vui::state::Cell<ArtistRoute>>(
        state.cell(None<DiscoverArtist::Ptr>(), [](const ArtistRoute &left, const ArtistRoute &right) {
                 return left && right ? DiscoverArtist::Ptr::ptr_eq(*left, *right) : bool(left) == bool(right);
             })
            .unwrap());
    const auto artist_active = state.computed<bool>(vui::state::Dependencies::manual(active_artist.get()->value()),
                                                    [route = active_artist.get()->value()](vui::state::EvalContext &context) -> Result<bool, vui::state::StateError> {
                                                        auto current = context.read(route);
                                                        if (!current)
                                                            return Err(current.unwrap_err());
                                                        return Ok(current->value().is_some());
                                                    })
                                   .unwrap();
    auto open_artist = cx::Action<void(DiscoverArtist::Ptr)> {
        [artist_feed, artist_details, active_artist](DiscoverArtist::Ptr artist) mutable {
            if (!artist || artist->id.is_empty() || artist->source_id.is_empty())
                return;
            artist_details.get()->dismiss();
            artist_feed.get()->set_artist(artist->source_id.as_str(), artist->id.as_str());
            artist_feed.get()->set_visible(true);
            (void)active_artist.get()->set(Some(rstd::move(artist)));
        }
    };
    auto close_artist = cx::Action<void()> { [artist_feed, artist_details, active_artist]() mutable {
        const auto artist = vui::state::read(active_artist.get()->value());
        if (!artist || !artist->value())
            return;
        artist_details.get()->dismiss();
        artist_feed.get()->set_visible(false);
        artist_feed.get()->set_artist({}, {});
        (void)active_artist.get()->set(None<DiscoverArtist::Ptr>());
    } };
    auto details = state.cell(DetailSnapshot::Ptr::make(), &DetailSnapshot::Ptr::ptr_eq).unwrap();
    const mat::SnackbarHostState window_notices(mat::SnackbarPresentation::ReplaceTransient);
    auto copy_feedback = rstd::rc::make_rc<Option<CopyFeedback>>();
    auto signal_copy = [copy_feedback, wake = *wake](CopyFeedback feedback) mutable {
        *copy_feedback.get() = Some(feedback);
        (void)wake.request();
    };
    const auto on_copy = cx::Action<void(mat::SnackbarResult)> { [signal_copy](mat::SnackbarResult result) mutable {
        if (result == mat::SnackbarResult::ActionPerformed)
            signal_copy(CopyFeedback::Shared);
    } };
    const auto on_discover_copy = cx::Action<void()> { [signal_copy]() mutable {
        signal_copy(CopyFeedback::Discover);
    } };
    const auto show_error_notice = [&window_notices, &on_copy](ref<str> error) {
        (void)window_notices.show(copyable_error_notice(error), Some(cx::Action<void(mat::SnackbarResult)>(on_copy)));
    };
    auto open_link = cx::Action<void(ref<str>)> { [&requests, show_error_notice](ref<str> url) {
        if (is_external_web_url(url) &&
            !requests.window.request_open_uri(requests.next(), { .uri = String::make(url) }))
            show_error_notice("Could not open the web page."_str);
    } };
    auto open_folder = cx::Action<void(String)> { [&requests, show_error_notice](String path) {
        if (!requests.window.request_open_folder(requests.next(), rstd::path::PathBuf::from(path.as_str())))
            show_error_notice("Could not open the folder."_str);
    } };
    Option<mat::SnackbarId> detail_write_notice;
    auto targets = state.cell(TargetSnapshot::Ptr::make(), &TargetSnapshot::Ptr::ptr_eq).unwrap();
    auto target_selection = state.cell(TargetSelection {}).unwrap();
    auto renderer_plugins = state.cell(RendererPluginsSnapshot::Ptr::make(),
                                       &RendererPluginsSnapshot::Ptr::ptr_eq)
                                .unwrap();
    auto applied = state.cell(ApplyView {}).unwrap();
    auto browser_filters =
        state.cell(BrowserFilterSnapshot::Ptr::make(), &BrowserFilterSnapshot::Ptr::ptr_eq)
            .unwrap();
    auto filter_options =
        state.cell(rstd::rc::make_rc<FilterEditorOptions>().to_const(), &FilterOptionsView::ptr_eq)
            .unwrap();
    auto saved_view = read_library_view_options();
    LibraryViewOptions initial_view;
    String view_load_error;
    if (saved_view.is_ok())
        initial_view = rstd::move(saved_view).unwrap();
    else
        view_load_error = rstd::move(saved_view).unwrap_err();
    auto library_view = state.cell(initial_view).unwrap();
    auto library_view_error = state.cell(rstd::move(view_load_error)).unwrap();
    auto saved_badges = read_badge_settings();
    String badge_load_error;
    BadgeSettings initial_badges;
    if (saved_badges.is_ok())
        initial_badges = rstd::move(saved_badges).unwrap();
    else
        badge_load_error = rstd::move(saved_badges).unwrap_err();
    auto badges = state.cell(BadgeSnapshot::make(rstd::move(initial_badges)), &BadgeSnapshot::ptr_eq).unwrap();
    auto badge_error = state.cell(rstd::move(badge_load_error)).unwrap();
    auto refresh_renderers = [renderer_feed, published = renderer_plugins.value()] mutable {
        auto current = vui::state::read(published);
        if (current && (current->value()->phase == RendererPluginsPhase::Failed ||
                        current->value()->phase == RendererPluginsPhase::Unknown))
            renderer_feed.get()->refresh();
    };
    auto submit = cx::Action<void(ApplyIntent)> {
        [apply, latest = targets.value(), registry = renderer_plugins.value(), daemon = &connection](
            ApplyIntent intent) mutable {
            const auto id = intent.wallpaper_id.as_str();
            auto current = vui::state::read(latest);
            if (current.is_err())
                return;
            const auto snapshot = current.unwrap();
            const auto &topology = *snapshot.value();
            if (intent.portal) {
                if (!topology.displays_known || !topology.displays.is_empty()) {
                    apply.get()->reject(id, {}, true);
                    return;
                }
                apply.get()->submit(daemon->ready_session(), id, portal_apply_request(id));
                return;
            }
            auto renderers = vui::state::read(registry);
            if (!renderers || renderers->value()->phase != RendererPluginsPhase::Loaded ||
                !RendererPluginsSnapshot::Ptr::ptr_eq(renderers->value(), intent.renderer_plugins)) {
                apply.get()->reject(id, "Available renderers changed. Check the selection and try again."_Str);
                return;
            }
            const auto type = intent.wallpaper_type.as_str();
            const auto name = intent.renderer_name.as_str();
            if (selected_apply_renderer(*renderers->value(), type, name) != name) {
                apply.get()->reject(id, "The selected renderer is no longer available."_Str);
                return;
            }
            auto request = make_apply_request(id, topology, intent.all, intent.target_keys, name);
            if (request.is_err()) {
                apply.get()->reject(id, rstd::move(request).unwrap_err());
                return;
            }
            apply.get()->submit(daemon->ready_session(), id, rstd::move(request).unwrap());
        }
    };
    const auto no_page_action = mat::ClickAction { [] {} };
    auto composition = cx::Composition::create(session, root).unwrap();
    if (composition
            .set_content(cx::provide({ external_link_local().provides(open_link) },
                                     shell(&caption,
                                           viewport.value(),
                                           daemon.value(),
                                           {
                                               .snapshot = library.value(),
                                               .now_playing = playing.value(),
                                               .search = cx::Action<void(ref<str>)> { [feed](ref<str> query) mutable {
                                                   feed.get()->search(query);
                                               } },
                                               .search_edited = cx::Action<void(ref<str>)> { [feed](ref<str> query) mutable {
                                                   feed.get()->search_edited(query);
                                               } },
                                               .more = cx::Action<void()> { [feed]() mutable {
                                                   feed.get()->more();
                                               } },
                                               .refresh = cx::Action<void()> { [feed]() mutable {
                                                   feed.get()->refresh();
                                               } },
                                               .scan = cx::Action<void()> { [current = daemon.value(), &connection, &scan, &scan_pending] {
                                                   const auto result = vui::state::read(current);
                                                   if (result && !result->value().scanning &&
                                                       scan.submit(connection.ready_session(), connection.generation()))
                                                       (void)scan_pending.set(true);
                                               } },
                                               .scan_pending = scan_pending.value(),
                                               .open = rstd::rc::make_rc<OpenWallpaper>(
                                                           [detail, refresh_renderers](LibrarySnapshot::Row row) mutable {
                                                               refresh_renderers();
                                                               detail.get()->open(rstd::move(row));
                                                           })
                                                           .to_const(),
                                               .detail = {
                                                   .detail = details.value(),
                                                   .targets = targets.value(),
                                                   .target_selection = target_selection.value(),
                                                   .renderer_plugins = renderer_plugins.value(),
                                                   .application = applied.value(),
                                                   .labels = { source_labels.value(), plugin_translations.value() },
                                                   .close = cx::Action<void()> { [detail]() mutable {
                                                       detail.get()->dismiss();
                                                   } },
                                                   .refresh = cx::Action<void()> { [detail]() mutable {
                                                       detail.get()->refresh();
                                                   } },
                                                   .open_plugins = no_page_action,
                                                   .select_all_targets = cx::Action<void()> {
                                                       [&target_selection] {
                                                           (void)target_selection.set(TargetSelection {});
                                                       } },
                                                   .toggle_target = cx::Action<void(ref<str>)> { [&target_selection, latest = targets.value()](ref<str> key) {
                                                       auto topology = vui::state::read(latest);
                                                       auto selection = vui::state::read(target_selection.value());
                                                       if (topology && selection)
                                                           (void)target_selection.set(selection->value().toggled(*topology->value(), key));
                                                   } },
                                                   .apply = rstd::move(submit),
                                                   .mutate = cx::Action<void(WallpaperDetailOperation, ref<str>)> { [detail, &connection](WallpaperDetailOperation operation, ref<str> id) mutable {
                                                       detail.get()->mutate(connection.ready_session(), connection.generation(), operation, id);
                                                   } },
                                                   .open_web = open_link,
                                                   .open_folder = open_folder,
                                                   .edit_layout = cx::Action<void(ref<str>, WallpaperLayoutEdit)> { [detail](ref<str> id, WallpaperLayoutEdit edit) mutable {
                                                       detail.get()->edit_layout(id, edit);
                                                   } },
                                                   .edit_property = cx::Action<void(ref<str>, WallpaperPropertyEdit)> { [detail](ref<str> id, WallpaperPropertyEdit edit) mutable {
                                                       detail.get()->edit_property(id, rstd::move(edit));
                                                   } },
                                                   .pick_texture = PickSceneTexture { [texture_picker, texture_request, latest = details.value(), locale = language.value()](u64 selection, String key) mutable {
                                                       const auto current = vui::state::read(latest);
                                                       const auto language = vui::state::read(locale);
                                                       if (!current || current->value()->selection != selection || !language)
                                                           return;
                                                       const auto words = l10n::detail_properties::messages(language->value().message_locale.as_str());
                                                       if (texture_picker.get()->start({ .title = words.choose_image(),
                                                                                         .filter_label = words.image_files(),
                                                                                         .kind = FilePickerKind::Image }) != u64())
                                                           texture_request.get()->insert(SceneTextureRequest { selection, rstd::move(key) });
                                                   } },
                                                   .can_pick_texture = can_pick_texture.value(),
                                                   .edit_preset = cx::Action<void(ref<str>, WallpaperPresetCommand)> { [detail](ref<str> id, WallpaperPresetCommand edit) mutable {
                                                       detail.get()->edit_preset(id, rstd::move(edit));
                                                   } },
                                                   .preset_notice = cx::Action<void(WallpaperPresetNotice)> { [window_notices, show_error_notice](WallpaperPresetNotice notice) mutable {
                                                       if (notice.message.is_empty())
                                                           return;
                                                       if (notice.error)
                                                           show_error_notice(notice.message.as_str());
                                                       else
                                                           (void)window_notices.show({ .message = rstd::move(notice.message),
                                                                                       .duration = notice.long_duration ? Some(mat::SnackbarDuration::Long) : None<mat::SnackbarDuration>() });
                                                   } },
                                               },
                                               .filters = {
                                                   .state = browser_filters.value(),
                                                   .options = filter_options.value(),
                                                   .apply = cx::Action<void(FilterRules)> { [filters](FilterRules rules) mutable {
                                                       filters.get()->apply(rstd::move(rules));
                                                   } },
                                                   .retry = cx::Action<void()> { [filters]() mutable {
                                                       filters.get()->refresh();
                                                   } },
                                                   .refresh_options = cx::Action<void()> { [options_feed, refresh_renderers, daemon = &connection]() mutable {
                                                       refresh_renderers();
                                                       options_feed.get()->refresh(daemon->ready_session());
                                                   } },
                                                   .toggle_skip = cx::Action<void(QuickFilter, ref<str>)> { [filters](QuickFilter field, ref<str> value) mutable {
                                                       filters.get()->toggle_quick_skip(field, value);
                                                   } },
                                                   .toggle_orientation = cx::Action<void(FilterOrientation)> { [filters](FilterOrientation value) mutable {
                                                       filters.get()->toggle_orientation(value);
                                                   } },
                                                   .set_tags = cx::Action<void(Vec<String>)> { [filters](Vec<String> tags) mutable {
                                                       filters.get()->set_quick_list(QuickFilter::Tags, rstd::move(tags));
                                                   } },
                                                   .set_visibility = cx::Action<void(BrowserVisibility)> { [filters](BrowserVisibility value) mutable {
                                                       filters.get()->set_visibility(value);
                                                   } },
                                               },
                                               .controls = {
                                                   .browser = browser_filters.value(),
                                                   .sort = cx::Action<void(BrowserSort)> { [filters](BrowserSort order) mutable {
                                                       filters.get()->apply_sort(order);
                                                   } },
                                                   .tweak = {
                                                       .view = library_view.value(),
                                                       .view_error = library_view_error.value(),
                                                       .save_view = cx::Action<void(LibraryViewOptions)> { [&library_view, &library_view_error](LibraryViewOptions options) {
                                                           options = normalize_library_view(options);
                                                           if (auto previous = vui::state::read(library_view.value());
                                                               previous && previous->value() == options)
                                                               return;
                                                           auto saved = save_library_view_options(options);
                                                           if (saved.is_err()) {
                                                               (void)library_view_error.set(rstd::move(saved).unwrap_err());
                                                               return;
                                                           }
                                                           (void)library_view.set(options);
                                                           (void)library_view_error.set(String {});
                                                       } },
                                                   },
                                               },
                                               .management = {
                                                   .snapshot = library_management_state.value(),
                                                   .browser = browser_filters.value(),
                                                   .translations = plugin_translations.value(),
                                                   .submit = cx::Action<u64(LibraryManagementIntent)> { [library_management](LibraryManagementIntent intent) mutable {
                                                       return library_management.get()->submit(rstd::move(intent));
                                                   } },
                                                   .toggle_hidden = cx::Action<void(i64)> { [filters](i64 id) mutable {
                                                       filters.get()->toggle_library_hidden(id);
                                                   } },
                                                   .open_folder = open_folder,
                                                   .notify = cx::Action<void(String)> { [window_notices](String message) mutable {
                                                       (void)window_notices.show({ .message = rstd::move(message) });
                                                   } },
                                                   .choose_folder = choose_library_folder.clone(),
                                               },
                                               .refresh_library_sources = cx::Action<void()> { [library_management]() mutable {
                                                   library_management.get()->refresh_sources();
                                               } },
                                               .badges = {
                                                   .settings = badges.value(),
                                                   .error = badge_error.value(),
                                                   .save = cx::Action<bool(BadgeSettings)> { [&badges, &badge_error](BadgeSettings next) {
                                                       auto saved = save_badge_settings(next);
                                                       if (saved.is_err()) {
                                                           (void)badge_error.set(rstd::move(saved).unwrap_err());
                                                           return false;
                                                       }
                                                       (void)badge_error.set(String {});
                                                       return badges.set(BadgeSnapshot::make(rstd::move(next))).is_ok();
                                                   } },
                                               },
                                               .scale = scale.value(),
                                               .images = &thumbnails,
                                               .selection = {
                                                   .state = library_selection_state.value(),
                                                   .pick = cx::Action<void(LibrarySnapshot::Row, LibraryPickGesture)> { [library_selection, detail, playlists, selection = library_selection_state.value()](LibrarySnapshot::Row row, LibraryPickGesture gesture) mutable {
                                                       if (gesture != LibraryPickGesture::Primary) {
                                                           detail.get()->dismiss();
                                                           if (const auto current = vui::state::read(selection);
                                                               current && !current->value()->active())
                                                               playlists.get()->refresh_choices();
                                                       }
                                                       library_selection.get()->press(rstd::move(row), gesture);
                                                   } },
                                                   .cancel = mat::ClickAction { [library_selection, playlists]() mutable {
                                                       if (library_selection.get()->cancel() == LibrarySelectionOwner::Playlist)
                                                           playlists.get()->set_pane(PlaylistPane::List);
                                                   } },
                                               },
                                               .selection_sheet = {
                                                   .show = cx::Action<void(LibrarySelectionPanel)> { [library_selection, playlists](LibrarySelectionPanel panel) mutable {
                                                       if (panel == LibrarySelectionPanel::Add)
                                                           playlists.get()->refresh_choices();
                                                       library_selection.get()->show(panel);
                                                   } },
                                                   .hide = mat::ClickAction { [library_selection]() mutable {
                                                       library_selection.get()->hide();
                                                   } },
                                                   .remove = cx::Action<void(u64)> { [library_selection](u64 serial) mutable {
                                                       library_selection.get()->remove(serial);
                                                   } },
                                                   .apply = mat::ClickAction { [library_selection]() mutable {
                                                       library_selection.get()->apply();
                                                   } },
                                                   .create = cx::Action<void(ref<str>)> { [library_selection](ref<str> name) mutable {
                                                       library_selection.get()->create(name);
                                                   } },
                                                   .add = cx::Action<void(i64)> { [library_selection](i64 id) mutable {
                                                       library_selection.get()->add(id);
                                                   } },
                                               },
                                               .discard_selection = mat::ClickAction { [library_selection]() mutable {
                                                   (void)library_selection.get()->cancel();
                                               } },
                                           },
                                           DiscoverRouteInputs {
                                               .page = discover_inputs(discover, remote.value(), plugin_translations.value(), scale.value(), &thumbnails, discover_details, acquisition, installations.value(), discover_tweak_prefs.value(), open_manage, on_discover_copy, manage_state.value(), invoke_remote_action, select_browser_helper),
                                               .artist_page = discover_inputs(artist_feed, artist_results.value(), plugin_translations.value(), scale.value(), &thumbnails, artist_details, acquisition, installations.value(), discover_tweak_prefs.value(), open_manage, on_discover_copy, manage_state.value(), invoke_remote_action, select_browser_helper),
                                               .tweak_scope = discover_scope.value(),
                                               .artist_tweak_scope = artist_scope.value(),
                                               .tweak_preferences = discover_tweak_prefs.value(),
                                               .translations = plugin_translations.value(),
                                               .set_badge_visibility = set_discover_badge_visibility,
                                               .detail = remote_details.value(),
                                               .artist_detail = artist_item.value(),
                                               .artist = active_artist.get()->value(),
                                               .artist_active = artist_active.value(),
                                               .detail_actions = {
                                                   .close = cx::Action<void()> { [discover_details]() mutable {
                                                       discover_details.get()->dismiss();
                                                   } },
                                                   .open_artist = open_artist,
                                                   .open_link = open_link,
                                               },
                                               .artist_detail_actions = {
                                                   .close = cx::Action<void()> { [artist_details]() mutable {
                                                       artist_details.get()->dismiss();
                                                   } },
                                                   .open_artist = cx::Action<void(DiscoverArtist::Ptr)> { [](DiscoverArtist::Ptr) {} },
                                                   .open_link = open_link,
                                               },
                                               .close_artist = close_artist,
                                               .set_visible = cx::Action<void(bool)> { [discover, discover_details, close_artist](bool visible) mutable {
                                                   if (!visible) {
                                                       close_artist();
                                                       discover_details.get()->dismiss();
                                                   }
                                                   discover.get()->set_visible(visible);
                                               } },
                                               .acquisition = acquisition_state.value(),
                                               .submit_acquisition = submit_acquisition,
                                               .management = manage_state.value(),
                                               .manage_actions = {
                                                   .close = mat::ClickAction { [manage]() mutable {
                                                       manage.get()->close_page();
                                                   } },
                                                   .refresh_helpers = mat::ClickAction { [discover]() mutable {
                                                       discover.get()->refresh_availability(true);
                                                   } },
                                                   .cancel_login = mat::ClickAction { [manage]() mutable {
                                                       manage.get()->cancel_login();
                                                   } },
                                                   .edit = cx::Action<void(ref<str>, ref<str>)> { [manage](ref<str> key, ref<str> value) mutable {
                                                       manage.get()->edit(key, value);
                                                   } },
                                                   .invoke = invoke_remote_action,
                                                   .open_link = open_link,
                                                   .browser_preferences = discover_tweak_prefs.value(),
                                                   .select_browser_helper = select_browser_helper,
                                               },
                                               .refresh_artist_helpers = mat::ClickAction { [artist_feed]() mutable {
                                                   artist_feed.get()->refresh_availability(true);
                                               } },
                                           },
                                           {
                                               .targets = targets.value(),
                                               .commands = display_command_state.value(),
                                               .refresh = mat::ClickAction { [display_commands]() mutable {
                                                   display_commands.get()->refresh();
                                               } },
                                               .rename = cx::Action<void(u64, String, bool)> { [display_commands](u64 id, String name, bool clear) mutable {
                                                   display_commands.get()->rename(id, rstd::move(name), clear);
                                               } },
                                               .pause = cx::Action<void(u64, bool)> { [display_commands](u64 id, bool value) mutable {
                                                   display_commands.get()->pause(id, value);
                                               } },
                                               .open_link = open_link,
                                               .canvas_commands = canvas_command_state.value(),
                                               .canvas_submit = cx::Action<u64(CanvasIntent)> { [canvas_commands](CanvasIntent intent) mutable {
                                                   return canvas_commands.get()->submit(rstd::move(intent));
                                               } },
                                               .edit_display_layout = cx::Action<void(u64, TargetLayoutEdit)> { [target_layout_commands, latest = targets.value()](u64 id, TargetLayoutEdit edit) mutable {
                                                   if (auto topology = vui::state::read(latest))
                                                       if (const auto *display = topology->value()->find_display(id);
                                                           display && display->canvas_id.is_empty())
                                                           target_layout_commands.get()->edit_display(id, edit);
                                               } },
                                               .edit_canvas_layout = cx::Action<void(String, TargetLayoutEdit)> { [target_layout_commands, latest = targets.value()](String id, TargetLayoutEdit edit) mutable {
                                                   if (auto topology = vui::state::read(latest); topology && topology->value()->find_canvas(id.as_str()))
                                                       target_layout_commands.get()->edit_canvas(rstd::move(id), edit);
                                               } },
                                               .layout_commands = target_layout_state.value(),
                                           },
                                           StatusPageInputs {
                                               .state = diagnostics_state.value(),
                                               .daemon = daemon.value(),
                                               .registry = renderer_plugins.value(),
                                               .translations = plugin_translations.value(),
                                               .refresh = mat::ClickAction { [diagnostics]() mutable {
                                                   diagnostics.get()->refresh();
                                               } },
                                               .log_refresh = mat::ClickAction { [diagnostics]() mutable {
                                                   diagnostics.get()->refresh_log();
                                               } },
                                               .open_logs = no_page_action,
                                               .open_plugins = no_page_action,
                                               .open_settings = no_page_action,
                                               .open_about = no_page_action,
                                               .quit_daemon = mat::ClickAction { [backend = &connection] {
                                                   backend->quit();
                                               } },
                                               .toggle = cx::Action<void(StatusGlobalAction, bool)> { [diagnostics](StatusGlobalAction action, bool value) mutable {
                                                   diagnostics.get()->toggle(action, value);
                                               } },
                                               .confirm_kill = cx::Action<void(StatusKillTarget)> { [](StatusKillTarget) {} },
                                               .kill = cx::Action<void(ref<str>)> { [diagnostics](ref<str> id) mutable {
                                                   diagnostics.get()->kill(id);
                                               } },
                                               .copied = cx::Action<void()> { [signal_copy]() mutable {
                                                   signal_copy(CopyFeedback::Shared);
                                               } },
                                               .open_component_settings = cx::Action<void(ref<str>)> { [plugin_settings, registry = renderer_plugins.value()](ref<str> name) mutable {
                                                   if (const auto snapshot = vui::state::read(registry))
                                                       if (auto schema = snapshot->value()->component_settings(name))
                                                           plugin_settings.get()->open(rstd::move(schema).unwrap());
                                               } },
                                               .can_open_component_settings = true,
                                           },
                                           {
                                               .state = playlist_state.value(),
                                               .step = cx::Action<void(int)> { [playlists](int delta) mutable {
                                                   playlists.get()->step(delta);
                                               } },
                                               .set_pane = cx::Action<void(PlaylistPane)> { [playlists](PlaylistPane pane) mutable {
                                                   playlists.get()->set_pane(pane);
                                               } },
                                               .actions = {
                                                   .close = mat::ClickAction { [playlists]() mutable {
                                                       playlists.get()->set_pane(PlaylistPane::Closed);
                                                   } },
                                                   .open_hidden = mat::ClickAction { [playlists]() mutable {
                                                       playlists.get()->set_pane(PlaylistPane::Hidden);
                                                   } },
                                                   .back_to_list = mat::ClickAction { [playlists]() mutable {
                                                       playlists.get()->set_pane(PlaylistPane::List);
                                                   } },
                                                   .choose_all = mat::ClickAction { [playlists]() mutable {
                                                       playlists.get()->choose_all();
                                                   } },
                                                   .choose_target = cx::Action<void(ref<str>)> { [playlists](ref<str> key) mutable {
                                                       playlists.get()->choose_target(key);
                                                   } },
                                                   .toggle = cx::Action<void(i64)> { [playlists](i64 id) mutable {
                                                       playlists.get()->toggle(id);
                                                   } },
                                                   .create = cx::Action<void(ref<str>)> { [playlists](ref<str> title) mutable {
                                                       playlists.get()->create(title, u32(300));
                                                   } },
                                                   .remove = cx::Action<void(i64)> { [playlists](i64 id) mutable {
                                                       playlists.get()->remove(id);
                                                   } },
                                                   .refresh_hidden = mat::ClickAction { [playlists]() mutable {
                                                       playlists.get()->refresh_hidden();
                                                   } },
                                                   .more_hidden = mat::ClickAction { [playlists]() mutable {
                                                       playlists.get()->more_hidden();
                                                   } },
                                                   .unhide = cx::Action<void(ref<str>)> { [playlists](ref<str> id) mutable {
                                                       playlists.get()->unhide(id);
                                                   } },
                                                   .edit = cx::Action<void(i64, bool)> { [playlists, playlist_editor, options_feed, &connection](i64 id, bool smart) mutable {
                                                       if (id <= i64())
                                                           return;
                                                       playlists.get()->set_pane(PlaylistPane::Closed);
                                                       if (smart)
                                                           options_feed.get()->refresh(connection.ready_session());
                                                       playlist_editor.get()->open(id, smart);
                                                   } },
                                                   .edit_wallpapers = cx::Action<void(i64)> { [playlists, library_selection, detail](i64 id) mutable {
                                                       if (id <= i64())
                                                           return;
                                                       detail.get()->dismiss();
                                                       playlists.get()->set_pane(PlaylistPane::Closed);
                                                       library_selection.get()->begin_playlist(id);
                                                   } },
                                                   .create_smart = cx::Action<void(ref<str>)> { [playlists, playlist_editor, options_feed, &connection](ref<str> name) mutable {
                                                       playlists.get()->set_pane(PlaylistPane::Closed);
                                                       options_feed.get()->refresh(connection.ready_session());
                                                       playlist_editor.get()->open_smart(name);
                                                   } },
                                               },
                                               .editor = playlist_edit_state.value(),
                                               .editor_actions = {
                                                   .close = mat::ClickAction { [playlist_editor]() mutable {
                                                       playlist_editor.get()->close_page();
                                                   } },
                                                   .save = cx::Action<void(PlaylistEditDraft)> { [playlist_editor](PlaylistEditDraft draft) mutable {
                                                       playlist_editor.get()->save(rstd::move(draft));
                                                   } },
                                                   .preview = cx::Action<void(PlaylistSmartSelection)> { [playlist_editor](PlaylistSmartSelection selection) mutable {
                                                       playlist_editor.get()->preview(rstd::move(selection));
                                                   } },
                                                   .more = mat::ClickAction { [playlist_editor]() mutable {
                                                       playlist_editor.get()->more();
                                                   } },
                                               },
                                           },
                                           {
                                               .page = {
                                                   .state = plugins_state.value(),
                                                   .translations = plugin_translations.value(),
                                                   .check_updates = mat::ClickAction { [plugins]() mutable {
                                                       plugins.get()->check_updates();
                                                   } },
                                                   .pick_zip = mat::ClickAction { [file_picker, language = language.value()]() mutable {
                                                       auto locale = vui::state::read(language);
                                                       if (!locale)
                                                           return;
                                                       auto words = l10n::plugins::messages(locale->value().message_locale.as_str());
                                                       (void)file_picker.get()->start({ words.choose_package(),
                                                                                        words.package_filter(),
                                                                                        "*.[zZ][iI][pP]"_Str,
                                                                                        words.all_filter() });
                                                   } },
                                                   .confirm_install = mat::ClickAction { [plugins]() mutable {
                                                       plugins.get()->confirm_install();
                                                   } },
                                                   .dismiss_inspect = mat::ClickAction { [plugins]() mutable {
                                                       plugins.get()->dismiss_inspect();
                                                   } },
                                                   .remove = cx::Action<void(ref<str>)> { [plugins](ref<str> id) mutable {
                                                       plugins.get()->remove(id);
                                                   } },
                                                   .install_update = cx::Action<void(ref<str>)> { [plugins](ref<str> id) mutable {
                                                       plugins.get()->install_update(id);
                                                   } },
                                                   .can_pick_zip = true,
                                               },
                                               .picking_file = picking_file.value(),
                                               .refresh = mat::ClickAction { [plugins]() mutable {
                                                   plugins.get()->refresh();
                                               } },
                                               .close = mat::ClickAction { [plugins, file_picker]() mutable {
                                                   file_picker.get()->cancel();
                                                   plugins.get()->dismiss_inspect();
                                               } },
                                               .settings = {
                                                   .state = plugin_settings_state.value(),
                                                   .translations = plugin_translations.value(),
                                                   .status = diagnostics_state.value(),
                                                   .edit = cx::Action<void(ref<str>, String)> { [plugin_settings](ref<str> key, String value) mutable {
                                                       plugin_settings.get()->edit(key, rstd::move(value));
                                                   } },
                                                   .reset = mat::ClickAction { [plugin_settings]() mutable {
                                                       plugin_settings.get()->reset();
                                                   } },
                                                   .apply = mat::ClickAction { [plugin_settings, settings_feed]() mutable {
                                                       plugin_settings.get()->apply(*settings_feed.get());
                                                   } },
                                               },
                                               .close_settings = mat::ClickAction { [plugin_settings]() mutable {
                                                   plugin_settings.get()->discard();
                                               } },
                                           },
                                           appearance.value(),
                                           language.value(),
                                           {
                                               .preferences = preferences.value(),
                                               .error = preferences_error.value(),
                                               .save = rstd::move(save_preferences),
                                               .global = settings_state.value(),
                                               .edit = cx::Action<void(SettingsEdit)> { [settings_feed](SettingsEdit edit) mutable {
                                                   settings_feed.get()->edit(rstd::move(edit));
                                               } },
                                               .manage_snapshots = cx::Action<void(SnapshotAction)> { [settings_feed](SnapshotAction action) mutable {
                                                   settings_feed.get()->manage_snapshots(action);
                                               } },
                                               .refresh = cx::Action<void()> { [settings_feed, &thumbnails]() mutable {
                                                   settings_feed.get()->refresh();
                                                   thumbnails.refresh_network_cache();
                                                   thumbnails.refresh_local_cache();
                                               } },
                                               .flush = cx::Action<void()> { [settings_feed]() mutable {
                                                   settings_feed.get()->flush();
                                               } },
                                               .refresh_playback_streams = cx::Action<void()> { [settings_feed]() mutable {
                                                   settings_feed.get()->refresh_playback_streams();
                                               } },
                                               .set_autostart = cx::Action<void(bool)> { [settings_feed](bool enabled) mutable {
                                                   settings_feed.get()->set_autostart(enabled);
                                               } },
                                               .open_log = cx::Action<void(ref<str>)> { [open_folder, show_error_notice](ref<str> path) {
                                                   if (auto folder = containing_folder_path(path, true))
                                                       open_folder(rstd::move(folder).unwrap());
                                                   else
                                                       show_error_notice("Invalid log directory."_str);
                                               } },
                                               .exclusion_targets = targets.value(),
                                               .image_caches = image_caches.value(),
                                               .set_image_cache = set_image_cache,
                                               .network_cache = {
                                                   .view = network_cache.value(),
                                                   .clear = cx::Action<void()> { [&thumbnails] {
                                                       thumbnails.clear_network_cache();
                                                   } },
                                                   .set_maximum = cx::Action<void(u32)> { [&thumbnails](u32 mib) {
                                                       thumbnails.set_network_cache_maximum(mib);
                                                   } },
                                               },
                                               .local_cache = {
                                                   .view = local_cache.value(),
                                                   .clear = cx::Action<void()> { [&thumbnails] {
                                                       thumbnails.clear_local_cache();
                                                   } },
                                                   .set_maximum = cx::Action<void(u32)> { [&thumbnails](u32 mib) {
                                                       thumbnails.set_local_cache_maximum(mib);
                                                   } },
                                               },
                                               .quit_with_daemon = quit_with_daemon.value(),
                                               .set_quit_with_daemon = cx::Action<void(bool)> { [&quit_with_daemon, &preferences_error](bool enabled) {
                                                   auto saved = save_quit_with_daemon(enabled);
                                                   if (!saved)
                                                       (void)preferences_error.set(rstd::move(saved).unwrap_err());
                                                   else
                                                       (void)quit_with_daemon.set(enabled);
                                               } },
                                               .updates = update_state.value(),
                                               .check_for_updates = mat::ClickAction { [&updates] {
                                                   updates.check();
                                               } },
                                               .set_update_check = cx::Action<void(bool)> { [&updates, &preferences_error](bool enabled) {
                                                   auto saved = updates.set_enabled(enabled);
                                                   if (!saved)
                                                       (void)preferences_error.set(rstd::move(saved).unwrap_err());
                                                   else
                                                       (void)preferences_error.set(String {});
                                               } },
                                               .single_ui_instance = single_ui_instance.value(),
                                               .single_ui_supported = single_ui_supported,
                                               .set_single_ui_instance = set_single_ui_instance,
                                               .diagnostics_panel = diagnostics_panel.value(),
                                               .set_diagnostics_panel = cx::Action<void(bool)> { [&app, &diagnostics_panel, &preferences_error](bool enabled) {
                                                   auto saved = save_diagnostics_panel(enabled);
                                                   if (!saved) {
                                                       (void)preferences_error.set(rstd::move(saved).unwrap_err());
                                                       return;
                                                   }
                                                   app.set_diagnostics_enabled(enabled);
                                                   (void)diagnostics_panel.set(enabled);
                                                   (void)preferences_error.set(String {});
                                               } },
                                           },
                                           window_notices)))
            .is_err())
        return 1;

    bool presented = false;
    bool ready = false;
    bool library_ready = false;
    bool refresh_library = false;
    bool library_loading = false;
    bool filters_loaded = false;
    u64 topology_generation {};
    u64 installed_revision {}, subscription_revision {};
    vui::SurfaceInfo composing_surface;
    auto hooks = host::callback_hooks(
        [&](const host::HostEvents &events) -> Result<empty, vui::UiError> {
            composing_surface = events.surface;
            window_state.observe(app.window());
            if (app.window().configured()) {
                auto activation = ui_instance.take_raise();
                auto startup = initial_activation.take();
                if (startup && (!activation || activation->is_empty()))
                    activation = rstd::move(startup);
                if (activation) {
                    if (const auto minimized = app.window().minimized(); minimized && *minimized)
                        (void)app.window().restore();
                    (void)app.window().request_activation(activation->as_str());
                }
            }
            thumbnails.set_surface_generation(events.surface.generation);
            const bool minimized = events.minimized && *events.minimized;
            const bool suspended = events.suspended && *events.suspended;
            thumbnails.set_animation_active(!minimized && !suspended);
            if (auto feedback = copy_feedback.get()->take())
                (void)window_notices.show(
                    { .message_content =
                          [feedback = *feedback](const cx::LocaleContext &context) {
                              return feedback == CopyFeedback::Discover
                                         ? l10n::discover::messages(context.message_locale.as_str())
                                               .error_copied()
                                         : l10n::library::messages(context.message_locale.as_str())
                                               .error_copied();
                          },
                      .timeout_ns = Some(vui::Serial(2'000'000'000)) });
            for (const auto &event : events.desktop) {
                if (event.is_Files()) {
                    const auto &files = event.as_Files();
                    file_picker.get()->receive(files.request, files.result);
                    folder_picker.get()->receive(files.request, files.result);
                    texture_picker.get()->receive(files.request, files.result);
                    continue;
                }
                if (event.is_Uri()) {
                    const auto &opened = event.as_Uri().result;
                    if (!opened && opened.as_ref().unwrap_err() != host::DesktopPortalError::Cancelled)
                        show_error_notice("Could not open the requested link or folder."_str);
                    continue;
                }
                const auto &result = event.as_Appearance().result;
                const auto next = result ? *result : host::DesktopAppearance {};
                if (desktop == next)
                    continue;
                desktop = next;
                auto current = vui::state::read(preferences.value());
                if (current.is_err() ||
                    appearance.set(resolve_theme(current.unwrap().value(), desktop, theme_colors)).is_err())
                    return Err(vui::UiError::InvalidValue);
            }
            if (connection.take_shutdown_notice()) {
                auto preference = vui::state::read(quit_with_daemon.value());
                if (preference ? preference->value() : default_quit_with_daemon) {
                    app.request_close();
                    return Ok(empty {});
                }
            }
            auto update = connection.drain();
            const bool offline =
                update.status && (update.status->phase == DaemonPhase::Offline ||
                                  update.status->phase == DaemonPhase::Incompatible);
            if (topology_generation != connection.generation() || offline) {
                file_picker.get()->cancel();
                folder_picker.get()->cancel();
                *folder_request.get() = {};
                topology_generation = connection.generation();
                presentation.reset();
                filters_loaded = false;
                feed.get()->activate(nullptr, topology_generation);
                feed.get()->clear_filters();
            }
            now_playing.activate(connection.ready_session(), connection.generation());
            presentation.consume(update.events);
            if (auto topology = presentation.drain()) {
                now_playing.set_targets(topology->clone());
                playlists.get()->set_targets(topology->clone());
                auto selection = vui::state::read(target_selection.value());
                if (selection && target_selection.set(selection->value().reconciled(**topology)).is_err())
                    return Err(vui::UiError::InvalidValue);
                if (targets.set(rstd::move(topology).unwrap()).is_err())
                    return Err(vui::UiError::InvalidValue);
            }
            if (update.status) {
                ready = update.status->phase == DaemonPhase::Ready;
                if (daemon.set(rstd::move(update.status).unwrap()).is_err())
                    return Err(vui::UiError::InvalidValue);
            }
            const auto *active_session = connection.ready_session();
            if (auto error = connection.take_quit_error())
                show_error_notice(error->as_str());
            display_commands.get()->activate(active_session, connection.generation(), connection.ready_bus_owner());
            if (auto snapshot = display_commands.get()->drain())
                if (display_command_state.set(rstd::move(snapshot).unwrap()).is_err())
                    return Err(vui::UiError::InvalidValue);
            canvas_commands.get()->activate(active_session, connection.generation());
            if (auto snapshot = canvas_commands.get()->drain()) {
                if (!(*snapshot)->error.is_empty())
                    show_error_notice((*snapshot)->error.as_str());
                if (canvas_command_state.set(rstd::move(snapshot).unwrap()).is_err())
                    return Err(vui::UiError::InvalidValue);
            }
            target_layout_commands.get()->activate(active_session, connection.generation());
            if (auto snapshot = target_layout_commands.get()->drain()) {
                if (!(*snapshot)->error.is_empty())
                    show_error_notice((*snapshot)->error.as_str());
                if (target_layout_state.set(rstd::move(snapshot).unwrap()).is_err())
                    return Err(vui::UiError::InvalidValue);
            }
            playlists.get()->activate(active_session, connection.generation());
            playlist_editor.get()->activate(active_session, connection.generation());
            library_selection.get()->activate(active_session, connection.generation());
            if (active_session)
                for (const auto &event : update.events) {
                    playlists.get()->event(event);
                    playlist_editor.get()->event(event);
                    if (event.o_payload && event.o_payload->is_system_wallpaper_failed()) {
                        const auto locale = vui::state::read(language.value());
                        if (!locale)
                            return Err(vui::UiError::InvalidValue);
                        const auto words = l10n::settings::messages(locale->value().message_locale.as_str());
                        const auto &failure = *event.o_payload->as_system_wallpaper_failed();
                        show_error_notice(words.pref_system_wallpaper_failed(failure.f_error.as_str()).as_str());
                    }
                }
            if (auto snapshot = playlists.get()->drain())
                if (playlist_state.set(rstd::move(snapshot).unwrap()).is_err())
                    return Err(vui::UiError::InvalidValue);
            for (auto &notice : playlists.get()->take_notices()) {
                using Kind = PlaylistNoticeKind;
                if (notice.kind == Kind::CreateFailed || notice.kind == Kind::DeleteFailed ||
                    notice.kind == Kind::PlaybackFailed || notice.kind == Kind::UnhideFailed) {
                    const auto locale = vui::state::read(language.value());
                    if (!locale)
                        return Err(vui::UiError::InvalidValue);
                    auto error = playlist_notice(rstd::move(notice), locale->value().message_locale.as_str());
                    show_error_notice(error.as_str());
                } else {
                    (void)window_notices.show(
                        { .message_content = [kind =
                                                  notice.kind](const cx::LocaleContext &context) {
                            return playlist_notice({ kind, {} }, context.message_locale.as_str());
                        } });
                }
            }
            if (auto snapshot = playlist_editor.get()->drain())
                if (playlist_edit_state.set(rstd::move(snapshot).unwrap()).is_err())
                    return Err(vui::UiError::InvalidValue);
            for (auto &notice : playlist_editor.get()->take_notices()) {
                if (notice.saved)
                    (void)window_notices.show(
                        { .message_content = [](const cx::LocaleContext &context) {
                            return playlist_edit_notice({ true, {} },
                                                        context.message_locale.as_str());
                        } });
                else {
                    const auto locale = vui::state::read(language.value());
                    if (!locale)
                        return Err(vui::UiError::InvalidValue);
                    auto error = playlist_edit_notice(rstd::move(notice),
                                                      locale->value().message_locale.as_str());
                    show_error_notice(error.as_str());
                }
            }
            diagnostics.get()->activate(active_session, connection.generation());
            diagnostics.get()->consume(update.events);
            if (auto snapshot = diagnostics.get()->drain())
                if (diagnostics_state.set(rstd::move(snapshot).unwrap()).is_err())
                    return Err(vui::UiError::InvalidValue);
            plugins.get()->activate(active_session, connection.generation());
            plugins.get()->consume(update.events);
            if (auto response = file_picker.get()->drain()) {
                if (response->is_err())
                    show_error_notice(response->unwrap_err().as_str());
                else if (auto path = response->unwrap())
                    plugins.get()->inspect(path->as_str());
            }
            if (auto response = folder_picker.get()->drain()) {
                folder_request.get()->ticket = {};
                if (auto receive = folder_request.get()->receive.take()) {
                    if (response->is_err())
                        show_error_notice(response->unwrap_err().as_str());
                    else if (auto path = rstd::move(response).unwrap().unwrap())
                        (*receive)(rstd::move(path).unwrap());
                }
            }
            if (picking_file.set(file_picker.get()->busy()).is_err())
                return Err(vui::UiError::InvalidValue);
            if (auto snapshot = plugins.get()->drain())
                if (plugins_state.set(rstd::move(snapshot).unwrap()).is_err())
                    return Err(vui::UiError::InvalidValue);
            for (auto &notice : plugins.get()->take_notices()) {
                if (!notice.succeeded) {
                    const auto locale = vui::state::read(language.value());
                    if (!locale)
                        return Err(vui::UiError::InvalidValue);
                    auto text = plugin_manage_notice_text(notice, locale->value().message_locale.as_str());
                    if (!text.is_empty())
                        show_error_notice(text.as_str());
                } else if (notice.operation != PluginManageOperation::CheckUpdates) {
                    (void)window_notices.show(
                        { .message_content = [notice = Arc<PluginManageNotice>::make(rstd::move(
                                                  notice))](const cx::LocaleContext &context) {
                            return plugin_manage_notice_text(*notice, context.message_locale.as_str());
                        } });
                }
            }
            plugin_translation_feed.activate(active_session, connection.generation());
            renderer_feed.get()->activate(active_session, connection.generation());
            if (scan_pending.set(scan.drain(active_session, connection.generation())).is_err())
                return Err(vui::UiError::InvalidValue);
            acquisition.get()->activate(active_session, connection.generation());
            manage.get()->activate(active_session, connection.generation());
            library_management.get()->activate(active_session, connection.generation());
            settings_feed.get()->activate(active_session, connection.generation());
            settings_feed.get()->consume(update.events);
            plugin_settings.get()->activate(active_session, connection.generation());
            plugin_settings.get()->consume(update.events);
            for (const auto &event : update.events)
                library_management.get()->event(event);
            discover.get()->activate(active_session, connection.generation());
            artist_feed.get()->activate(active_session, connection.generation());
            discover_details.get()->activate(active_session, connection.generation());
            artist_details.get()->activate(active_session, connection.generation());
            if (active_session)
                for (const auto &event : update.events) {
                    plugin_translation_feed.event(event);
                    renderer_feed.get()->event(event);
                    acquisition.get()->event(event);
                    manage.get()->event(event);
                    discover.get()->event(event);
                    artist_feed.get()->event(event);
                }
            if (auto snapshot = updates.drain())
                if (update_state.set(rstd::move(snapshot).unwrap()).is_err())
                    return Err(vui::UiError::InvalidValue);
            if (auto snapshot = settings_feed.get()->drain())
                if (settings_state.set(rstd::move(snapshot).unwrap()).is_err())
                    return Err(vui::UiError::InvalidValue);
            if (auto action = settings_feed.get()->take_snapshot_done()) {
                (void)window_notices.show({ .message_content = [action = *action](const cx::LocaleContext &context) {
                    const auto words = l10n::settings::messages(context.message_locale.as_str());
                    return action == SnapshotAction::Retake ? words.pref_snapshot_requested() : words.pref_snapshots_cleared();
                } });
            }
            for (const auto &receipt : settings_feed.get()->take_plugin_receipts())
                plugin_settings.get()->accept(receipt);
            if (auto snapshot = plugin_settings.get()->drain())
                if (plugin_settings_state.set(rstd::move(snapshot).unwrap()).is_err())
                    return Err(vui::UiError::InvalidValue);
            if (auto snapshot = library_management.get()->drain())
                if (library_management_state.set(rstd::move(snapshot).unwrap()).is_err())
                    return Err(vui::UiError::InvalidValue);
            if (auto snapshot = manage.get()->drain())
                if (manage_state.set(rstd::move(snapshot).unwrap()).is_err())
                    return Err(vui::UiError::InvalidValue);
            if (auto update = acquisition.get()->drain()) {
                const bool install_changed = (*update)->library_revision != installed_revision;
                if (install_changed || (*update)->subscription_revision != subscription_revision) {
                    installed_revision = (*update)->library_revision;
                    subscription_revision = (*update)->subscription_revision;
                    refresh_library |= install_changed;
                    if (installations.set((*update).clone()).is_err())
                        return Err(vui::UiError::InvalidValue);
                }
                if (acquisition_state.set(rstd::move(update).unwrap()).is_err())
                    return Err(vui::UiError::InvalidValue);
            }
            if (auto translations = plugin_translation_feed.drain())
                if (plugin_translations.set(rstd::move(translations).unwrap()).is_err())
                    return Err(vui::UiError::InvalidValue);
            if (auto pending = acquisition.get()->take_notices(); !pending.is_empty()) {
                const auto translations = vui::state::read(plugin_translations.value());
                const auto locale = vui::state::read(language.value());
                if (!translations || !locale)
                    return Err(vui::UiError::InvalidValue);
                for (auto &notice : pending)
                    if (auto message = acquisition_notice(rstd::move(notice), *translations->value(), locale->value().message_locale.as_str()))
                        (void)window_notices.show(rstd::move(message).unwrap());
            }
            if (auto pending = manage.get()->take_notices(); !pending.is_empty()) {
                const auto translations = vui::state::read(plugin_translations.value());
                const auto locale = vui::state::read(language.value());
                if (!translations || !locale)
                    return Err(vui::UiError::InvalidValue);
                for (auto &notice : pending) {
                    auto message = remote_manage_notice(rstd::move(notice), *translations->value(), locale->value().message_locale.as_str());
                    if (!message.is_empty())
                        (void)window_notices.show({ .message = rstd::move(message) });
                }
            }
            if (auto view = discover.get()->drain()) {
                if (!activate_discover_tweak_scope(state, discover_scope, artist_scope, (*view)->source_id.as_str()))
                    return Err(vui::UiError::InvalidValue);
                if (source_labels.set((*view)->value_labels.clone()).is_err())
                    return Err(vui::UiError::InvalidValue);
                if (remote.set(rstd::move(view).unwrap()).is_err())
                    return Err(vui::UiError::InvalidValue);
            }
            if (auto view = artist_feed.get()->drain()) {
                if (!activate_discover_tweak_scope(state, artist_scope, discover_scope, (*view)->source_id.as_str()))
                    return Err(vui::UiError::InvalidValue);
                if (artist_results.set(rstd::move(view).unwrap()).is_err())
                    return Err(vui::UiError::InvalidValue);
            }
            if (auto notice = discover.get()->take_search_error_notice())
                show_error_notice(notice->as_str());
            if (auto notice = artist_feed.get()->take_search_error_notice())
                show_error_notice(notice->as_str());
            if (auto view = discover_details.get()->drain())
                if (remote_details.set(rstd::move(view).unwrap()).is_err())
                    return Err(vui::UiError::InvalidValue);
            if (auto view = artist_details.get()->drain())
                if (artist_item.set(rstd::move(view).unwrap()).is_err())
                    return Err(vui::UiError::InvalidValue);
            filters.get()->activate(active_session, connection.generation());
            filters.get()->consume(update.events);
            if (auto snapshot = filters.get()->drain()) {
                filters_loaded = (*snapshot)->loaded;
                if (filters_loaded)
                    feed.get()->set_filters((*snapshot).clone());
                if (browser_filters.set(rstd::move(snapshot).unwrap()).is_err())
                    return Err(vui::UiError::InvalidValue);
            }
            options_feed.get()->activate(connection.generation(), offline);
            options_feed.get()->consume(update.events);
            if (const auto edit = vui::state::read(playlist_edit_state.value());
                edit && edit->value()->opened && edit->value()->content && (*edit->value()->content)->smart) {
                for (const auto &event : update.events) {
                    if (!event.o_payload || !event.o_payload->is_wallpaper_sync_finished())
                        continue;
                    options_feed.get()->refresh(active_session);
                    break;
                }
            }
            if (auto snapshot = renderer_feed.get()->drain()) {
                options_feed.get()->use_renderer_plugins(snapshot->clone());
                if (renderer_plugins.set(rstd::move(snapshot).unwrap()).is_err())
                    return Err(vui::UiError::InvalidValue);
            }
            if (auto snapshot = options_feed.get()->drain())
                if (filter_options.set(rstd::move(snapshot).unwrap()).is_err())
                    return Err(vui::UiError::InvalidValue);
            feed.get()->activate(filters_loaded ? active_session : nullptr,
                                 connection.generation());
            detail.get()->activate(connection.ready_session(), connection.generation());
            using Operation = WallpaperDetailOperation;
            using Status = WallpaperDetailStatus;
            constexpr Operation detail_operations[] { Operation::Remove, Operation::Unsubscribe };
            for (auto operation : detail_operations) {
                auto write = detail.get()->drain_mutation(operation);
                if (!write)
                    continue;
                const bool remove = operation == Operation::Remove;
                mat::SnackbarRequest request;
                switch (write->status) {
                case Status::Succeeded:
                    refresh_library |= remove;
                    request.message_content = [remove](const cx::LocaleContext &context) {
                        const auto words = l10n::library::messages(context.message_locale.as_str());
                        return remove ? words.detail_removed() : words.detail_unsubscribed();
                    };
                    break;
                case Status::Failed:
                    request.message = rstd::move(write->reason);
                    if (request.message.is_empty())
                        request.message_content = [remove](const cx::LocaleContext &context) {
                            const auto words = l10n::library::messages(context.message_locale.as_str());
                            return remove ? words.detail_remove_failed() : words.detail_unsubscribe_failed();
                        };
                    break;
                case Status::Unconfirmed:
                    refresh_library |= remove;
                    request.message_content = [remove](const cx::LocaleContext &context) {
                        const auto words = l10n::library::messages(context.message_locale.as_str());
                        return remove ? words.detail_remove_unconfirmed() : words.detail_unsubscribe_unconfirmed();
                    };
                    break;
                }
                request.with_dismiss_action = write->status != Status::Succeeded;
                if (request.with_dismiss_action)
                    request.duration = Some(mat::SnackbarDuration::Long);
                if (auto previous = window_notices.current(); detail_write_notice && previous &&
                                                              *previous == *detail_write_notice)
                    (void)window_notices.dismiss(*previous);
                detail_write_notice = Some(window_notices.show(rstd::move(request)));
            }
            if (auto view = detail.get()->drain())
                if (details.set(rstd::move(view).unwrap()).is_err())
                    return Err(vui::UiError::InvalidValue);
            if (*texture_request) {
                const auto current = vui::state::read(details.value());
                if (!current)
                    return Err(vui::UiError::InvalidValue);
                const auto &view = current->value();
                if (!view->row || view->selection != (*texture_request)->selection) {
                    texture_picker.get()->cancel();
                    (void)texture_request.get()->take();
                } else if (auto response = texture_picker.get()->drain()) {
                    auto request = texture_request.get()->take().unwrap();
                    if (response->is_err())
                        show_error_notice(response->unwrap_err().as_str());
                    else if (auto uri = rstd::move(response).unwrap().unwrap())
                        detail.get()->edit_property((*view->row)->id.as_str(), { rstd::move(request.key), rstd::move(uri) });
                }
            }
            if (can_pick_texture.set(!texture_picker.get()->busy()).is_err())
                return Err(vui::UiError::InvalidValue);
            if (detail.get()->take_layout_failed())
                (void)window_notices.show({ .message_content =
                                                [](const cx::LocaleContext &context) {
                                                    return l10n::library::messages(
                                                               context.message_locale.as_str())
                                                        .wallpaper_layout_update_failed();
                                                },
                                            .duration = Some(mat::SnackbarDuration::Long),
                                            .with_dismiss_action = true });
            if (auto failure = detail.get()->take_property_failure()) {
                if (!failure->is_empty())
                    show_error_notice(failure->as_str());
                else
                    (void)window_notices.show({ .message_content =
                                                    [](const cx::LocaleContext &context) {
                                                        return l10n::detail_properties::messages(
                                                                   context.message_locale.as_str())
                                                            .property_update_failed();
                                                    },
                                                .duration = Some(mat::SnackbarDuration::Long),
                                                .with_dismiss_action = true });
            }
            if (auto view = apply.get()->drain()) {
                mat::SnackbarRequest notice;
                if (view->phase == ApplyPhase::Failed) {
                    if (view->portal) {
                        notice.message_content = [](const cx::LocaleContext &context) {
                            return l10n::library::messages(context.message_locale.as_str())
                                .apply_portal_failed();
                        };
                    } else {
                        show_error_notice(view->error.as_str());
                    }
                } else if (view->phase == ApplyPhase::Unknown) {
                    notice.message_content = [](const cx::LocaleContext &context) {
                        return l10n::library::messages(context.message_locale.as_str())
                            .apply_unconfirmed();
                    };
                    notice.duration = Some(mat::SnackbarDuration::Long);
                    notice.with_dismiss_action = true;
                } else if (view->phase == ApplyPhase::Applied || view->phase == ApplyPhase::Deferred) {
                    if (view->portal) {
                        notice.message_content = [](const cx::LocaleContext &context) {
                            return l10n::library::messages(context.message_locale.as_str())
                                .apply_portal_sent();
                        };
                    } else {
                        auto current = vui::state::read(targets.value());
                        const auto topology = current ? current->value().clone() : TargetSnapshot::Ptr::make();
                        for (const auto &playlist : view->stopped_playlists)
                            (void)window_notices.show(stopped_playlist_notice(playlist, topology));
                        detail.get()->refresh(view->wallpaper_id.as_str());
                    }
                }
                if (notice.message_content || !notice.message.is_empty())
                    (void)window_notices.show(rstd::move(notice));
                if (applied.set(rstd::move(view).unwrap()).is_err())
                    return Err(vui::UiError::InvalidValue);
            }
            if (!ready)
                refresh_library = false;
            for (const auto &event : update.events) {
                if (!ready || !event.o_payload)
                    continue;
                const auto &payload = *event.o_payload;
                if (payload.is_wallpaper_sync_finished() || payload.is_wallpaper_hidden_changed() ||
                    payload.is_library_removed())
                    refresh_library = true;
            }
            if (auto snapshot = feed.get()->drain()) {
                auto view = rstd::move(snapshot).unwrap();
                library_ready = options.library_count && view->loaded && !view->loading &&
                                view->total == *options.library_count &&
                                view->rows.len() == usize(options.library_count->to_primitive());
                library_loading = view->loading;
                library_selection.get()->set_library(view.clone());
                now_playing.set_library(view.clone());
                if (library.set(rstd::move(view)).is_err())
                    return Err(vui::UiError::InvalidValue);
            }
            if (auto snapshot = now_playing.drain())
                if (playing.set(rstd::move(snapshot).unwrap()).is_err())
                    return Err(vui::UiError::InvalidValue);
            if (auto snapshot = library_selection.get()->drain())
                if (library_selection_state.set(rstd::move(snapshot).unwrap()).is_err())
                    return Err(vui::UiError::InvalidValue);
            for (auto &notice : library_selection.get()->take_notices()) {
                using Kind = LibrarySelectionNoticeKind;
                if (notice.kind == Kind::PlaylistApplied || notice.kind == Kind::PlaylistLoadFailed)
                    playlists.get()->set_pane(PlaylistPane::List);
                if (notice.kind == Kind::Hidden || notice.kind == Kind::Unhidden ||
                    notice.kind == Kind::Removed || notice.kind == Kind::PartlyRemoved)
                    refresh_library = true;
                if (!notice.error.is_empty())
                    show_error_notice(notice.error.as_str());
                else
                    (void)window_notices.show(
                        { .message_content = [kind = notice.kind, count = notice.count, failed = notice.failed](
                                                 const cx::LocaleContext &context) {
                            return library_selection_notice({ kind, count, {}, failed },
                                                            context.message_locale.as_str());
                        } });
            }
            if (ready && filters_loaded && !library_loading &&
                rstd::exchange(refresh_library, false))
                feed.get()->refresh();
            thumbnails.drain();
            using Messages = l10n::settings::Messages;
            if (!publish_cache_update(network_cache, thumbnails.drain_network_cache(), window_notices, &Messages::pref_network_image_cache_cleared, &Messages::pref_network_image_cache_operation_failed) ||
                !publish_cache_update(local_cache, thumbnails.drain_local_cache(), window_notices, &Messages::pref_local_thumbnail_cache_cleared, &Messages::pref_local_thumbnail_cache_operation_failed))
                return Err(vui::UiError::InvalidValue);
            auto size = events.surface.logical_size;
            if (size.width <= 0 || size.height <= 0)
                return Ok(empty {});
            if (viewport.set(caption.update(size, 0)).is_err())
                return Err(vui::UiError::InvalidValue);
            if (scale.set(events.surface.scale).is_err())
                return Err(vui::UiError::InvalidValue);
            return document.set_layout(
                root,
                vui::LayoutStyleBuilder {}.width(size.width).height(size.height).build());
        },
        [&](const vui::AdvanceResult &) -> Result<empty, vui::UiError> {
            auto status = composition.last_result();
            if (status && status->is_err()) {
                auto error = status->unwrap_err();
                const auto file = rstd::ffi::CStr::from_ptr(error.source.file_name()).to_str().unwrap_or("?"_str);
                const auto function = rstd::ffi::CStr::from_ptr(error.source.function_name()).to_str().unwrap_or("?"_str);
                const auto size = composing_surface.logical_size;
                const auto pixels = composing_surface.pixel_size.unwrap_or(vui::PixelSize {});
                rstd::io::eprintln("Waywallen view failed: stage={} ui={} operation={} path={} source={}:{}:{} "
                                   "function={} logical={}x{} pixels={}x{} scale={} surface_generation={}",
                                   unsigned(error.stage),
                                   error.ui ? int(*error.ui) : -1,
                                   error.operation.as_str(),
                                   error.path.as_str(),
                                   file,
                                   error.source.line(),
                                   error.source.column(),
                                   function,
                                   size.width,
                                   size.height,
                                   pixels.width,
                                   pixels.height,
                                   composing_surface.scale,
                                   composing_surface.generation);
                return Err(error.ui.unwrap_or(vui::UiError::InvalidValue));
            }
            (void)caption.publish(composing_surface.generation);
            return Ok(empty {});
        },
        [&](const host::FrameEvent &event) -> Result<empty, vui::UiError> {
            if (event.type == host::FrameEventType::GpuComplete && event.frame &&
                !event.resident_images.is_empty())
                thumbnails.observe_residency(*event.frame, event.resident_images.as_slice());
            if ((options.library_count
                     ? library_ready
                     : options.smoke && (!options.require_connection || ready)) &&
                event.completed_view()) {
                presented = true;
                app.request_close();
            }
            return Ok(empty {});
        },
        [] {
            return true;
        });
    auto run = app.run(hooks);
    runtime->block_on(updates.close());
    runtime->block_on(thumbnails.close());
    runtime->block_on(ui_instance.close());
    if (run && !options.smoke && !options.library_count)
        window_state.save(app.window());
    plugin_translation_feed.close();
    display_commands.get()->close();
    canvas_commands.get()->close();
    target_layout_commands.get()->close();
    now_playing.close();
    playlists.get()->close();
    playlist_editor.get()->close();
    library_selection.get()->close();
    file_picker.get()->cancel();
    folder_picker.get()->cancel();
    texture_picker.get()->cancel();
    *folder_request.get() = {};
    acquisition.get()->close();
    runtime->block_on(manage.get()->close());
    discover.get()->close();
    artist_feed.get()->close();
    runtime->block_on(discover_details.get()->close());
    runtime->block_on(artist_details.get()->close());
    runtime->block_on(feed.get()->close());
    runtime->block_on(scan.close());
    runtime->block_on(filters.get()->close());
    runtime->block_on(library_management.get()->close());
    runtime->block_on(plugin_settings.get()->close());
    runtime->block_on(settings_feed.get()->close());
    runtime->block_on(options_feed.get()->close());
    runtime->block_on(renderer_feed.get()->close());
    runtime->block_on(diagnostics.get()->close());
    runtime->block_on(plugins.get()->close());
    runtime->block_on(detail.get()->close());
    runtime->block_on(apply.get()->close());
    runtime->block_on(connection.close());
    if (run.is_err()) {
        const auto error = run.unwrap_err();
        rstd::io::eprintln("Waywallen window stopped: stage={}", unsigned(error.stage));
        if (error.session) {
            rstd::io::eprintln("Waywallen session error: stage={} ui={}",
                               unsigned(error.session->stage),
                               error.session->ui ? int(*error.session->ui) : -1);
        }
        return 1;
    }
    if (options.library_count && presented) {
        rstd::io::println("Waywallen Vui presented {} indexed wallpapers", *options.library_count);
    } else if (options.smoke && presented) {
        if (options.require_connection)
            rstd::io::println("Waywallen Vui presented a frame with a ready daemon connection");
        else
            rstd::io::println("Waywallen Vui presented its first frame");
    }
    return (options.smoke || options.library_count) && !presented ? 1 : 0;
}
} // namespace waywallen::vui_ui
