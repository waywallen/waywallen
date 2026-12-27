export module waywallen.vui_ui:presentation.error_text;
import :l10n.errors;
import rstd;
import vui;
import vui.compose;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace waywallen::vui_ui {
namespace {
using Messages = l10n::errors::Messages;
using Text = String (Messages::*)() const;
using Template = String (Messages::*)(ref<str>) const;

// Messages the UI builds before a locale is known. Their English catalog
// text is the message ID, the same way plugin messages are keyed by msgid.
constexpr Text texts[] {
    &Messages::target_unavailable,
    &Messages::renderers_changed,
    &Messages::badge_file_not_utf8,
    &Messages::badge_file_too_large,
    &Messages::badge_file_not_regular,
    &Messages::filter_invalid,
    &Messages::image_unsupported,
    &Messages::control_reply_alloc_failed,
    &Messages::diagnostics_failed,
    &Messages::control_frame_decode_failed,
    &Messages::control_request_encode_failed,
    &Messages::discover_source_id_encode_failed,
    &Messages::remote_details_failed,
    &Messages::wallpaper_settings_load_failed,
    &Messages::details_failed,
    &Messages::wallpapers_load_failed,
    &Messages::config_dir_missing,
    &Messages::websocket_open_failed,
    &Messages::image_open_failed,
    &Messages::view_options_read_failed,
    &Messages::settings_read_failed,
    &Messages::appearance_read_failed,
    &Messages::file_chooser_start_failed,
    &Messages::settings_verify_failed,
    &Messages::settings_verify_failed_refresh,
    &Messages::saved_filters_apply_failed,
    &Messages::control_closed,
    &Messages::daemon_disconnected,
    &Messages::discover_file_not_utf8,
    &Messages::discover_file_too_large,
    &Messages::discover_file_not_regular,
    &Messages::display_refresh_needs_bus,
    &Messages::control_request_empty,
    &Messages::control_frame_not_binary,
    &Messages::filters_changed_elsewhere,
    &Messages::image_cache_file_not_utf8,
    &Messages::image_cache_file_not_regular,
    &Messages::daemon_port_invalid,
    &Messages::websocket_address_invalid,
    &Messages::image_cache_invalid,
    &Messages::accent_color_invalid,
    &Messages::accent_invalid,
    &Messages::language_invalid,
    &Messages::theme_invalid,
    &Messages::view_options_file_not_utf8,
    &Messages::view_options_file_not_regular,
    &Messages::remote_details_timed_out,
    &Messages::details_timed_out,
    &Messages::no_targets_connected,
    &Messages::session_bus_address_missing,
    &Messages::not_connected,
    &Messages::no_wallpaper_selected,
    &Messages::quick_filters_changed_elsewhere,
    &Messages::control_timed_out,
    &Messages::control_timeout_invalid,
    &Messages::select_connected_display,
    &Messages::select_target,
    &Messages::targets_share_display,
    &Messages::settings_changed_during_save,
    &Messages::apply_request_no_wallpaper,
    &Messages::canvas_change_unconfirmed,
    &Messages::canvas_selection_unconfirmed,
    &Messages::display_unconfirmed,
    &Messages::target_layout_unconfirmed,
    &Messages::wallpaper_unconfirmed,
    &Messages::settings_not_returned,
    &Messages::display_command_rejected,
    &Messages::target_layout_rejected,
    &Messages::session_bus_unsupported,
    &Messages::file_chooser_failed,
    &Messages::file_chooser_no_local_file,
    &Messages::file_chooser_no_local_folder,
    &Messages::saved_settings_changed,
    &Messages::renderer_unavailable,
    &Messages::sort_order_changed_elsewhere,
    &Messages::continuation_token_invalid,
    &Messages::session_bus_owner_required,
    &Messages::daemon_ready_timed_out,
    &Messages::control_queue_full,
    &Messages::control_reply_unexpected,
    &Messages::renderer_plugin_reply_unexpected,
    &Messages::source_list_reply_unexpected,
    &Messages::details_reply_unexpected,
    &Messages::badge_file_unknown_version,
    &Messages::discover_file_unknown_format,
    &Messages::image_cache_file_unknown_format,
    &Messages::view_options_file_unknown_format,
    &Messages::view_option_unknown,
    &Messages::appearance_file_unknown_format,
    &Messages::appearance_option_unknown,
    &Messages::filter_group_logic_unsupported,
    &Messages::visibility_changed_elsewhere,
    &Messages::wait_for_reconnect,
    &Messages::wallpaper_settings_unconfirmed,
    &Messages::global_settings_not_returned,
    &Messages::wallpaper_settings_save_error,
    &Messages::web_page_open_failed,
    &Messages::folder_open_failed,
    &Messages::log_dir_invalid,
    &Messages::link_open_failed,
    &Messages::discover_results_failed,
    &Messages::bus_owner_not_unique,
    &Messages::daemon_ws_port_missing,
    &Messages::daemon_ws_port_not_ready,
    &Messages::daemon_version_missing,
    &Messages::daemon_control_v1_missing,
    &Messages::ws_port_zero,
    &Messages::discovery_timeout_invalid,
    &Messages::session_bus_address_missing_ws_port,
    &Messages::daemon_discovery_timed_out,
    &Messages::platform_requires_ws_port,
    &Messages::bus_daemon_not_running,
    &Messages::bus_no_reply,
    &Messages::bus_connection_closed,
};

// The same for messages with one argument, such as an OS error. An argument
// that is itself one of these messages is translated too.
constexpr Template templates[] {
    &Messages::view_options_read_error,
    &Messages::view_options_open_error,
    &Messages::view_options_save_error,
    &Messages::config_dir_create_error,
    &Messages::badge_read_error,
    &Messages::badge_open_error,
    &Messages::badge_save_error,
    &Messages::image_cache_read_error,
    &Messages::image_cache_open_error,
    &Messages::image_cache_save_error,
    &Messages::discover_read_error,
    &Messages::discover_open_error,
    &Messages::discover_save_error,
    &Messages::websocket_upgrade_rejected,
    &Messages::filter_rule_unsupported,
    &Messages::daemon_reply_invalid,
    &Messages::daemon_resolve_failed,
    &Messages::session_bus_connect_failed,
    &Messages::displays_refresh_failed,
    &Messages::daemon_stop_failed,
    &Messages::daemon_property_invalid,
};

constexpr auto hole = "\x1f"_str;
} // namespace

// Translates an error the UI produced in English (see l10n/errors_en.arb).
// Any other text, such as a message from the daemon or a plugin, is returned
// unchanged, so English output stays byte for byte the same.
export auto error_text(ref<str> message, ref<str> locale) -> String {
    if (message.is_empty())
        return String {};
    const auto english = Messages("en"_str);
    for (const auto text : texts) {
        if ((english.*text)().as_str() == message)
            return (Messages(locale).*text)();
    }
    for (const auto pattern : templates) {
        const auto source = (english.*pattern)(hole);
        const auto parts = source.as_str().split_once(hole);
        if (!parts)
            continue;
        const auto rest = message.strip_prefix(parts->get<0>());
        if (!rest)
            continue;
        const auto argument = rest->strip_suffix(parts->get<1>());
        if (argument && !argument->is_empty())
            return (Messages(locale).*pattern)(error_text(*argument, locale).as_str());
    }
    return String::make(message);
}

export [[vui::compose]] inline auto error_text(ref<str> message) -> String {
    return error_text(message, vui::compose::current_locale().message_locale.as_str());
}
} // namespace waywallen::vui_ui
