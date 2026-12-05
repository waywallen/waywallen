export module waywallen.vui_ui:settings.page_feed;
import :backend.transport;
import :settings.exclusions_model;
import rstd;
import vui;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::async::AbortOnDropHandle;
using rstd::async::RuntimeHandle;
using rstd::async::coro;
using rstd::sync::Arc;
using rstd::sync::Mutex;
using rstd::time::Duration;

namespace waywallen::vui_ui {
export enum class SettingField {
    Reset, AnyWindow, Focused, Maximized, Fullscreen, SessionLocked, SessionInactive, GameMode, OnBattery,
    AnyWindowScope, FocusedScope, MaximizedScope, FullscreenScope, ResumeDelay, HideTray, DebugLogging,
    DuplicateRenderers, PointerForwarding, PluginUpdates, Blur, BlurRadius, Transition, TransitionDuration,
    WipeDirection, GrowX, GrowY, EnableAudio, AudioCapture, AudioOutput, Volume, MuteOtherAudio,
    AudioFade, QueueMode, RotationInterval,
    AddWindowExclusion, RemoveWindowExclusion,
};

export struct SettingsEdit {
    SettingField field;
    u32 value{};
    String text;
};

export auto window_exclusion_edit(bool add, WindowExclusionBucket bucket, String text) -> SettingsEdit {
    return {add ? SettingField::AddWindowExclusion : SettingField::RemoveWindowExclusion,
            u32(unsigned(bucket)), rstd::move(text)};
}

export struct SettingsValues {
    u32 action[8] {u32(0), u32(0), u32(0), u32(2), u32(3), u32(3), u32(0), u32(0)};
    u32 scope[4] {};
    u32 resume_delay{250}, blur_radius{30}, transition_kind{}, transition_duration{500}, wipe_direction{},
        grow_x{50}, grow_y{50}, volume{100}, audio_fade{500}, queue_mode{}, rotation_interval{};
    bool hide_tray{}, debug_log{}, duplicate_renderers{}, pointer_forwarding{true}, plugin_updates{true},
        blur{}, audio{true}, audio_capture{true}, mute_other_audio{};
};

export struct SettingsDevice { String id, label; };

export struct SettingsSnapshot {
    using Ptr = Arc<SettingsSnapshot>;

    SettingsValues values;
    WindowExclusionRules exclusions;
    String output, log_directory, autostart_unavailable, error;
    Vec<SettingsDevice> outputs;
    bool loaded{}, ww_log_active{}, autostart_supported{}, autostart{}, autostart_busy{};
};

export using PluginSettingValues = rstd::collections::BTreeMap<String, String>;

export struct PluginSettingsReceipt {
    u64 ticket;
    bool accepted;
    String error;
};

namespace {
using SettingsRequest = control::M_Request;
using SettingsPayload = SettingsRequest::C_o_payload;
using SettingsReply = Result<control::M_Response, ControlError>;

constexpr unsigned replay_first = static_cast<unsigned>(SettingField::AnyWindow);
constexpr unsigned scope_first = static_cast<unsigned>(SettingField::AnyWindowScope);

auto queue_code(u32 value) -> ref<str> {
    if (value == u32(1)) return "shuffle"_str;
    if (value == u32(2)) return "random"_str;
    return "sequential"_str;
}

auto replay_index(SettingField field, unsigned first, unsigned count) -> Option<unsigned> {
    const auto value = static_cast<unsigned>(field);
    return value >= first && value < first + count ? Some(value - first) : None<unsigned>();
}

auto exclusion_edit(SettingField field) -> bool {
    return field == SettingField::AddWindowExclusion || field == SettingField::RemoveWindowExclusion;
}

auto change_exclusions(WindowExclusionRules& rules, const SettingsEdit& edit) -> bool {
    if (edit.value >= u32(4)) return false;
    const auto bucket = WindowExclusionBucket(edit.value.to_primitive());
    return edit.field == SettingField::AddWindowExclusion ? rules.add(bucket, edit.text.as_str())
                                                         : rules.remove(bucket, edit.text.as_str());
}

void preview(SettingsValues& config, String& output, WindowExclusionRules& exclusions, const SettingsEdit& edit) {
    if (auto index = replay_index(edit.field, replay_first, 8)) {
        config.action[*index] = edit.value;
        if (*index < 4) config.scope[*index] = u32(edit.value == u32(1) || edit.value == u32(3));
        return;
    }
    if (auto index = replay_index(edit.field, scope_first, 4)) {
        config.scope[*index] = edit.value;
        return;
    }
    const bool checked = edit.value != u32(0);
    switch (edit.field) {
    case SettingField::Reset: config = {}; output.clear(); exclusions = {}; break;
    case SettingField::ResumeDelay: config.resume_delay = edit.value; break;
    case SettingField::HideTray: config.hide_tray = checked; break;
    case SettingField::DebugLogging: config.debug_log = checked; break;
    case SettingField::DuplicateRenderers: config.duplicate_renderers = checked; break;
    case SettingField::PointerForwarding: config.pointer_forwarding = checked; break;
    case SettingField::PluginUpdates: config.plugin_updates = checked; break;
    case SettingField::Blur: config.blur = checked; break;
    case SettingField::BlurRadius: config.blur_radius = edit.value; break;
    case SettingField::Transition: config.transition_kind = edit.value; break;
    case SettingField::TransitionDuration: config.transition_duration = edit.value; break;
    case SettingField::WipeDirection: config.wipe_direction = edit.value * u32(45); break;
    case SettingField::GrowX: config.grow_x = edit.value; break;
    case SettingField::GrowY: config.grow_y = edit.value; break;
    case SettingField::EnableAudio: config.audio = checked; break;
    case SettingField::AudioCapture: config.audio_capture = checked; break;
    case SettingField::AudioOutput: output = edit.text.clone(); break;
    case SettingField::Volume: config.volume = edit.value; break;
    case SettingField::MuteOtherAudio: config.mute_other_audio = checked; break;
    case SettingField::AudioFade: config.audio_fade = edit.value; break;
    case SettingField::QueueMode: config.queue_mode = edit.value; break;
    case SettingField::RotationInterval: config.rotation_interval = edit.value; break;
    case SettingField::AddWindowExclusion:
    case SettingField::RemoveWindowExclusion: (void)change_exclusions(exclusions, edit); break;
    default: break;
    }
}

auto unpack(const control::M_GlobalSettings& g) -> SettingsValues {
    SettingsValues out;
    if (g.f_auto_replay) {
        const auto& p = **g.f_auto_replay;
        const i32 actions[] {p.f_any_window, p.f_focused, p.f_maximized, p.f_fullscreen,
            p.f_session_locked, p.f_session_inactive, p.f_gamemode, p.f_on_battery};
        const i32 scopes[] {p.f_any_window_scope, p.f_focused_scope, p.f_maximized_scope, p.f_fullscreen_scope};
        for (unsigned i = 0; i < 8; ++i) out.action[i] = u32(actions[i].to_primitive());
        for (unsigned i = 0; i < 4; ++i) out.scope[i] = u32(scopes[i].to_primitive());
        out.resume_delay = p.f_resume_delay_ms ? *p.f_resume_delay_ms : u32(250);
    }
    if (g.f_pause_effect) {
        const auto& p = **g.f_pause_effect;
        out.blur = p.f_kind == i32(1);
        if (p.f_blur) out.blur_radius = (*p.f_blur)->f_radius;
    }
    if (g.f_transition) {
        const auto& t = **g.f_transition;
        out.transition_kind = u32(t.f_kind.to_primitive());
        out.transition_duration = t.f_duration_ms;
        out.wipe_direction = t.f_angle;
        out.grow_x = t.f_origin_x;
        out.grow_y = t.f_origin_y;
    }
    if (g.f_renderer) {
        const auto& r = **g.f_renderer;
        out.audio = r.f_enable_audio ? *r.f_enable_audio : true;
        out.volume = r.f_volume ? *r.f_volume : u32(100);
    }
    const auto queue = g.f_queue_mode.as_str();
    out.queue_mode = u32(queue == "shuffle"_str ? 1 : queue == "random"_str ? 2 : 0);
    out.rotation_interval = g.f_rotation_secs;
    out.audio_fade = g.f_audio_fade_ms;
    out.audio_capture = g.f_audio_capture_enabled;
    out.mute_other_audio = g.f_mute_when_other_audio && *g.f_mute_when_other_audio;
    out.hide_tray = g.f_hide_tray_icon;
    out.debug_log = g.f_debug_logging_enabled;
    out.duplicate_renderers = g.f_duplicate_renderers_for_same_wallpaper;
    out.pointer_forwarding = g.f_pointer_forwarding_enabled;
    out.plugin_updates = !g.f_disable_plugin_update_notifications;
    return out;
}

auto unpack_output(const control::M_GlobalSettings& global) -> String {
    if (global.f_renderer && (*global.f_renderer)->f_audio_output)
        return (*global.f_renderer)->f_audio_output->clone();
    return {};
}

auto unpack_exclusions(const control::M_GlobalSettings& global) -> WindowExclusionRules {
    if (!global.f_auto_replay || !(*global.f_auto_replay)->f_window_exclusions) return {};
    const auto& exclusions = **(*global.f_auto_replay)->f_window_exclusions;
    return {{exclusions.f_application_ids.clone(), exclusions.f_application_id_patterns.clone(),
             exclusions.f_titles.clone(), exclusions.f_title_patterns.clone()}};
}

auto pack_exclusions(const WindowExclusionRules& rules) -> Box<control::M_WindowExclusions> {
    auto exclusions = Box<control::M_WindowExclusions>::make();
    exclusions->f_application_ids = rules.rules(WindowExclusionBucket::ApplicationId).clone();
    exclusions->f_application_id_patterns = rules.rules(WindowExclusionBucket::ApplicationPattern).clone();
    exclusions->f_titles = rules.rules(WindowExclusionBucket::WindowTitle).clone();
    exclusions->f_title_patterns = rules.rules(WindowExclusionBucket::TitlePattern).clone();
    return exclusions;
}

void write_settings(control::M_GlobalSettings& g, const SettingsValues& value, String output,
                    const WindowExclusionRules& rules, slice<SettingsEdit> edits, bool reset) {
    const auto wanted = [edits, reset](SettingField field) {
        if (reset) return true;
        for (const auto& edit : edits) if (edit.field == field) return true;
        return false;
    };
    const bool write_exclusions = wanted(SettingField::AddWindowExclusion) || wanted(SettingField::RemoveWindowExclusion);
    bool replay = write_exclusions || wanted(SettingField::ResumeDelay);
    for (const auto& edit : edits)
        replay = replay || bool(replay_index(edit.field, replay_first, 8)) || bool(replay_index(edit.field, scope_first, 4));
    if (replay) {
        const bool fresh = !g.f_auto_replay;
        if (fresh) g.f_auto_replay = Some(Box<control::M_AutoReplayPolicy>::make());
        auto& p = **g.f_auto_replay;
        i32* actions[] {&p.f_any_window, &p.f_focused, &p.f_maximized, &p.f_fullscreen,
            &p.f_session_locked, &p.f_session_inactive, &p.f_gamemode, &p.f_on_battery};
        i32* scopes[] {&p.f_any_window_scope, &p.f_focused_scope, &p.f_maximized_scope, &p.f_fullscreen_scope};
        for (unsigned i = 0; i < 8; ++i) if (fresh || wanted(SettingField(replay_first + i)))
            *actions[i] = i32(value.action[i].to_primitive());
        for (unsigned i = 0; i < 4; ++i)
            if (fresh || wanted(SettingField(scope_first + i)) || wanted(SettingField(replay_first + i)))
                *scopes[i] = i32(value.scope[i].to_primitive());
        if (fresh || wanted(SettingField::ResumeDelay)) p.f_resume_delay_ms = Some(u32(value.resume_delay));
        if (write_exclusions) p.f_window_exclusions = Some(pack_exclusions(rules));
    }
    if (wanted(SettingField::Blur) || wanted(SettingField::BlurRadius)) {
        const bool fresh = !g.f_pause_effect;
        if (fresh) g.f_pause_effect = Some(Box<control::M_PauseEffectConfig>::make());
        auto& pause = **g.f_pause_effect;
        if (fresh || wanted(SettingField::Blur)) pause.f_kind = i32(value.blur ? 1 : 0);
        if (!pause.f_blur || wanted(SettingField::BlurRadius)) {
            if (!pause.f_blur) pause.f_blur = Some(Box<control::M_BlurEffectConfig>::make());
            (*pause.f_blur)->f_radius = value.blur_radius;
        }
    }
    if (wanted(SettingField::Transition) || wanted(SettingField::TransitionDuration) || wanted(SettingField::WipeDirection)
        || wanted(SettingField::GrowX) || wanted(SettingField::GrowY)) {
        const bool fresh = !g.f_transition;
        if (fresh) g.f_transition = Some(Box<control::M_TransitionConfig>::make());
        auto& t = **g.f_transition;
        if (fresh || wanted(SettingField::Transition)) t.f_kind = i32(value.transition_kind.to_primitive());
        if (fresh || wanted(SettingField::TransitionDuration)) t.f_duration_ms = value.transition_duration;
        if (fresh || wanted(SettingField::WipeDirection)) t.f_angle = value.wipe_direction;
        if (fresh || wanted(SettingField::GrowX)) t.f_origin_x = value.grow_x;
        if (fresh || wanted(SettingField::GrowY)) t.f_origin_y = value.grow_y;
    }
    if (wanted(SettingField::EnableAudio) || wanted(SettingField::Volume) || wanted(SettingField::AudioOutput)) {
        if (!g.f_renderer) g.f_renderer = Some(Box<control::M_GlobalRendererSettings>::make());
        auto& renderer = **g.f_renderer;
        if (wanted(SettingField::EnableAudio)) renderer.f_enable_audio = Some(bool(value.audio));
        if (wanted(SettingField::Volume)) renderer.f_volume = Some(u32(value.volume));
        if (wanted(SettingField::AudioOutput)) renderer.f_audio_output = Some(rstd::move(output));
    }
    if (wanted(SettingField::QueueMode)) g.f_queue_mode = String::make(queue_code(value.queue_mode));
    if (wanted(SettingField::RotationInterval)) g.f_rotation_secs = value.rotation_interval;
    if (wanted(SettingField::AudioFade)) g.f_audio_fade_ms = value.audio_fade;
    if (wanted(SettingField::AudioCapture)) g.f_audio_capture_enabled = value.audio_capture;
    if (wanted(SettingField::MuteOtherAudio)) g.f_mute_when_other_audio = Some(bool(value.mute_other_audio));
    if (wanted(SettingField::HideTray)) g.f_hide_tray_icon = value.hide_tray;
    if (wanted(SettingField::DebugLogging)) g.f_debug_logging_enabled = value.debug_log;
    if (wanted(SettingField::DuplicateRenderers)) g.f_duplicate_renderers_for_same_wallpaper = value.duplicate_renderers;
    if (wanted(SettingField::PointerForwarding)) g.f_pointer_forwarding_enabled = value.pointer_forwarding;
    if (wanted(SettingField::PluginUpdates)) g.f_disable_plugin_update_notifications = !value.plugin_updates;
}
} // namespace

export class SettingsFeed {
    enum class Op { Read, Prepare, Write, PreparePlugin, WritePlugin, ReadAutostart, SetAutostart, ReadAudio };
    using Inbox = Arc<Mutex<Option<SettingsReply>>>;
    struct Pending { Op op; u64 sequence; Inbox inbox; AbortOnDropHandle<void> task; };
    struct PluginWrite { u64 ticket; String component; PluginSettingValues edits; };
    using Timer = Arc<Mutex<bool>>;

    RuntimeHandle runtime_;
    vui::FrameWaker wake_;
    const ControlSession* session_{};
    u64 generation_{}, event_sequence_{};
    SettingsSnapshot view_;
    Vec<SettingsEdit> queued_, writing_;
    Option<PluginWrite> plugin_write_;
    Vec<PluginSettingsReceipt> plugin_receipts_;
    u64 plugin_ticket_{};
    Option<Pending> pending_;
    Option<bool> login_target_;
    Option<AbortOnDropHandle<void>> debounce_;
    Option<Timer> timer_;
    bool dirty_{true}, send_edits_{}, read_settings_{}, read_autostart_{}, read_audio_{}, requested_{}, closed_{};

    static auto await_reply(coro<SettingsReply> request, Inbox inbox, vui::FrameWaker wake) -> coro<void> {
        auto reply = co_await rstd::move(request);
        *inbox->lock().unwrap() = Some(rstd::move(reply));
        (void)wake.request();
    }

    static auto debounce(Timer timer, vui::FrameWaker wake) -> coro<void> {
        co_await rstd::async::sleep(Duration::from_millis(u64(200)));
        *timer->lock().unwrap() = true;
        (void)wake.request();
    }

    void publish() { dirty_ = true; (void)wake_.request(); }

    void request(Op op, SettingsPayload payload) {
        SettingsRequest msg;
        msg.o_payload = Some(rstd::move(payload));
        auto inbox = Inbox::make(None());
        auto task = runtime_.spawn(await_reply(session_->request(rstd::move(msg)), inbox.clone(), wake_));
        pending_.insert(Pending{op, event_sequence_, rstd::move(inbox), AbortOnDropHandle(rstd::move(task))});
    }

    void pump() {
        if (!session_ || pending_) return;
        if (auto enabled = login_target_.take()) {
            auto setting = Box<control::M_AutostartSetRequest>::make();
            setting->f_enabled = *enabled;
            request(Op::SetAutostart, SettingsPayload::make_autostart_set(rstd::move(setting)));
        } else if (send_edits_ && !queued_.is_empty()) {
            send_edits_ = false;
            request(Op::Prepare, SettingsPayload::make_settings_get(Box<control::M_SettingsGetRequest>::make()));
        } else if (plugin_write_) {
            request(Op::PreparePlugin, SettingsPayload::make_settings_get(Box<control::M_SettingsGetRequest>::make()));
        } else if (rstd::exchange(read_settings_, false)) {
            request(Op::Read, SettingsPayload::make_settings_get(Box<control::M_SettingsGetRequest>::make()));
        } else if (rstd::exchange(read_autostart_, false)) {
            view_.autostart_busy = true;
            request(Op::ReadAutostart, SettingsPayload::make_autostart_get(Box<control::M_AutostartGetRequest>::make()));
        } else if (rstd::exchange(read_audio_, false)) {
            request(Op::ReadAudio, SettingsPayload::make_audio_output_list(Box<control::M_AudioOutputListRequest>::make()));
        }
    }

    void accept(const control::M_GlobalSettings& global) {
        view_.values = unpack(global);
        view_.output = unpack_output(global);
        view_.exclusions = unpack_exclusions(global);
        for (const auto& edit : writing_) preview(view_.values, view_.output, view_.exclusions, edit);
        for (const auto& edit : queued_) preview(view_.values, view_.output, view_.exclusions, edit);
        view_.loaded = true;
    }

    void complete(Op op, u64 sequence, SettingsReply reply) {
        publish();
        if (op == Op::PreparePlugin || op == Op::WritePlugin) {
            complete_plugin(op, sequence, rstd::move(reply));
            return;
        }
        if (op == Op::Write) {
            writing_.clear();
            read_settings_ = true;
        }
        if (op == Op::SetAutostart || op == Op::ReadAutostart) view_.autostart_busy = false;
        if (!reply) {
            if (op == Op::ReadAudio) { view_.outputs.clear(); return; }
            if (op == Op::Prepare) { queued_.clear(); read_settings_ = true; }
            if (op == Op::SetAutostart) read_autostart_ = true;
            view_.error = rstd::move(reply).unwrap_err().message;
            return;
        }
        auto& payload = *reply->o_payload;
        if (op == Op::Read || op == Op::Prepare) {
            auto& latest = *payload.as_settings_get();
            view_.log_directory = latest.f_log_dir.clone();
            view_.ww_log_active = latest.f_ww_log_active;
            if (op == Op::Read) {
                if (latest.f_global && sequence == event_sequence_) accept(**latest.f_global);
                return;
            }
            if (sequence != event_sequence_) { send_edits_ = true; return; }
            if (!latest.f_global) { queued_.clear(); return; }
            auto next = unpack(**latest.f_global);
            auto output = unpack_output(**latest.f_global);
            auto exclusions = unpack_exclusions(**latest.f_global);
            bool reset{};
            for (const auto& edit : queued_) {
                preview(next, output, exclusions, edit);
                reset = reset || edit.field == SettingField::Reset;
            }
            write_settings(**latest.f_global, next, rstd::move(output), exclusions, queued_.as_slice(), reset);
            writing_ = rstd::exchange(queued_, {});
            auto replacement = Box<control::M_SettingsSetRequest>::make();
            replacement->f_global = rstd::move(latest.f_global);
            replacement->f_plugins = rstd::move(latest.f_plugins);
            request(Op::Write, SettingsPayload::make_settings_set(rstd::move(replacement)));
        } else if (op == Op::ReadAutostart) {
            const auto& login = *payload.as_autostart_get();
            view_.autostart = login.f_enabled;
            view_.autostart_supported = login.f_supported ? *login.f_supported : true;
            view_.autostart_unavailable = login.f_unavailable_reason.clone();
        } else if (op == Op::SetAutostart) {
            view_.autostart = payload.as_autostart_set()->f_enabled;
            read_autostart_ = true;
        } else if (op == Op::ReadAudio) {
            view_.outputs.clear();
            for (const auto& output : payload.as_audio_output_list()->f_outputs)
                view_.outputs.push({output->f_name.clone(), output->f_description.clone()});
        }
    }

    void finish_plugin(bool accepted, String error = {}) {
        if (auto edit = plugin_write_.take())
            plugin_receipts_.push({edit->ticket, accepted, rstd::move(error)});
    }

    void complete_plugin(Op op, u64 sequence, SettingsReply reply) {
        if (!plugin_write_) return;
        if (!reply) {
            finish_plugin(false, rstd::move(reply).unwrap_err().message);
            return;
        }
        if (op == Op::WritePlugin) {
            finish_plugin(true);
            return;
        }
        if (sequence != event_sequence_) return;

        auto& latest = *reply->o_payload->as_settings_get();
        if (!latest.f_global) {
            finish_plugin(false, "The daemon did not return the current settings."_Str);
            return;
        }
        auto& plugins = latest.f_plugins;
        const auto& name = plugin_write_->component;
        auto component = plugins.remove(name).unwrap_or_else([] {
            return Box<control::M_PluginSettings>::make();
        });
        for (auto [key, value] : rstd::move(plugin_write_->edits).into_iter())
            (void)component->f_values.insert(rstd::move(key), rstd::move(value));
        (void)plugins.insert(name.clone(), rstd::move(component));
        auto replacement = Box<control::M_SettingsSetRequest>::make();
        replacement->f_global = rstd::move(latest.f_global);
        replacement->f_plugins = rstd::move(plugins);
        request(Op::WritePlugin, SettingsPayload::make_settings_set(rstd::move(replacement)));
    }

public:
    SettingsFeed(RuntimeHandle runtime, vui::FrameWaker wake) : runtime_(rstd::move(runtime)), wake_(rstd::move(wake)) {}

    void activate(const ControlSession* session, u64 generation) {
        if (closed_ || (session == session_ && generation == generation_)) return;
        pending_ = None();
        debounce_ = None();
        timer_ = None();
        login_target_ = None();
        queued_.clear();
        writing_.clear();
        plugin_write_ = None();
        plugin_receipts_.clear();
        view_ = {};
        session_ = session;
        generation_ = generation;
        event_sequence_ = {};
        send_edits_ = false;
        read_settings_ = read_autostart_ = read_audio_ = requested_;
        publish();
        pump();
    }

    void consume(const Vec<control::M_Event>& events) {
        if (!session_) return;
        for (const auto& event : events) {
            if (!event.o_payload || !event.o_payload->is_settings_changed()) continue;
            const auto& changed = *event.o_payload->as_settings_changed();
            if (!changed.f_global) continue;
            ++event_sequence_;
            accept(**changed.f_global);
            publish();
        }
    }

    void refresh() {
        requested_ = true;
        read_settings_ = read_autostart_ = read_audio_ = true;
        view_.error.clear();
        pump();
        publish();
    }

    void edit(SettingsEdit edit) {
        if (!session_ || !view_.loaded) return;
        view_.error.clear();
        const bool window_rule = exclusion_edit(edit.field);
        if (window_rule) {
            if (!change_exclusions(view_.exclusions, edit)) return;
        } else {
            preview(view_.values, view_.output, view_.exclusions, edit);
        }
        if (edit.field == SettingField::Reset) queued_.clear();
        if (auto last = queued_.last_mut(); !window_rule && last && (*last)->field == edit.field) {
            **last = rstd::move(edit);
        } else {
            queued_.push(rstd::move(edit));
        }
        timer_ = Some(Timer::make(false));
        debounce_.insert(AbortOnDropHandle(runtime_.spawn(debounce(timer_->clone(), wake_))));
        publish();
    }

    void flush() {
        timer_ = None();
        debounce_ = None();
        if (!queued_.is_empty()) send_edits_ = true;
        pump();
    }

    auto set_plugin(String component, PluginSettingValues edits) -> u64 {
        if (!session_ || plugin_write_ || component.is_empty() || edits.is_empty()) return {};
        const auto ticket = ++plugin_ticket_;
        plugin_write_.insert(PluginWrite{ticket, rstd::move(component), rstd::move(edits)});
        // Commit any debounced global edits before preparing the component update.
        flush();
        publish();
        return ticket;
    }

    auto take_plugin_receipts() -> Vec<PluginSettingsReceipt> {
        return rstd::exchange(plugin_receipts_, Vec<PluginSettingsReceipt>{});
    }

    void set_autostart(bool enabled) {
        if (!session_ || !view_.autostart_supported || view_.autostart_busy) return;
        login_target_ = Some(enabled);
        view_.autostart = enabled;
        view_.autostart_busy = true;
        view_.error.clear();
        pump();
        publish();
    }

    auto drain() -> Option<SettingsSnapshot::Ptr> {
        if (closed_) return None();
        const bool debounce_done = timer_ && *(*timer_)->lock().unwrap();
        if (debounce_done) flush();
        if (pending_) {
            auto reply = pending_->inbox->lock().unwrap()->take();
            if (reply) {
                const auto op = pending_->op;
                const auto sequence = pending_->sequence;
                pending_ = None();
                complete(op, sequence, rstd::move(reply).unwrap());
            }
        }
        pump();
        if (!rstd::exchange(dirty_, false)) return None();
        SettingsSnapshot snapshot{ .values = view_.values, .exclusions = view_.exclusions.clone(), .output = view_.output.clone(),
            .log_directory = view_.log_directory.clone(), .autostart_unavailable = view_.autostart_unavailable.clone(),
            .error = view_.error.clone(), .loaded = view_.loaded, .ww_log_active = view_.ww_log_active,
            .autostart_supported = view_.autostart_supported, .autostart = view_.autostart,
            .autostart_busy = view_.autostart_busy };
        for (const auto& device : view_.outputs)
            snapshot.outputs.push({device.id.clone(), device.label.clone()});
        return Some(SettingsSnapshot::Ptr::make(rstd::move(snapshot)));
    }

    auto close() -> coro<void> {
        closed_ = true;
        session_ = nullptr;
        if (auto timer = debounce_.take()) { timer->abort(); (void)co_await rstd::move(*timer); }
        if (auto pending = pending_.take()) { pending->task.abort(); (void)co_await rstd::move(pending->task); }
    }
};
} // namespace waywallen::vui_ui
