export module waywallen.vui_ui:discover.feed;
import :backend.plugin_translation;
import :backend.transport;
import :discover.model;
import :discover.tweak_state;
import :discover.value_labels;
import :images.thumbnail_request;
import rstd;
import vui;
import waywallen.control;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::async::AbortOnDropHandle;
using rstd::async::coro;
using rstd::async::JoinHandle;
using rstd::async::RuntimeHandle;
using rstd::collections::HashMap;
using rstd::collections::HashSet;
using rstd::sync::Arc;
using rstd::sync::Mutex;
using rstd::time::Duration;

namespace waywallen::vui_ui
{
namespace
{
auto fallback_text(String preferred, ref<str> fallback) -> String {
    return preferred.is_empty() ? String::make(fallback) : rstd::move(preferred);
}

bool has_value(const Vec<String>& values, ref<str> value) {
    for (const auto& candidate : values.as_slice())
        if (candidate.as_str() == value) return true;
    return false;
}

auto source_text(const Option<Box<control::M_PluginMessage>>& text, String plain,
                 ref<str> fallback = ""_str) -> PluginText {
    if (text && ! (*text)->f_plugin_id.is_empty() && ! (*text)->f_msgid.is_empty())
        return read_plugin_text(text, plain.as_str());
    return { .literal = fallback_text(rstd::move(plain), fallback) };
}

auto filter_kind(i32 value) -> Option<DiscoverFilterKind> {
    using Kind       = control::E_RemoteFilterType;
    const auto known = control::known_E_RemoteFilterType(value);
    if (! known) return None();
    switch (*known) {
    case Kind::v_REMOTE_FILTER_TYPE_SELECT: return Some(DiscoverFilterKind::Select);
    case Kind::v_REMOTE_FILTER_TYPE_MULTI_SELECT: return Some(DiscoverFilterKind::MultiSelect);
    case Kind::v_REMOTE_FILTER_TYPE_TOGGLE: return Some(DiscoverFilterKind::Toggle);
    case Kind::v_REMOTE_FILTER_TYPE_UNSPECIFIED: return None();
    }
    return None();
}

auto remote_action_kind(i32 wire) -> RemoteActionKind {
    using Kind = control::E_PluginActionKind;
    if (auto kind = control::known_E_PluginActionKind(wire)) {
        switch (*kind) {
        case Kind::v_PLUGIN_ACTION_KIND_INVOKE: return RemoteActionKind::Invoke;
        case Kind::v_PLUGIN_ACTION_KIND_FORM: return RemoteActionKind::Form;
        case Kind::v_PLUGIN_ACTION_KIND_BROWSER_LOGIN: return RemoteActionKind::Browser;
        case Kind::v_PLUGIN_ACTION_KIND_QR_LOGIN: return RemoteActionKind::Qr;
        case Kind::v_PLUGIN_ACTION_KIND_UNSPECIFIED: break;
        }
    }
    return RemoteActionKind::Unavailable;
}

auto remote_setting_kind(i32 wire) -> RemoteSettingKind {
    using Kind = control::E_SettingValueType;
    if (auto kind = control::known_E_SettingValueType(wire)) {
        switch (*kind) {
        case Kind::v_SETTING_VALUE_TYPE_BOOL: return RemoteSettingKind::Bool;
        case Kind::v_SETTING_VALUE_TYPE_U32: return RemoteSettingKind::U32;
        case Kind::v_SETTING_VALUE_TYPE_I32: return RemoteSettingKind::I32;
        case Kind::v_SETTING_VALUE_TYPE_F32: return RemoteSettingKind::F32;
        case Kind::v_SETTING_VALUE_TYPE_STRING:
        case Kind::v_SETTING_VALUE_TYPE_UNSPECIFIED: break;
        }
    }
    return RemoteSettingKind::String;
}

void project_management(DiscoverSource& source, control::M_RemoteSourceInfo& wire) {
    source.avatar_url = rstd::move(wire.f_avatar_url);
    for (auto& status : wire.f_status) {
        if (status->f_id.is_empty()) continue;
        auto group = source_text(status->f_group_label, status->f_group.clone());
        source.statuses.push({rstd::move(status->f_id), rstd::move(status->f_group),
                             source_text(status->f_label_text, rstd::move(status->f_label)),
                             source_text(status->f_value_text, rstd::move(status->f_value)),
                             rstd::move(group)});
    }
    for (auto& schema : wire.f_settings) {
        if (schema->f_key.is_empty()) continue;
        auto label = source_text(schema->f_label, rstd::move(schema->f_label_key), schema->f_key.as_str());
        auto group = source_text(schema->f_group_label, schema->f_group.clone());
        RemoteSetting setting{.key = rstd::move(schema->f_key), .group = rstd::move(schema->f_group),
            .default_value = rstd::move(schema->f_default_value), .min = rstd::move(schema->f_min),
            .max = rstd::move(schema->f_max), .step = rstd::move(schema->f_step),
            .label = rstd::move(label),
            .description = source_text(schema->f_description, rstd::move(schema->f_description_key)),
            .group_label = rstd::move(group), .order = schema->f_order, .kind = remote_setting_kind(schema->f_type)};
        for (auto& choice : schema->f_choices) {
            auto caption = PluginText{.literal = choice.clone()};
            setting.choices.push({rstd::move(choice), rstd::move(caption)});
        }
        source.settings.push(rstd::move(setting));
    }
    rstd::slice_::sort_by(source.settings.as_mut_slice().as_mut_ref(), [](const auto& a, const auto& b) {
        const auto group = a.group <=> b.group;
        return group == strong_ordering::equal ? a.order <=> b.order : group;
    });
    for (auto& action : wire.f_actions) {
        if (action->f_id.is_empty()) continue;
        const auto kind = remote_action_kind(action->f_kind);
        if (!source.needs_login && action->f_visible && action->f_required_for_browsing &&
            (kind == RemoteActionKind::Qr || kind == RemoteActionKind::Form || kind == RemoteActionKind::Browser)) {
            source.needs_login = true;
            source.browse_reason = fallback_text(action->f_browse_description.clone(), action->f_description.as_str());
        }
        auto group = source_text(action->f_group_label, action->f_group.clone());
        RemoteAction item{.id = rstd::move(action->f_id), .group = rstd::move(action->f_group),
            .label = source_text(action->f_label_text, rstd::move(action->f_label)),
            .description = source_text(action->f_description_text, rstd::move(action->f_description)),
            .group_label = rstd::move(group),
            .browse_label = source_text(action->f_browse_button_label_text, rstd::move(action->f_browse_button_label)),
            .browse_description = source_text(action->f_browse_description_text, rstd::move(action->f_browse_description)),
            .kind = kind, .enabled = action->f_enabled, .visible = action->f_visible,
            .required_for_browsing = action->f_required_for_browsing};
        for (auto& field : action->f_fields) {
            if (field->f_key.is_empty()) continue;
            item.fields.push({rstd::move(field->f_key),
                source_text(field->f_label_text, rstd::move(field->f_label)),
                source_text(field->f_description_text, rstd::move(field->f_description)),
                source_text(field->f_placeholder_text, rstd::move(field->f_placeholder)),
                field->f_required, field->f_secret});
        }
        source.actions.push(rstd::move(item));
    }
}

auto source_row(control::M_RemoteSourceInfo& wire, bool artist_scoped, SourceValueLabels* labels)
    -> DiscoverSnapshot::Source {
    using Pagination     = control::E_RemotePagination;
    auto           label = fallback_text(rstd::move(wire.f_display_name), wire.f_name.as_str());
    auto           label_text = read_plugin_text(wire.f_display_name_text, label.as_str());
    auto           hint_text  = source_text(wire.f_remote_hint_text, wire.f_remote_hint.clone());
    auto*          artist     = artist_scoped ? rstd::addressof(**wire.f_artist_options) : nullptr;
    DiscoverSource source {
        .id              = rstd::move(wire.f_id),
        .label           = rstd::move(label),
        .label_text      = rstd::move(label_text),
        .hint            = rstd::move(wire.f_remote_hint),
        .hint_text       = rstd::move(hint_text),
        .supports_search = artist ? artist->f_search_text : wire.f_supports_search,
        .cursor =
            wire.f_pagination == i32(static_cast<int>(Pagination::v_REMOTE_PAGINATION_CURSOR)),
    };
    if (source.label.is_empty()) source.label = source.id.clone();
    using Capability = control::E_RemoteCapability;
    if (auto capability = control::known_E_RemoteCapability(wire.f_remote_capability)) {
        switch (*capability) {
        case Capability::v_REMOTE_CAPABILITY_DOWNLOAD:
            source.acquisition = AcquisitionCapability::Download;
            break;
        case Capability::v_REMOTE_CAPABILITY_SUBSCRIPTION:
            source.acquisition = AcquisitionCapability::Subscription;
            break;
        case Capability::v_REMOTE_CAPABILITY_UNSPECIFIED: break;
        }
    }
    if (wire.f_download_action) {
        auto& download             = **wire.f_download_action;
        source.download_enabled    = download.f_enabled;
        source.download_label_text = source_text(download.f_label_text, download.f_label.clone());
        source.download_tooltip_text =
            source_text(download.f_tooltip_text, download.f_tooltip.clone());
        source.download_label   = rstd::move(download.f_label);
        source.download_tooltip = rstd::move(download.f_tooltip);
    }
    project_management(source, wire);
    auto& sorts     = artist ? artist->f_sorts : wire.f_sorts;
    auto  sort_keys = HashSet<String>::make();
    for (auto& sort : sorts) {
        if (sort->f_key.is_empty() || sort_keys.contains(sort->f_key)) continue;
        Vec<DiscoverSortChoice> choices;
        for (auto& option : sort->f_options) {
            if (option->f_key.is_empty() || option->f_key == sort->f_key ||
                sort_keys.contains(option->f_key))
                continue;
            auto caption = source_text(
                option->f_label_text, rstd::move(option->f_label), option->f_key.as_str());
            (void)sort_keys.insert(option->f_key.clone());
            choices.push({ rstd::move(option->f_key), rstd::move(caption) });
        }
        if (! sort->f_options.is_empty() && choices.is_empty()) continue;
        auto caption =
            source_text(sort->f_label_text, rstd::move(sort->f_label), sort->f_key.as_str());
        (void)sort_keys.insert(sort->f_key.clone());
        source.sorts.push({ rstd::move(sort->f_key), rstd::move(caption), rstd::move(choices) });
    }
    for (auto& item : wire.f_filters) {
        if (labels)
            for (const auto& option : item->f_options)
                labels->observe(option->f_value.as_str(),
                                read_plugin_text(option->f_label_text, option->f_label.as_str()));
        auto kind = filter_kind(item->f_type);
        if (! kind || item->f_id.is_empty()) continue;
        auto title =
            source_text(item->f_title_text, rstd::move(item->f_title), item->f_id.as_str());
        DiscoverFilter filter {
            .id          = rstd::move(item->f_id),
            .title       = rstd::move(title),
            .description = source_text(item->f_description_text, rstd::move(item->f_description)),
            .confirmation =
                source_text(item->f_confirmation_text, rstd::move(item->f_confirmation)),
            .default_mode       = rstd::move(item->f_default_match_mode),
            .kind               = *kind,
            .match_modes        = rstd::move(item->f_match_modes),
            .supports_exclusion = item->f_supports_exclusion,
        };
        for (auto& option : item->f_options) {
            if (option->f_value.is_empty()) continue;
            auto caption = source_text(
                option->f_label_text, rstd::move(option->f_label), option->f_value.as_str());
            filter.options.push({ rstd::move(option->f_value), rstd::move(caption) });
        }
        source.filters.push(rstd::move(filter));
    }
    for (auto& badge : wire.f_badges) {
        const auto& text = badge->f_label_text;
        auto label = text && ! (*text)->f_plugin_id.is_empty() && ! (*text)->f_msgid.is_empty()
                         ? read_plugin_text(text, badge->f_label.as_str())
                         : PluginText { .literal = rstd::move(badge->f_label) };
        source.badges.push({ rstd::move(badge->f_id), rstd::move(label) });
    }
    return DiscoverSnapshot::Source::make(rstd::move(source));
}

auto item_row(control::M_RemoteItem& item, ref<str> source_id) -> DiscoverSnapshot::Row {
    Vec<ThumbnailHttpHeader> headers;
    for (auto [key, value] : item.f_preview_headers.iter())
        headers.push({ key->clone(), value->clone() });
    Vec<ThumbnailHttpHeader> avatar_headers;
    for (auto [key, value] : item.f_author_avatar_headers.iter())
        avatar_headers.push({ key->clone(), value->clone() });
    Vec<DiscoverBadge> badges;
    for (auto& badge : item.f_badges)
        badges.push({ rstd::move(badge->f_id), rstd::move(badge->f_text) });
    auto title = fallback_text(rstd::move(item.f_title), item.f_id.as_str());
    auto preview = ThumbnailRequest::from_sources(item.f_preview_url.as_str(), {}, 512, headers.as_slice());
    return DiscoverSnapshot::Row::make(DiscoverRow {
        .id                    = rstd::move(item.f_id),
        .title                 = rstd::move(title),
        .source_id             = String::make(source_id),
        .wp_type               = rstd::move(item.f_wp_type),
        .author                = rstd::move(item.f_author),
        .preview_url           = rstd::move(item.f_preview_url),
        .preview_request       = rstd::move(preview),
        .author_avatar_url     = rstd::move(item.f_author_avatar_url),
        .author_avatar_headers = rstd::move(avatar_headers),
        .width                 = item.f_width.unwrap_or(u32()),
        .height                = item.f_height.unwrap_or(u32()),
        .downloaded            = item.f_downloaded,
        .badges                = rstd::move(badges),
    });
}

auto supported_filters(const DiscoverSource& source, const DiscoverFilters& input)
    -> DiscoverFilters {
    DiscoverFilters accepted;
    auto            supports_value = [&](ref<str> value, bool exclusion) {
        for (const auto& filter : source.filters) {
            if (exclusion && ! filter.supports_exclusion) continue;
            for (const auto& option : filter.options)
                if (option.value.as_str() == value) return true;
        }
        return false;
    };
    for (const auto& value : input.required)
        if (supports_value(value.as_str(), false) && ! has_value(accepted.required, value.as_str()))
            accepted.required.push(value.clone());
    for (const auto& value : input.excluded)
        if (supports_value(value.as_str(), true) &&
            ! has_value(accepted.required, value.as_str()) &&
            ! has_value(accepted.excluded, value.as_str()))
            accepted.excluded.push(value.clone());
    for (const auto& filter : source.filters.as_slice()) {
        if (! filter.match_modes.is_empty()) {
            auto saved  = input.match_modes.get(filter.id);
            auto chosen = saved && has_value(filter.match_modes, (*saved)->as_str())
                              ? (*saved)->as_str()
                              : filter.default_mode.as_str();
            if (! chosen.is_empty() && has_value(filter.match_modes, chosen))
                (void)accepted.match_modes.insert(filter.id.clone(), String::make(chosen));
        }
    }
    return accepted;
}

bool same_match_modes(const DiscoverFilters::Modes& left, const DiscoverFilters::Modes& right) {
    if (left.len() != right.len()) return false;
    for (auto [id, value] : left.iter()) {
        auto other = right.get(*id);
        if (! other || (*other)->as_str() != value->as_str()) return false;
    }
    return true;
}

bool same_selection(const DiscoverFilters& left, const DiscoverFilters& right) {
    return left.required == right.required && left.excluded == right.excluded;
}

auto availability_request(bool refresh_browser_helpers) -> control::M_Request {
    using Payload = control::M_Request::C_o_payload;
    control::M_Request request {};
    auto query = Box<control::M_RemoteAvailabilityRequest>::make();
    query->f_refresh_browser_helpers = refresh_browser_helpers;
    request.o_payload = Some(Payload::make_remote_availability(rstd::move(query)));
    return request;
}

auto search_request(const DiscoverSnapshot& state, u32 page, ref<str> cursor, ref<str> artist)
    -> control::M_Request {
    using Payload           = control::M_Request::C_o_payload;
    auto search             = Box<control::M_RemoteSearchRequest>::make();
    search->f_source_id     = state.source_id.clone();
    search->f_query         = state.query.clone();
    search->f_sort_key      = state.sort_key.clone();
    search->f_page          = page;
    search->f_required_tags = state.filters.required.clone();
    search->f_excluded_tags = state.filters.excluded.clone();
    search->f_cursor        = String::make(cursor);
    search->f_artist_id     = String::make(artist);
    for (auto [id, mode] : state.filters.match_modes.iter())
        (void)search->f_filter_match_modes.insert(id->clone(), mode->clone());
    control::M_Request request {};
    request.o_payload = Some(Payload::make_remote_search(rstd::move(search)));
    return request;
}
} // namespace

export class DiscoverFeed {
    using Reply   = Result<control::M_Response, ControlError>;
    using Inbox   = Arc<Mutex<Option<Reply>>>;
    using Retired = Arc<Mutex<bool>>;

    enum class Work
    {
        Availability,
        FirstPage,
        NextPage
    };

    struct Active {
        Inbox                   inbox;
        AbortOnDropHandle<void> task;
        Work                    work;
    };

    struct WaitTask {
        Retired                 done;
        AbortOnDropHandle<void> task;
    };

    RuntimeHandle                   runtime_;
    vui::FrameWaker                 wake_;
    DiscoverBrowserPreferences::Ptr preferences_;
    const ControlSession*           session_ {};
    u64                             generation_ {};
    bool                            visible_ {};
    bool                            closed_ {};
    bool                            dirty_ { true };
    bool                            availability_dirty_ { true };
    bool                            refresh_browser_helpers_ {};
    bool                            artist_feed_ {};
    Option<Active>                  active_;
    Option<WaitTask>                retiring_;
    Option<WaitTask>                reload_delay_;
    Option<Work>                    queued_;
    Option<Work>                    failed_;
    Option<String>                  search_error_notice_;
    u64                             search_error_serial_ {};
    DiscoverSnapshot                view_;
    String                          query_;
    String                          artist_source_, artist_id_;
    HashMap<String, usize>          rows_by_id_ = HashMap<String, usize>::make();
    u32                             next_page_ { 1 };
    Vec<String>                     seen_cursors_;

    static auto fetch(coro<Reply> request, Inbox inbox, vui::FrameWaker wake) -> coro<void> {
        auto reply              = co_await rstd::move(request);
        *inbox->lock().unwrap() = Some(rstd::move(reply));
        (void)wake.request();
    }

    static auto wait_retired(JoinHandle<void> task, Retired done, vui::FrameWaker wake)
        -> coro<void> {
        (void)co_await rstd::move(task);
        *done->lock().unwrap() = true;
        (void)wake.request();
    }

    static auto wait_reload(Retired ready, vui::FrameWaker wake) -> coro<void> {
        co_await rstd::async::sleep(Duration::from_millis(u64(100)));
        *ready->lock().unwrap() = true;
        (void)wake.request();
    }

    void publish() {
        dirty_ = true;
        (void)wake_.request();
    }

    void cancel() {
        reload_delay_ = None();
        if (auto active = active_.take()) {
            // Superseded replies have a private inbox and cannot publish to the new search.
            active->task.abort();
            auto done = Retired::make(false);
            auto task = runtime_.spawn(
                wait_retired(rstd::move(active->task).detach(), done.clone(), wake_));
            retiring_.insert(WaitTask { rstd::move(done), AbortOnDropHandle(rstd::move(task)) });
        }
    }

    auto find_source(ref<str> id) const -> const DiscoverSource* {
        for (const auto& candidate : view_.sources.as_slice())
            if (candidate->id.as_str() == id) return rstd::addressof(*candidate);
        return nullptr;
    }

    auto selected() const -> const DiscoverSource* { return find_source(view_.source_id.as_str()); }

    void remember_source() {
        if (artist_feed_ || ! visible_ || availability_dirty_ || ! selected()) return;
        if (auto saved = preferences_.get()->select(view_.source_id.as_str()); ! saved)
            rstd::io::eprintln("Discover: {}", saved.unwrap_err());
    }

    auto stored_filters(const DiscoverSource& source) const -> DiscoverFilters {
        const auto stored = preferences_->filters_for(source.id.as_str());
        return stored ? supported_filters(source, **stored) : supported_filters(source, {});
    }

    bool sync_filters() {
        const auto* source = selected();
        if (availability_dirty_ || ! source || source->needs_login) return false;
        auto filters = stored_filters(*source);
        if (same_selection(view_.filters, filters) &&
            same_match_modes(view_.filters.match_modes, filters.match_modes))
            return false;
        view_.filters = rstd::move(filters);
        start_search();
        return true;
    }

    auto has_scope() const -> bool { return ! artist_feed_ || ! artist_id_.is_empty(); }

    void queue(Work work, bool delay_reload = false) {
        cancel();
        if (work == Work::FirstPage) reset_pagination();
        if (work != Work::Availability) view_.has_more = false;
        if (delay_reload) {
            auto ready = Retired::make(false);
            auto task  = runtime_.spawn(wait_reload(ready.clone(), wake_));
            reload_delay_.insert(
                WaitTask { rstd::move(ready), AbortOnDropHandle(rstd::move(task)) });
        }
        queued_       = Some(work);
        failed_       = None();
        view_.loading = visible_ && session_;
        view_.error   = {};
        publish();
    }

    void reset_pagination() {
        next_page_ = u32(1);
        seen_cursors_.clear();
    }

    void clear_rows() {
        view_.rows.clear();
        rows_by_id_.clear();
        ++view_.revision;
    }

    void clear_results() {
        clear_rows();
        reset_pagination();
        view_.has_more = false;
        view_.loaded   = false;
    }

    void start_search(bool delay_reload = true) {
        const auto* source = selected();
        view_.query        = source && source->supports_search ? query_.clone() : String {};
        if (source && ! source->needs_login) {
            queue(Work::FirstPage, delay_reload);
        } else {
            cancel();
            queued_ = None();
            failed_ = None();
            clear_results();
            view_.loading = false;
            view_.loaded  = true;
            view_.error   = {};
            publish();
        }
    }

    void set_source(ref<str> id) {
        const bool same_source  = view_.source_id.as_str() == id;
        auto       current_sort = same_source ? rstd::move(view_.sort_key) : String {};
        if (! same_source) clear_results();
        view_.source_id = String::make(id);
        view_.sort_key  = {};
        view_.filters   = {};
        if (const auto* source = selected()) {
            view_.filters = stored_filters(*source);
            if (source->find_sort(current_sort.as_str()))
                view_.sort_key = rstd::move(current_sort);
            else if (! source->sorts.is_empty())
                view_.sort_key = String::make(source->sorts[usize()].default_key());
        }
        start_search();
    }

    void start_queued() {
        if (! session_ || ! has_scope() || active_ || retiring_ || ! queued_) return;
        if (! visible_ && (artist_feed_ || *queued_ != Work::Availability)) return;
        if (reload_delay_) {
            if (! *reload_delay_->done->lock().unwrap()) return;
            reload_delay_ = None();
        }
        const auto  work   = queued_.take().unwrap();
        const auto* source = selected();
        if (work != Work::Availability && (! source || source->needs_login)) return;
        auto request = [&] {
            if (work == Work::Availability) return availability_request(rstd::exchange(refresh_browser_helpers_, false));
            const auto page = work == Work::NextPage ? next_page_ : u32(1);
            auto cursor     = source->cursor && work == Work::NextPage && ! seen_cursors_.is_empty()
                                  ? seen_cursors_[seen_cursors_.len() - usize(1)].as_str()
                                  : ref<str> {};
            return search_request(view_, page, cursor, artist_id_.as_str());
        }();
        auto inbox = Inbox::make(None());
        auto task =
            runtime_.spawn(fetch(session_->request(rstd::move(request)), inbox.clone(), wake_));
        active_.insert(Active { rstd::move(inbox), AbortOnDropHandle(rstd::move(task)), work });
        dirty_ = true;
    }

    void accept_sources(control::M_RemoteAvailabilityResponse& response) {
        view_.sources.clear();
        Vec<RemoteBrowserHelper> helpers;
        for (auto& helper : response.f_browser_helpers) {
            if (helper->f_id.is_empty()) continue;
            auto label = source_text(helper->f_label_text, rstd::move(helper->f_label), helper->f_id.as_str());
            helpers.push({rstd::move(helper->f_id), rstd::move(helper->f_plugin_id),
                          rstd::move(helper->f_error), rstd::move(label), helper->f_available});
        }
        view_.browser_helpers = DiscoverSnapshot::BrowserHelpers::make(rstd::move(helpers));
        view_.default_browser_helper = rstd::move(response.f_default_browser_helper_id);
        SourceValueLabels labels;
        for (auto& wire : response.f_sources) {
            if (wire->f_id.is_empty() || find_source(wire->f_id.as_str())) continue;
            if (artist_feed_ && (wire->f_id != artist_source_ || ! wire->f_artist_options))
                continue;
            view_.sources.push(source_row(*wire, artist_feed_, artist_feed_ ? nullptr : &labels));
        }
        if (! artist_feed_) view_.value_labels = SourceValueLabels::Ptr::make(rstd::move(labels));
        availability_dirty_ = false;
        if (artist_feed_) {
            set_source(artist_source_.as_str());
            return;
        }
        if (view_.sources.is_empty()) {
            start_search();
            return;
        }
        auto id = view_.source_id.clone();
        if (! find_source(id.as_str())) id = String::make(preferences_->selected_source_id());
        if (! find_source(id.as_str())) id = rstd::move(response.f_default_source_id);
        if (! find_source(id.as_str())) id = view_.sources[usize()]->id.clone();
        set_source(id.as_str());
        remember_source();
    }

    void fail(Work work, String message) {
        failed_     = Some(work);
        view_.error = fallback_text(rstd::move(message), "Could not load Discover results"_str);
        if (work != Work::Availability) {
            ++search_error_serial_;
            if (visible_) search_error_notice_ = Some(view_.error.clone());
        }
    }

    void accept_search(Work work, control::M_RemoteSearchResponse& response) {
        if (! response.f_error.is_empty()) {
            fail(work, rstd::move(response.f_error));
            return;
        }
        const auto* source = selected();
        if (! source) return;
        if (source->cursor && response.f_has_more &&
            (response.f_next_cursor.is_empty() ||
             has_value(seen_cursors_, response.f_next_cursor.as_str()))) {
            fail(work, "The source returned an invalid continuation token"_Str);
            return;
        }
        if (work == Work::FirstPage) clear_rows();
        for (auto& wire : response.f_items) {
            if (wire->f_id.is_empty() ||
                (! wire->f_source_id.is_empty() && wire->f_source_id != view_.source_id))
                continue;
            auto found = rows_by_id_.get(wire->f_id);
            auto row   = item_row(*wire, view_.source_id.as_str());
            if (found) {
                view_.rows[**found] = rstd::move(row);
            } else {
                (void)rows_by_id_.insert(row->id.clone(), view_.rows.len());
                view_.rows.push(rstd::move(row));
            }
        }
        if (source->cursor && response.f_has_more) {
            if (seen_cursors_.len() == usize(128)) (void)seen_cursors_.remove(usize());
            seen_cursors_.push(rstd::move(response.f_next_cursor));
        }
        view_.loaded   = true;
        view_.has_more = response.f_has_more && (source->cursor || ! response.f_items.is_empty()) &&
                         next_page_ < u32(0xffffffff);
        if (view_.has_more) ++next_page_;
    }

    void complete(Work work, Reply reply) {
        view_.loading = false;
        dirty_        = true;
        if (reply.is_err()) {
            fail(work, rstd::move(reply).unwrap_err().message);
        } else if (work == Work::Availability) {
            accept_sources(*reply->o_payload->as_remote_availability());
        } else {
            accept_search(work, *reply->o_payload->as_remote_search());
        }
    }

    void mark_availability_dirty() {
        availability_dirty_ = true;
        if ((visible_ || ! artist_feed_) && session_ && has_scope()) queue(Work::Availability);
    }

public:
    DiscoverFeed(RuntimeHandle runtime, vui::FrameWaker wake,
                 DiscoverBrowserPreferences::Ptr preferences = load_discover_browser_preferences())
        : runtime_(rstd::move(runtime)),
          wake_(rstd::move(wake)),
          preferences_(rstd::move(preferences)) {}

    void refresh_availability(bool browser_helpers = false) {
        if (closed_) return;
        refresh_browser_helpers_ |= browser_helpers;
        mark_availability_dirty();
    }

    void set_artist(ref<str> source_id, ref<str> artist_id) {
        if (closed_) return;
        if (source_id.is_empty() || artist_id.is_empty()) {
            source_id = ""_str;
            artist_id = ""_str;
        }
        if (artist_feed_ && artist_source_.as_str() == source_id &&
            artist_id_.as_str() == artist_id)
            return;

        cancel();
        artist_feed_         = true;
        artist_source_       = String::make(source_id);
        artist_id_           = String::make(artist_id);
        query_               = {};
        queued_              = None();
        failed_              = None();
        search_error_notice_ = None();
        view_                = {};
        view_.artist_scoped  = true;
        view_.source_id      = artist_source_.clone();
        clear_results();
        mark_availability_dirty();
        publish();
    }

    void activate(const ControlSession* session, u64 generation) {
        if (closed_ || (session_ == session && generation_ == generation)) return;
        cancel();
        session_             = session;
        generation_          = generation;
        queued_              = None();
        failed_              = None();
        search_error_notice_ = None();
        view_.loading        = false;
        view_.error          = {};
        view_.sources.clear();
        view_.value_labels = SourceValueLabels::Ptr::make();
        clear_results();
        mark_availability_dirty();
        publish();
    }

    void set_visible(bool visible) {
        if (closed_ || visible == visible_) return;
        visible_ = visible;
        if (! visible_) {
            search_error_notice_ = None();
            if (active_ && (artist_feed_ || active_->work != Work::Availability)) {
                queued_ = Some(Work(active_->work));
                cancel();
            }
            view_.loading = false;
            publish();
        } else if (availability_dirty_ && session_ && has_scope()) {
            if (active_ && active_->work == Work::Availability) {
                view_.loading = true;
                publish();
            } else {
                queue(Work::Availability);
            }
        } else if (! sync_filters() && queued_ && session_) {
            view_.loading = true;
            publish();
        }
        if (visible_) remember_source();
    }

    void select(ref<str> id) {
        if (closed_ || artist_feed_ || availability_dirty_ || view_.source_id.as_str() == id ||
            ! find_source(id))
            return;
        set_source(id);
        remember_source();
    }

    void search(ref<str> query) {
        const auto* source = selected();
        if (closed_ || availability_dirty_ || ! source || source->needs_login ||
            ! source->supports_search || query_.as_str() == query)
            return;
        query_ = String::make(query);
        start_search();
    }

    void sort(ref<str> key) {
        const auto* source = selected();
        if (closed_ || availability_dirty_ || ! source || source->needs_login ||
            view_.sort_key.as_str() == key || ! source->find_sort(key))
            return;
        view_.sort_key = String::make(key);
        start_search();
    }

    void apply_filters(DiscoverFilters filters) {
        const auto* source = selected();
        if (closed_ || availability_dirty_ || ! source || source->needs_login) return;
        filters                      = supported_filters(*source, filters);
        const bool selection_changed = ! same_selection(view_.filters, filters);
        const bool modes_changed =
            ! same_match_modes(view_.filters.match_modes, filters.match_modes);
        if (! selection_changed && ! modes_changed) return;
        if (auto saved = preferences_.get()->set_filters(
                view_.source_id.as_str(), filters, selection_changed, modes_changed);
            ! saved)
            rstd::io::eprintln("Discover: {}", saved.unwrap_err());
        view_.filters = rstd::move(filters);
        start_search();
    }

    void more() {
        if (closed_ || ! visible_ || ! session_ || availability_dirty_ || view_.loading ||
            failed_ || ! view_.has_more)
            return;
        queue(Work::NextPage);
    }

    void refresh() {
        if (closed_ || ! visible_ || ! session_ || view_.loading) return;
        if (const auto* source = selected(); source && ! source->needs_login) {
            start_search(false);
        } else {
            mark_availability_dirty();
        }
    }

    void retry() {
        if (closed_ || ! visible_ || ! session_ || view_.loading || ! failed_) return;
        queue(*failed_);
    }

    void event(const control::M_Event& event) {
        if (closed_ || ! event.o_payload) return;
        const auto& data = *event.o_payload;
        if (data.is_plugin_state_changed() || data.is_plugin_changed() ||
            data.is_settings_changed())
            mark_availability_dirty();
    }

    auto drain() -> Option<DiscoverSnapshot::Ptr> {
        if (closed_) return None();
        if (retiring_ && *retiring_->done->lock().unwrap()) retiring_ = None();
        if (active_) {
            auto reply = active_->inbox->lock().unwrap()->take();
            if (reply) {
                const auto work = active_->work;
                active_         = None();
                complete(work, rstd::move(reply).unwrap());
            }
        }
        start_queued();
        if (! rstd::exchange(dirty_, false)) return None();
        const bool search_failed = failed_ && *failed_ != Work::Availability;
        return Some(DiscoverSnapshot::Ptr::make(DiscoverSnapshot {
            .sources             = view_.sources.clone(),
            .browser_helpers     = view_.browser_helpers.clone(),
            .default_browser_helper = view_.default_browser_helper.clone(),
            .value_labels        = view_.value_labels.clone(),
            .rows                = view_.rows.clone(),
            .source_id           = view_.source_id.clone(),
            .query               = view_.query.clone(),
            .sort_key            = view_.sort_key.clone(),
            .error               = view_.error.clone(),
            .filters             = view_.filters.clone(),
            .loaded              = view_.loaded,
            .loading             = view_.loading,
            .searching           = active_ && active_->work != Work::Availability,
            .search_failed       = search_failed,
            .search_error_serial = search_failed ? search_error_serial_ : u64 {},
            .has_more            = view_.has_more,
            .artist_scoped       = view_.artist_scoped,
            .artist_id           = artist_id_.clone(),
            .revision            = view_.revision,
            .availability_pending = (active_ && active_->work == Work::Availability) ||
                                    (queued_ && *queued_ == Work::Availability),
            .availability_error = failed_ && *failed_ == Work::Availability ? view_.error.clone() : String{},
        }));
    }

    auto take_search_error_notice() -> Option<String> { return search_error_notice_.take(); }

    void close() {
        closed_              = true;
        session_             = nullptr;
        active_              = None();
        retiring_            = None();
        reload_delay_        = None();
        queued_              = None();
        search_error_notice_ = None();
    }
};
} // namespace waywallen::vui_ui
