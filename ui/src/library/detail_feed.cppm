export module waywallen.vui_ui:library.detail_feed;
import :backend.transport;
import :library.description_markup;
import :library.detail_properties_model;
import :library.model;
import :presentation.targets;
import rstd;
import rstd.json;
import vui;
import waywallen.control;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::async::AbortOnDropHandle;
using rstd::async::coro;
using rstd::async::JoinHandle;
using rstd::async::RuntimeHandle;
using rstd::sync::Arc;
using rstd::sync::Mutex;

namespace waywallen::vui_ui {
export struct WallpaperColors {
    bool enabled {};
    u32 tint_rgb { 0xffffff }, hue {}, saturation { 100 }, brightness { 100 }, contrast { 100 };

    bool operator==(const WallpaperColors &) const = default;
};

export struct WallpaperColorEdit {
    enum class Field { Enable,
                       Tint,
                       Hue,
                       Saturation,
                       Brightness,
                       Contrast,
                       Reset };
    Field field {};
    u32 value {};

    void apply(WallpaperColors &colors) const {
        switch (field) {
        case Field::Enable:
            colors.enabled = value != u32();
            break;
        case Field::Tint:
            colors.tint_rgb = value;
            break;
        case Field::Hue:
            colors.hue = value;
            break;
        case Field::Saturation:
            colors.saturation = value;
            break;
        case Field::Brightness:
            colors.brightness = value;
            break;
        case Field::Contrast:
            colors.contrast = value;
            break;
        case Field::Reset:
            colors = { .enabled = colors.enabled };
            break;
        }
    }
};

export struct WallpaperDisplayEdit {
    enum class Field { Clear,
                       Fill,
                       Horizontal,
                       Vertical,
                       Rotation,
                       Flip,
                       Colors };
    Field field;
    FillMode fill_mode {};
    Rotation rotation {};
    Flip flip {};
    u32 percent {};
    WallpaperColorEdit color {};
};

export auto wallpaper_layout_defaults() -> LayoutPreferences {
    return { FillMode::Crop, Rotation::Normal, Flip::None, { u32(50), u32(50) }, true };
}

export enum class WallpaperPresetOperation { List,
                                             Save,
                                             Update,
                                             Rename,
                                             Delete,
                                             Apply };

export struct WallpaperPresetCommand {
    WallpaperPresetOperation operation {};
    i64 preset_id {};
    String name;
    bool overwrite {};
};

export struct WallpaperPresetItem {
    i64 id {};
    String name;
};

export struct WallpaperPresetReceipt {
    u64 serial {};
    WallpaperPresetOperation operation {};
    i64 preset_id {};
    bool succeeded {}, confirmation_required {}, renderer_update_failed {};
    String error;
};

export struct WallpaperPresetView {
    using Ptr = Arc<WallpaperPresetView>;
    Vec<WallpaperPresetItem> items;
    bool loaded {}, list_failed {}, busy {};
    Option<WallpaperPresetReceipt> receipt;
};

export struct DetailSnapshot {
    using Ptr = Arc<DetailSnapshot>;

    Option<LibrarySnapshot::Row> row;
    bool loading {};
    bool loaded {};
    bool removing {};
    bool unsubscribed {};
    String error;
    String description;
    Option<Arc<DescriptionMarkup>> description_markup;
    String web_url;
    String external_id;
    String metadata;
    String overrides;
    Option<Arc<rstd::json::Value>> parsed_overrides;
    String property_schema;
    Vec<WallpaperPropertyEdit> property_pending;
    u64 property_revision {}, selection {};
    bool properties_busy {};
    WallpaperPresetView::Ptr presets = WallpaperPresetView::Ptr::make();
    i64 size {};
    Option<LayoutPreferences> wallpaper_layout;
    Option<WallpaperColors> wallpaper_colors;
};

export enum class WallpaperDetailOperation { Remove,
                                             Unsubscribe };
export enum class WallpaperDetailStatus { Succeeded,
                                          Failed,
                                          Unconfirmed };

export struct WallpaperDetailResult {
    WallpaperDetailStatus status;
    String reason;
};

export class DetailFeed {
    using Reply = Result<control::M_Response, ControlError>;
    using Inbox = Arc<Mutex<Option<Reply>>>;
    using Retired = Arc<Mutex<bool>>;

    struct Active {
        Inbox inbox;
        AbortOnDropHandle<void> task;
    };

    struct Retiring {
        Retired done;
        AbortOnDropHandle<void> task;
    };

    struct Mutation {
        Active request;
        String wallpaper_id;
        u64 generation;
        u64 selection;
    };

    struct DisplayJob {
        String wallpaper_id;
        u64 generation, selection;
        Option<LayoutPreferences> layout;
        // A colors-only job never changes or clears the position.
        Option<WallpaperColors> colors;
    };

    struct DisplayWrite {
        Active request;
        DisplayJob job;
    };

    struct DetailEditJob {
        String wallpaper_id;
        u64 generation, selection;
        Option<WallpaperPropertyEdit> property;
        Option<WallpaperPresetCommand> preset;
    };

    struct DetailEditWrite {
        Active request;
        DetailEditJob job;
    };

    RuntimeHandle runtime_;
    vui::FrameWaker wake_;
    const ControlSession *session_ {};
    u64 generation_ {};
    u64 selection_ {};
    u64 display_revision_ {}, read_display_revision_ {};
    Option<Active> active_;
    Option<Retiring> retiring_;
    Option<Mutation> removing_;
    Option<Mutation> unsubscribing_;
    Option<DisplayWrite> display_write_;
    Vec<DisplayJob> display_queue_;
    Option<DetailEditWrite> edit_write_;
    Vec<DetailEditJob> edit_queue_;
    WallpaperPresetView presets_;
    u64 edit_revision_ {}, read_edit_revision_ {}, preset_serial_ {};
    bool edit_readback_ {};
    Option<String> property_failure_;
    DetailSnapshot view_;
    bool unsubscribe_accepted_ {};
    bool display_failed_ {};
    bool dirty_ { true };
    bool closed_ {};

    auto pending(WallpaperDetailOperation operation) -> Option<Mutation> & {
        return operation == WallpaperDetailOperation::Remove ? removing_ : unsubscribing_;
    }

    static auto fetch(coro<Reply> request, Inbox inbox, vui::FrameWaker wake) -> coro<void> {
        auto reply = co_await rstd::move(request);
        *inbox->lock().unwrap() = Some(rstd::move(reply));
        (void)wake.request();
    }

    static auto wait_retired(JoinHandle<void> task, Retired done, vui::FrameWaker wake)
        -> coro<void> {
        (void)co_await rstd::move(task);
        *done->lock().unwrap() = true;
        (void)wake.request();
    }

    void cancel() {
        if (auto active = active_.take()) {
            // Superseded replies can only reach the old inbox.
            active->task.abort();
            auto done = Retired::make(false);
            auto task = runtime_.spawn(
                wait_retired(rstd::move(active->task).detach(), done.clone(), wake_));
            retiring_.insert(Retiring { rstd::move(done), AbortOnDropHandle(rstd::move(task)) });
        }
    }

    void select(Option<LibrarySnapshot::Row> row) {
        cancel();
        view_ = {};
        presets_ = {};
        property_failure_ = None();
        edit_readback_ = false;
        ++edit_revision_;
        display_failed_ = false;
        ++display_revision_;
        if (row) {
            view_.row = rstd::move(row);
            view_.loading = session_ != nullptr;
            if (!session_)
                view_.error = "Not connected to Waywallen"_Str;
        }
        dirty_ = true;
        (void)wake_.request();
    }

    auto start(control::M_Request wire) -> Active {
        auto inbox = Inbox::make(None());
        auto request = session_->request(rstd::move(wire));
        auto task = runtime_.spawn(fetch(rstd::move(request), inbox.clone(), wake_));
        return { rstd::move(inbox), AbortOnDropHandle(rstd::move(task)) };
    }

    void start_queued() {
        if (!session_ || retiring_ || active_ || !view_.loading || !view_.row)
            return;
        using Payload = control::M_Request::C_o_payload;
        auto get = Box<control::M_WallpaperGetRequest>::make();
        get->f_wallpaper_id = (*view_.row)->id.clone();
        control::M_Request wire {};
        wire.o_payload = Some(Payload::make_wallpaper_get(rstd::move(get)));

        active_.insert(start(rstd::move(wire)));
        read_display_revision_ = display_revision_;
        read_edit_revision_ = edit_revision_;
    }

    auto same_edit_wallpaper(const DetailEditJob &job) const -> bool {
        return job.generation == generation_ && view_.row &&
               (*view_.row)->id.as_str() == job.wallpaper_id.as_str();
    }

    auto current_edit(const DetailEditJob &job) const -> bool {
        return job.selection == selection_ && same_edit_wallpaper(job);
    }

    auto pending_edit(bool preset) const -> bool {
        const auto matches = [&](const DetailEditJob &job) {
            return same_edit_wallpaper(job) && (preset ? current_edit(job) && job.preset : bool(job.property));
        };
        if (edit_write_ && matches(edit_write_->job))
            return true;
        for (const auto &job : edit_queue_)
            if (matches(job))
                return true;
        return false;
    }

    static auto copy_property(const WallpaperPropertyEdit &edit) -> WallpaperPropertyEdit {
        return { edit.key.clone(), edit.value.clone() };
    }

    static auto edit_request(DetailEditJob &job) -> control::M_Request {
        using Payload = control::M_Request::C_o_payload;
        control::M_Request wire;
        if (job.property) {
            using Operation = control::M_WallpaperPropertySetRequest::C_o_operation;
            auto request = Box<control::M_WallpaperPropertySetRequest>::make();
            request->f_wallpaper_id = job.wallpaper_id.clone();
            request->f_key = job.property->key.clone();
            request->o_operation = job.property->value
                                       ? Some(Operation::make_value(job.property->value->clone()))
                                       : Some(Operation::make_reset(true));
            wire.o_payload = Some(Payload::make_wallpaper_property_set(rstd::move(request)));
            return wire;
        }
        using Kind = WallpaperPresetOperation;
        using Operation = control::M_WallpaperPresetRequest::C_o_operation;
        auto request = Box<control::M_WallpaperPresetRequest>::make();
        const auto &command = *job.preset;
        request->f_wallpaper_id = job.wallpaper_id.clone();
        switch (command.operation) {
        case Kind::List:
            request->o_operation = Some(Operation::make_list(Box<control::M_Empty>::make()));
            break;
        case Kind::Save:
            request->o_operation = Some(Operation::make_save_name(command.name.clone()));
            break;
        case Kind::Update:
            request->o_operation = Some(Operation::make_update_id(i64(command.preset_id)));
            break;
        case Kind::Rename: {
            auto rename = Box<control::M_WallpaperPresetRename>::make();
            rename->f_preset_id = command.preset_id;
            rename->f_name = command.name.clone();
            request->o_operation = Some(Operation::make_rename(rstd::move(rename)));
            break;
        }
        case Kind::Delete:
            request->o_operation = Some(Operation::make_delete_id(i64(command.preset_id)));
            break;
        case Kind::Apply:
            request->o_operation = Some(Operation::make_apply_id(i64(command.preset_id)));
            request->f_protect_unsaved_values = !command.overwrite;
            break;
        }
        wire.o_payload = Some(Payload::make_wallpaper_preset(rstd::move(request)));
        return wire;
    }

    void preset_receipt(const WallpaperPresetCommand &command, bool success, String error = {},
                        bool confirmation = false, bool renderer_failed = false) {
        presets_.receipt = Some(WallpaperPresetReceipt { ++preset_serial_, command.operation, command.preset_id, success, confirmation, renderer_failed, rstd::move(error) });
    }

    void complete_edit(const DetailEditJob &job, Reply reply) {
        const bool current = current_edit(job);
        if (job.property) {
            if (!same_edit_wallpaper(job))
                return;
            ++edit_revision_;
            edit_readback_ = true;
            if (reply || !current)
                return;
            auto reason = rstd::move(reply).unwrap_err().message;
            bool canceled_preset {};
            for (usize i {}; i < edit_queue_.len();) {
                const auto &pending = edit_queue_[i];
                if (!current_edit(pending) || (pending.preset && pending.preset->operation == WallpaperPresetOperation::List)) {
                    ++i;
                    continue;
                }
                if (pending.preset) {
                    preset_receipt(*pending.preset, false, reason.clone());
                    canceled_preset = true;
                }
                (void)edit_queue_.remove(i);
            }
            view_.property_pending.clear();
            ++view_.property_revision;
            if (!canceled_preset)
                property_failure_ = Some(rstd::move(reason));
            return;
        }

        using Kind = WallpaperPresetOperation;
        const auto &command = *job.preset;
        const auto *response = reply ? rstd::addressof(*reply->o_payload->as_wallpaper_preset()) : nullptr;
        if (same_edit_wallpaper(job) && command.operation == Kind::Apply &&
            (!response || !response->f_confirmation_required)) {
            ++edit_revision_;
            edit_readback_ = true;
            view_.property_pending.clear();
        }
        if (!current)
            return;
        if (!response) {
            if (command.operation == Kind::List)
                presets_.list_failed = true;
            preset_receipt(command, false, rstd::move(reply).unwrap_err().message);
            return;
        }
        presets_.items.clear();
        for (const auto &preset : response->f_presets)
            presets_.items.push({ preset->f_id, preset->f_name.clone() });
        presets_.loaded = true;
        presets_.list_failed = false;
        preset_receipt(command, true, {}, response->f_confirmation_required, response->f_renderer_update_failed);
    }

    void drain_edits() {
        if (edit_write_) {
            auto reply = edit_write_->request.inbox->lock().unwrap()->take();
            if (!reply)
                return;
            auto job = edit_write_.take().unwrap();
            complete_edit(job.job, rstd::move(reply).unwrap());
            dirty_ = true;
        }
        if (session_)
            while (!edit_queue_.is_empty()) {
                auto next = edit_queue_.remove(usize());
                if (next.preset && !current_edit(next))
                    continue;
                edit_write_ = Some(DetailEditWrite { start(edit_request(next)), rstd::move(next) });
                break;
            }
        if (edit_readback_ && !active_ && !view_.loading && !pending_edit(false) && !pending_edit(true)) {
            edit_readback_ = false;
            refresh();
        }
    }

    void read_display_settings(const control::M_WallpaperEntry &entry) {
        view_.wallpaper_layout = entry.f_wallpaper_layout_override_set
                                     ? project_layout_preferences(entry.f_wallpaper_layout_override)
                                     : None<LayoutPreferences>();
        view_.wallpaper_colors = None();
        if (!entry.f_color_adjustments)
            return;
        const auto &source = **entry.f_color_adjustments;
        WallpaperColors colors;
        colors.enabled = source.f_enabled;
        colors.hue = source.f_hue;
        if (source.f_tint_rgb)
            colors.tint_rgb = *source.f_tint_rgb;
        if (source.f_saturation)
            colors.saturation = *source.f_saturation;
        if (source.f_brightness)
            colors.brightness = *source.f_brightness;
        if (source.f_contrast)
            colors.contrast = *source.f_contrast;
        view_.wallpaper_colors = Some(colors);
    }

    auto current_display_job(const DisplayJob &job) const -> bool {
        return job.generation == generation_ && view_.row && (*view_.row)->id.as_str() == job.wallpaper_id.as_str();
    }

    auto optimistic_layout() const -> Option<LayoutPreferences> {
        for (const auto &job : display_queue_)
            if (!job.colors && current_display_job(job))
                return job.layout;
        if (display_write_ && !display_write_->job.colors && current_display_job(display_write_->job))
            return display_write_->job.layout;
        return view_.wallpaper_layout;
    }

    auto optimistic_colors() const -> Option<WallpaperColors> {
        for (const auto &job : display_queue_)
            if (job.colors && current_display_job(job))
                return job.colors;
        if (display_write_ && display_write_->job.colors && current_display_job(display_write_->job))
            return display_write_->job.colors;
        return view_.wallpaper_colors;
    }

    static auto display_request(const DisplayJob &job) -> control::M_Request {
        auto request = Box<control::M_WallpaperLayoutSetRequest>::make();
        request->f_wallpaper_id = job.wallpaper_id.clone();
        if (job.colors) {
            const auto &value = *job.colors;
            auto colors = Box<control::M_ColorAdjustments>::make();
            colors->f_enabled = value.enabled;
            colors->f_tint_rgb = Some(u32(value.tint_rgb));
            colors->f_hue = value.hue;
            colors->f_saturation = Some(u32(value.saturation));
            colors->f_brightness = Some(u32(value.brightness));
            colors->f_contrast = Some(u32(value.contrast));
            request->f_color_adjustments = Some(rstd::move(colors));
        } else if (job.layout) {
            const auto &value = *job.layout;
            auto layout = Box<control::M_LayoutPrefs>::make();
            layout->f_fillmode = encode_fill_mode(value.fill_mode == FillMode::Unknown ? FillMode::Crop : value.fill_mode);
            layout->f_rotation = encode_rotation(value.rotation == Rotation::Unknown ? Rotation::Normal : value.rotation);
            layout->f_flip = encode_flip(value.flip == Flip::Unknown ? Flip::None : value.flip);
            layout->f_location_set = true;
            layout->f_location_x = value.location.x;
            layout->f_location_y = value.location.y;
            request->f_layout = Some(rstd::move(layout));
        } else {
            request->f_clear = true;
        }
        control::M_Request wire;
        wire.o_payload = Some(control::M_Request::C_o_payload::make_wallpaper_layout_set(rstd::move(request)));
        return wire;
    }

    void drain_display_edits() {
        if (display_write_) {
            auto reply = display_write_->request.inbox->lock().unwrap()->take();
            if (!reply)
                return;
            auto sent = display_write_.take().unwrap();
            if (current_display_job(sent.job)) {
                const auto *response = *reply && (*reply)->o_payload && (*reply)->o_payload->is_wallpaper_layout_set()
                                           ? rstd::addressof(*(*reply)->o_payload->as_wallpaper_layout_set())
                                           : nullptr;
                if (response && response->f_entry && (*response->f_entry)->f_id.as_str() == sent.job.wallpaper_id.as_str()) {
                    read_display_settings(**response->f_entry);
                    ++display_revision_;
                } else if (sent.job.selection == selection_) {
                    display_failed_ = true;
                    // The daemon may have written the override before the acknowledgement was lost.
                    refresh();
                }
                dirty_ = true;
            }
        }
        if (session_ && !display_queue_.is_empty()) {
            auto next = display_queue_.remove(usize(0));
            display_write_ = Some(DisplayWrite { start(display_request(next)), rstd::move(next) });
        }
    }

    // A slider can finish between the last window frame and shutdown. Wait
    // for the earlier write before sending each coalesced value in order.
    auto flush_display_edits() -> coro<void> {
        if (auto pending = display_write_.take())
            (void)co_await rstd::move(pending->request.task);
        for (const auto &job : display_queue_)
            if (session_ && job.generation == generation_)
                (void)co_await session_->request(display_request(job));
    }

    void complete(Reply reply) {
        view_.loading = false;
        dirty_ = true;
        if (reply.is_err()) {
            auto error = rstd::move(reply).unwrap_err();
            view_.error = error.kind == ControlErrorKind::TimedOut
                              ? "Loading wallpaper details timed out"_Str
                              : rstd::move(error.message);
            if (view_.error.is_empty())
                view_.error = "Could not load wallpaper details"_Str;
            return;
        }
        auto &entry = reply->o_payload->as_wallpaper_get()->f_entry;
        if (!entry || (*entry)->f_id.as_str() != (*view_.row)->id.as_str()) {
            view_.error = "Unexpected wallpaper details from the daemon"_Str;
            return;
        }

        auto &result = **entry;
        if (read_display_revision_ == display_revision_)
            read_display_settings(result);
        view_.row = Some(LibrarySnapshot::Row::make(take_wallpaper_record(result)));
        if (view_.description != result.f_description) {
            view_.description = rstd::move(result.f_description);
            view_.description_markup = view_.description.is_empty()
                                           ? None<Arc<DescriptionMarkup>>()
                                           : Some(Arc<DescriptionMarkup>::make(parse_description_markup(view_.description.as_str())));
        }
        view_.web_url = rstd::move(result.f_web_url);
        view_.external_id = rstd::move(result.f_external_id);
        view_.metadata.clear();
        view_.property_schema = rstd::move(result.f_user_properties_schema);
        constexpr rstd::json::FormatOptions json_format { .pretty = true, .indent = usize(2) };
        if (!result.f_metadata.is_empty()) {
            rstd::json::Map values;
            for (auto [key, value] : result.f_metadata.iter())
                values.insert(key->clone(), rstd::json::Value::String(value->clone()));
            view_.metadata = rstd::json::to_string(rstd::json::Value::Object(rstd::move(values)), json_format);
        }
        if (read_edit_revision_ == edit_revision_ && !pending_edit(false) && !pending_edit(true)) {
            if (view_.overrides != result.f_user_property_overrides || !view_.property_pending.is_empty())
                ++view_.property_revision;
            if (view_.overrides != result.f_user_property_overrides) {
                view_.overrides = rstd::move(result.f_user_property_overrides);
                auto parsed = rstd::json::from_str(view_.overrides.as_str());
                view_.parsed_overrides = parsed
                                             ? Some(Arc<rstd::json::Value>::make(rstd::move(parsed).unwrap()))
                                             : None<Arc<rstd::json::Value>>();
            }
            view_.property_pending.clear();
            edit_readback_ = false;
        }
        view_.size = result.f_size;
        view_.loaded = true;
    }

  public:
    DetailFeed(RuntimeHandle runtime, vui::FrameWaker wake)
        : runtime_(rstd::move(runtime)), wake_(rstd::move(wake)) {}

    // The window thread updates the borrowed session before draining the feed.
    void activate(const ControlSession *session, u64 generation) {
        if (closed_ || (session_ == session && generation_ == generation))
            return;
        if (generation_ != generation)
            unsubscribe_accepted_ = false;
        display_write_ = None();
        display_queue_.clear();
        edit_write_ = None();
        edit_queue_.clear();
        ++selection_;
        session_ = session;
        generation_ = generation;
        if (view_.row)
            select(view_.row.take());
    }

    void open(LibrarySnapshot::Row row) {
        if (closed_ || !row || row->id.is_empty() ||
            (view_.row && (*view_.row)->id.as_str() == row->id.as_str()))
            return;
        ++selection_;
        unsubscribe_accepted_ = false;
        select(Some(rstd::move(row)));
    }

    void dismiss() {
        if (closed_ || !view_.row)
            return;
        ++selection_;
        unsubscribe_accepted_ = false;
        select(None());
    }

    void refresh() {
        if (closed_ || !session_ || !view_.row)
            return;
        if (pending_edit(false) || pending_edit(true)) {
            edit_readback_ = true;
            return;
        }
        if (view_.loading)
            return;
        view_.loading = true;
        view_.error.clear();
        dirty_ = true;
        (void)wake_.request();
    }

    void refresh(ref<str> id) {
        if (view_.row && (*view_.row)->id.as_str() == id)
            refresh();
    }

    void edit_property(ref<str> id, WallpaperPropertyEdit edit) {
        if (closed_ || !session_ || !view_.loaded || (view_.loading && view_.property_pending.is_empty()) || !view_.error.is_empty() ||
            !view_.row || (*view_.row)->id.as_str() != id || edit.key.is_empty() || pending_edit(true))
            return;
        bool replaced {};
        for (auto &displayed : view_.property_pending) {
            if (displayed.key != edit.key)
                continue;
            if (displayed.value == edit.value)
                return;
            displayed.value = edit.value.clone();
            replaced = true;
            break;
        }
        if (!replaced)
            view_.property_pending.push(copy_property(edit));
        bool coalesced {};
        for (auto &job : edit_queue_) {
            if (!current_edit(job) || !job.property || job.property->key != edit.key)
                continue;
            job.property = Some(rstd::move(edit));
            coalesced = true;
            break;
        }
        if (!coalesced) {
            edit_queue_.push({ String::make(id), generation_, selection_, Some(rstd::move(edit)), {} });
        }
        ++edit_revision_;
        dirty_ = true;
        (void)wake_.request();
    }

    void edit_preset(ref<str> wallpaper_id, WallpaperPresetCommand command) {
        if (closed_ || !session_ || !view_.row || (*view_.row)->id.as_str() != wallpaper_id || pending_edit(true))
            return;
        using Kind = WallpaperPresetOperation;
        const bool needs_current = command.operation == Kind::Save || command.operation == Kind::Update || command.operation == Kind::Apply;
        if ((needs_current && (!view_.loaded || view_.loading || !view_.error.is_empty())) ||
            (command.operation != Kind::List && command.operation != Kind::Save && command.preset_id <= i64())) {
            preset_receipt(command, false);
            dirty_ = true;
            (void)wake_.request();
            return;
        }
        if (command.operation == Kind::Save || command.operation == Kind::Rename) {
            auto name = String::make(command.name.as_str().trim());
            if (name.is_empty()) {
                preset_receipt(command, false);
                dirty_ = true;
                (void)wake_.request();
                return;
            }
            command.name = rstd::move(name);
        }
        presets_.receipt = None();
        if (command.operation == Kind::List)
            presets_.list_failed = false;
        edit_queue_.push({ String::make(wallpaper_id), generation_, selection_, {}, Some(rstd::move(command)) });
        dirty_ = true;
        (void)wake_.request();
    }

    auto take_property_failure() -> Option<String> { return property_failure_.take(); }

    void edit_display(ref<str> wallpaper_id, WallpaperDisplayEdit edit) {
        if (!session_ || !view_.loaded || !view_.row || (*view_.row)->id.as_str() != wallpaper_id)
            return;
        using Field = WallpaperDisplayEdit::Field;
        if (edit.field == Field::Colors) {
            const auto existing = optimistic_colors();
            if (!existing)
                return;
            auto colors = *existing;
            edit.color.apply(colors);
            if (colors != *existing)
                queue_display_edit(wallpaper_id, None(), Some(colors));
            return;
        }
        auto existing = optimistic_layout();
        Option<LayoutPreferences> replacement;
        if (edit.field != Field::Clear) {
            auto layout = existing ? LayoutPreferences(*existing) : wallpaper_layout_defaults();
            if (layout.fill_mode == FillMode::Unknown)
                layout.fill_mode = FillMode::Crop;
            if (layout.rotation == Rotation::Unknown)
                layout.rotation = Rotation::Normal;
            if (layout.flip == Flip::Unknown)
                layout.flip = Flip::None;
            if (!layout.location_set)
                layout.location = { u32(50), u32(50) };
            layout.location_set = true;
            switch (edit.field) {
            case Field::Fill:
                layout.fill_mode = edit.fill_mode;
                break;
            case Field::Horizontal:
                layout.location.x = rstd::cmp::min(edit.percent, u32(100));
                break;
            case Field::Vertical:
                layout.location.y = rstd::cmp::min(edit.percent, u32(100));
                break;
            case Field::Rotation:
                layout.rotation = edit.rotation;
                break;
            case Field::Flip:
                layout.flip = edit.flip;
                break;
            case Field::Clear:
            case Field::Colors:
                break;
            }
            replacement = Some(layout);
        }
        if (replacement != existing)
            queue_display_edit(wallpaper_id, replacement, None());
    }

  private:
    void queue_display_edit(ref<str> wallpaper_id, Option<LayoutPreferences> layout, Option<WallpaperColors> colors) {
        bool coalesced = false;
        for (auto &job : display_queue_) {
            if (!current_display_job(job) || bool(job.colors) != bool(colors))
                continue;
            job.layout = layout;
            job.colors = colors;
            job.selection = selection_;
            coalesced = true;
            break;
        }
        if (!coalesced)
            display_queue_.push(DisplayJob { String::make(wallpaper_id), generation_, selection_, layout, colors });
        dirty_ = true;
        (void)wake_.request();
    }

  public:
    auto take_display_failed() -> bool { return rstd::exchange(display_failed_, false); }

    void mutate(const ControlSession *session, u64 generation, WallpaperDetailOperation operation, ref<str> id) {
        auto &slot = pending(operation);
        if (closed_ || !session || session != session_ || generation != generation_ || slot ||
            !view_.row || (*view_.row)->id.as_str() != id)
            return;
        const auto &row = **view_.row;
        using Payload = control::M_Request::C_o_payload;
        control::M_Request wire {};
        if (operation == WallpaperDetailOperation::Remove) {
            if (row.removal == WallpaperRemoval::None)
                return;
            auto request = Box<control::M_WallpaperRemoveRequest>::make();
            request->f_wallpaper_id = String::make(id);
            wire.o_payload = Some(Payload::make_wallpaper_remove(rstd::move(request)));
        } else {
            if (!row.supports_item_unsubscribe || unsubscribe_accepted_)
                return;
            auto request = Box<control::M_WallpaperUnsubscribeRequest>::make();
            request->f_wallpaper_id = String::make(id);
            wire.o_payload = Some(Payload::make_wallpaper_unsubscribe(rstd::move(request)));
        }
        slot.insert(Mutation { start(rstd::move(wire)), String::make(id), generation, selection_ });
        dirty_ = true;
        (void)wake_.request();
    }

    auto drain_mutation(WallpaperDetailOperation operation) -> Option<WallpaperDetailResult> {
        auto &slot = pending(operation);
        if (!slot)
            return None();
        auto result = slot->request.inbox->lock().unwrap()->take();
        if (!result)
            return None();
        auto write = slot.take().unwrap();
        auto reply = rstd::move(result).unwrap();
        dirty_ = true;
        using Status = WallpaperDetailStatus;
        const bool remove = operation == WallpaperDetailOperation::Remove;
        const bool current = selection_ == write.selection && view_.row &&
                             (*view_.row)->id.as_str() == write.wallpaper_id.as_str();
        if (!remove && !current)
            return None();
        if (write.generation != generation_)
            return Some(WallpaperDetailResult { Status::Unconfirmed, {} });
        if (reply.is_err()) {
            auto error = rstd::move(reply).unwrap_err();
            if (error.kind == ControlErrorKind::Rejected || error.kind == ControlErrorKind::InvalidRequest ||
                error.kind == ControlErrorKind::QueueFull)
                return Some(WallpaperDetailResult { Status::Failed, rstd::move(error.message) });
            return Some(WallpaperDetailResult { Status::Unconfirmed, {} });
        }
        const auto &payload = reply->o_payload;
        if (remove) {
            if (!payload || !payload->is_wallpaper_remove() ||
                payload->as_wallpaper_remove()->f_removed_count != u32(1))
                return Some(WallpaperDetailResult { Status::Unconfirmed, {} });
            if (current)
                dismiss();
        } else {
            if (!payload || !payload->is_wallpaper_unsubscribe())
                return Some(WallpaperDetailResult { Status::Unconfirmed, {} });
            unsubscribe_accepted_ = true;
        }
        return Some(WallpaperDetailResult { Status::Succeeded, {} });
    }

    auto drain() -> Option<DetailSnapshot::Ptr> {
        if (closed_)
            return None();
        if (retiring_ && *retiring_->done->lock().unwrap())
            retiring_ = None();
        if (active_) {
            auto reply = active_->inbox->lock().unwrap()->take();
            if (reply) {
                active_ = None();
                complete(rstd::move(reply).unwrap());
            }
        }
        drain_edits();
        start_queued();
        drain_display_edits();
        if (!rstd::exchange(dirty_, false))
            return None();
        WallpaperPresetView preset_view { .loaded = presets_.loaded, .list_failed = presets_.list_failed, .busy = pending_edit(true) };
        for (const auto &item : presets_.items)
            preset_view.items.push({ item.id, item.name.clone() });
        if (const auto &receipt = presets_.receipt)
            preset_view.receipt = Some(WallpaperPresetReceipt { receipt->serial, receipt->operation, receipt->preset_id, receipt->succeeded, receipt->confirmation_required, receipt->renderer_update_failed, receipt->error.clone() });
        Vec<WallpaperPropertyEdit> property_pending;
        for (const auto &edit : view_.property_pending)
            property_pending.push(copy_property(edit));
        return Some(DetailSnapshot::Ptr::make(DetailSnapshot {
            .row = view_.row.clone(),
            .loading = view_.loading,
            .loaded = view_.loaded,
            .removing = removing_.is_some(),
            .unsubscribed = unsubscribe_accepted_,
            .error = view_.error.clone(),
            .description = view_.description.clone(),
            .description_markup = view_.description_markup.clone(),
            .web_url = view_.web_url.clone(),
            .external_id = view_.external_id.clone(),
            .metadata = view_.metadata.clone(),
            .overrides = view_.overrides.clone(),
            .parsed_overrides = view_.parsed_overrides.clone(),
            .property_schema = view_.property_schema.clone(),
            .property_pending = rstd::move(property_pending),
            .property_revision = view_.property_revision,
            .selection = selection_,
            .properties_busy = pending_edit(false),
            .presets = WallpaperPresetView::Ptr::make(rstd::move(preset_view)),
            .size = view_.size,
            .wallpaper_layout = optimistic_layout(),
            .wallpaper_colors = optimistic_colors(),
        }));
    }

    auto close() -> coro<void> {
        closed_ = true;
        if (display_write_ || !display_queue_.is_empty()) {
            (void)co_await rstd::async::timeout(
                rstd::async::into_future(flush_display_edits()),
                rstd::time::Duration::from_millis(u64(750)));
            display_queue_.clear();
        }
        session_ = nullptr;
        view_ = {};
        if (auto active = active_.take()) {
            active->task.abort();
            (void)co_await rstd::move(active->task);
        }
        if (auto retiring = retiring_.take())
            (void)co_await rstd::move(retiring->task);
        if (auto removing = removing_.take()) {
            removing->request.task.abort();
            (void)co_await rstd::move(removing->request.task);
        }
        if (auto unsubscribing = unsubscribing_.take()) {
            unsubscribing->request.task.abort();
            (void)co_await rstd::move(unsubscribing->request.task);
        }
        if (auto edit = edit_write_.take()) {
            edit->request.task.abort();
            (void)co_await rstd::move(edit->request.task);
        }
    }
};
} // namespace waywallen::vui_ui
