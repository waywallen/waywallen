export module waywallen.vui_ui:plugins.settings_feed;
import :backend.transport;
import :plugins.setting_schema;
import :settings.page_feed;
import rstd;
import vui;
import waywallen.control;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::async::AbortOnDropHandle;
using rstd::async::RuntimeHandle;
using rstd::async::coro;
using rstd::sync::Arc;
using rstd::sync::Mutex;

namespace waywallen::vui_ui {
export struct PluginSettingsSnapshot {
    using Ptr = Arc<PluginSettingsSnapshot>;
    String component_name, error;
    Option<RendererSettingSchema::Ptr> schema;
    PluginSettingValues values = PluginSettingValues::make();
    bool connected {}, loading {}, loaded {}, dirty {}, saving {}, saved {};

    auto value(const RendererSetting &field) const -> ref<str> {
        if (auto stored = values.get(field.key))
            return (*stored)->as_str();
        return field.initial.as_str();
    }
};

export class PluginSettingsFeed {
    using Reply = Result<control::M_Response, ControlError>;
    using Inbox = Arc<Mutex<Option<Reply>>>;
    using Payload = control::M_Request::C_o_payload;
    struct Pending {
        Inbox result;
        AbortOnDropHandle<void> task;
        u64 sequence;
    };

    RuntimeHandle runtime_;
    vui::FrameWaker wake_;
    const ControlSession *session_ {};
    u64 generation_ {}, sequence_ {}, ticket_ {};
    PluginSettingsSnapshot view_;
    PluginSettingValues pending_ = PluginSettingValues::make();
    Option<Pending> read_;
    bool changed_ { true }, closed_ {};

    static auto request_result(coro<Reply> request, Inbox inbox, vui::FrameWaker wake) -> coro<void> {
        auto reply = co_await rstd::move(request);
        *inbox->lock().unwrap() = Some(rstd::move(reply));
        (void)wake.request();
    }

    void publish() {
        changed_ = true;
        (void)wake_.request();
    }

    void read_values() {
        if (!session_ || !view_.schema || read_)
            return;
        control::M_Request msg;
        msg.o_payload = Some(Payload::make_settings_get(Box<control::M_SettingsGetRequest>::make()));
        auto box = Inbox::make(None());
        auto task = runtime_.spawn(request_result(session_->request(rstd::move(msg)), box.clone(), wake_));
        read_ = Some(Pending { rstd::move(box), AbortOnDropHandle(rstd::move(task)), sequence_ });
        view_.loading = true;
        publish();
    }

    void fill_values(const control::M_SettingsGetResponse &response) {
        view_.values.clear();
        if (auto saved = response.f_plugins.get(view_.component_name))
            view_.values = (**saved)->f_values.clone();
        view_.loaded = true;
        view_.error.clear();
    }

  public:
    PluginSettingsFeed(RuntimeHandle runtime, vui::FrameWaker wake) : runtime_(rstd::move(runtime)), wake_(rstd::move(wake)) {}

    void activate(const ControlSession *session, u64 generation) {
        if (closed_ || (session == session_ && generation == generation_))
            return;
        session_ = session;
        generation_ = generation;
        sequence_ = {};
        read_ = None();
        view_.connected = session != nullptr;
        view_.loading = false;
        if (view_.saving) {
            view_.saving = false;
            ticket_ = {};
            view_.error = "backend disconnected"_Str;
        }
        if (!view_.loaded)
            read_values();
        publish();
    }

    void consume(const Vec<control::M_Event> &events) {
        if (!read_)
            return;
        for (const auto &event : events)
            if (event.o_payload && event.o_payload->is_settings_changed())
                ++sequence_;
    }

    void open(RendererSettingSchema::Ptr schema) {
        discard();
        view_.schema = Some(schema.clone());
        view_.component_name = schema->component_name.clone();
        read_values();
        publish();
    }

    void discard() {
        read_ = None();
        pending_.clear();
        const bool connected = view_.connected;
        view_ = {};
        view_.connected = connected;
        ticket_ = {};
        publish();
    }

    void edit(ref<str> key, String value) {
        if (!view_.loaded || view_.saving || !view_.schema)
            return;
        const auto *field = (*view_.schema)->field(key);
        if (!field)
            return;
        if (view_.value(*field) == value.as_str())
            (void)pending_.remove(key);
        else
            (void)pending_.insert(String::make(key), rstd::move(value));
        view_.dirty = !pending_.is_empty();
        publish();
    }

    void reset() {
        if (view_.saving)
            return;
        pending_.clear();
        view_.dirty = false;
        publish();
    }

    void apply(SettingsFeed &settings) {
        if (!session_ || !view_.loaded || view_.saving || pending_.is_empty())
            return;
        ticket_ = settings.set_plugin(view_.component_name.clone(), pending_.clone());
        if (ticket_ == u64())
            return;
        view_.error.clear();
        view_.saving = true;
        publish();
    }

    void accept(const PluginSettingsReceipt &result) {
        if (!view_.saving || result.ticket != ticket_)
            return;
        ticket_ = {};
        view_.saving = false;
        if (result.accepted) {
            pending_.clear();
            view_.dirty = false;
            view_.saved = true;
        } else
            view_.error = result.error.clone();
        publish();
    }

    auto drain() -> Option<PluginSettingsSnapshot::Ptr> {
        if (read_) {
            auto reply = read_->result->lock().unwrap()->take();
            if (reply) {
                const auto sequence = read_->sequence;
                read_ = None();
                view_.loading = false;
                changed_ = true;
                if (sequence != sequence_)
                    read_values();
                else if (reply->is_err())
                    view_.error = rstd::move(reply).unwrap().unwrap_err().message;
                else
                    fill_values(*(*reply)->o_payload->as_settings_get());
            }
        }
        if (!rstd::exchange(changed_, false))
            return None();
        PluginSettingsSnapshot result {
            .component_name = view_.component_name.clone(),
            .error = view_.error.clone(),
            .schema = view_.schema.clone(),
            .values = view_.values.clone(),
            .connected = view_.connected,
            .loading = view_.loading,
            .loaded = view_.loaded,
            .dirty = view_.dirty,
            .saving = view_.saving,
            .saved = view_.saved,
        };
        for (auto [key, value] : pending_.iter())
            (void)result.values.insert(key->clone(), value->clone());
        return Some(PluginSettingsSnapshot::Ptr::make(rstd::move(result)));
    }

    auto close() -> coro<void> {
        closed_ = true;
        session_ = nullptr;
        if (auto read = read_.take()) {
            read->task.abort();
            (void)co_await rstd::move(read->task);
        }
    }
};
} // namespace waywallen::vui_ui
