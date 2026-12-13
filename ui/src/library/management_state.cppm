export module waywallen.vui_ui:library.management_state;
import :backend.plugin_translation;
import :backend.transport;
import rstd;
import vui;
import waywallen.control;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::async::AbortOnDropHandle;
using rstd::async::RuntimeHandle;
using rstd::async::coro;
using rstd::collections::BTreeMap;
using rstd::sync::Arc;
using rstd::sync::Mutex;

export namespace waywallen::vui_ui {
using LibraryManagementValues = BTreeMap<String, String>;

struct LibraryManagementEntry {
    using Ptr = Arc<LibraryManagementEntry>;
    i64 id;
    String name, path, plugin;
    LibraryManagementValues settings;
};

struct LibraryManagementSetting {
    String key, default_value;
    PluginText label, description;
    control::E_SettingValueType type;
    Vec<String> choices;
    Vec<PluginText> choice_labels;
};

struct LibraryManagementSource {
    using Ptr = Arc<LibraryManagementSource>;
    String name;
    PluginText library_label, library_hint;
    Vec<LibraryManagementSetting> settings;
};

enum class LibraryManagementOperation { Add,
                                        Edit,
                                        Relocate,
                                        Remove,
                                        AutoDetect,
                                        Count };

struct LibraryManagementIntent {
    LibraryManagementOperation operation;
    i64 id {};
    String name, path, plugin;
    LibraryManagementValues settings = LibraryManagementValues::make();
};

struct LibraryManagementReceipt {
    using Ptr = Arc<LibraryManagementReceipt>;
    u64 ticket;
    bool accepted {};
    usize added {};
    String error;
};

struct LibraryManagementSnapshot {
    using Ptr = Arc<LibraryManagementSnapshot>;
    Vec<LibraryManagementEntry::Ptr> libraries;
    Vec<LibraryManagementSource::Ptr> sources;
    bool initialized {}, sources_ready {}, loading_sources {}, connected {};
    String source_error;

    auto source(ref<str> name) const -> Option<LibraryManagementSource::Ptr> {
        for (const auto &item : sources)
            if (item->name.as_str() == name)
                return Some(item.clone());
        return None();
    }

    auto busy(LibraryManagementOperation operation) const -> bool { return pending_[index(operation)]; }
    auto receipt(LibraryManagementOperation operation) const -> Option<LibraryManagementReceipt::Ptr> {
        return receipts_[index(operation)].clone();
    }

  private:
    friend class LibraryManagementFeed;
    static constexpr unsigned count = static_cast<unsigned>(LibraryManagementOperation::Count);
    static constexpr auto index(LibraryManagementOperation value) -> unsigned {
        return static_cast<unsigned>(value);
    }
    bool pending_[count] {};
    Option<LibraryManagementReceipt::Ptr> receipts_[count];
};

class LibraryManagementFeed {
    using Snapshot = LibraryManagementSnapshot;
    using Operation = LibraryManagementOperation;
    using Reply = Result<control::M_Response, ControlError>;
    using Inbox = Arc<Mutex<Option<Reply>>>;
    using Payload = control::M_Request::C_o_payload;

    struct Pending {
        Inbox inbox;
        AbortOnDropHandle<void> task;
        u64 ticket;
    };

    RuntimeHandle runtime_;
    vui::FrameWaker wake_;
    const ControlSession *session_ {};
    u64 generation_ {}, ticket_ {};
    Snapshot state_;
    Option<Pending> writes_[Snapshot::count];
    Option<Pending> sources_;
    bool source_refresh_ {}, sources_requested_ {}, dirty_ { true }, closed_ {};

    static auto receive(coro<Reply> request, Inbox inbox, vui::FrameWaker wake) -> coro<void> {
        auto reply = co_await rstd::move(request);
        *inbox->lock().unwrap() = Some(rstd::move(reply));
        (void)wake.request();
    }

    auto request(control::M_Request wire, u64 ticket = {}) -> Pending {
        auto inbox = Inbox::make(None());
        auto task = runtime_.spawn(receive(session_->request(rstd::move(wire)), inbox.clone(), wake_));
        return { rstd::move(inbox), AbortOnDropHandle(rstd::move(task)), ticket };
    }

    static auto entry(const control::M_LibraryInstance &wire) -> LibraryManagementEntry::Ptr {
        return LibraryManagementEntry::Ptr::make(LibraryManagementEntry {
            wire.f_id,
            wire.f_name.clone(),
            wire.f_path.clone(),
            wire.f_plugin_name.clone(),
            wire.f_settings.clone() });
    }

    void upsert(const control::M_LibraryInstance &wire) {
        if (wire.f_id <= i64())
            return;
        auto row = entry(wire);
        auto &list = state_.libraries;
        usize position {};
        while (position < list.len() && list[position]->id < wire.f_id)
            ++position;
        if (position < list.len() && list[position]->id == wire.f_id)
            list[position] = rstd::move(row);
        else
            list.insert(position, rstd::move(row));
        dirty_ = true;
    }

    void accept_sources(Reply reply) {
        state_.loading_sources = false;
        if (source_refresh_)
            return;
        if (reply.is_err()) {
            state_.source_error = rstd::move(reply).unwrap_err().message;
        } else if (reply->o_payload && reply->o_payload->is_source_list()) {
            state_.source_error = {};
            state_.sources_ready = true;
            state_.sources.clear();
            for (auto &wire : reply->o_payload->as_source_list()->f_sources) {
                LibraryManagementSource item;
                item.name = wire->f_name.clone();
                item.library_label = read_plugin_text(wire->f_library_label_text, wire->f_library_label.as_str());
                item.library_hint = read_plugin_text(wire->f_library_hint_text, wire->f_library_hint.as_str());
                for (auto &field : wire->f_library_settings) {
                    LibraryManagementSetting setting {
                        .key = field->f_key.clone(),
                        .default_value = field->f_default_value.clone(),
                        .label = read_plugin_text(field->f_label, field->f_label_key.as_str()),
                        .description = read_plugin_text(field->f_description, field->f_description_key.as_str()),
                        .type = static_cast<control::E_SettingValueType>(field->f_type.to_primitive()),
                        .choices = field->f_choices.clone()
                    };
                    for (auto &label : field->f_choice_labels)
                        setting.choice_labels.push(read_plugin_text(Some(rstd::move(label)), ""_str));
                    item.settings.push(rstd::move(setting));
                }
                state_.sources.push(LibraryManagementSource::Ptr::make(rstd::move(item)));
            }
        } else
            state_.source_error = "Unexpected source list reply"_Str;
        dirty_ = true;
    }

    static auto encode_intent(LibraryManagementIntent intent) -> Option<Payload> {
        switch (intent.operation) {
        case Operation::Add: {
            if (intent.path.is_empty() || intent.plugin.is_empty())
                return None();
            auto body = Box<control::M_LibraryAddRequest>::make();
            body->f_path = rstd::move(intent.path);
            body->f_plugin_name = rstd::move(intent.plugin);
            if (!intent.name.as_str().trim().is_empty())
                body->f_name = Some(String::make(intent.name.as_str().trim()));
            body->f_settings = rstd::move(intent.settings);
            return Some(Payload::make_library_add(rstd::move(body)));
        }
        case Operation::Edit: {
            if (intent.id <= i64() || intent.name.as_str().trim().is_empty())
                return None();
            auto body = Box<control::M_LibraryEditRequest>::make();
            body->f_id = intent.id;
            body->f_name = String::make(intent.name.as_str().trim());
            body->f_settings = rstd::move(intent.settings);
            return Some(Payload::make_library_edit(rstd::move(body)));
        }
        case Operation::Relocate: {
            if (intent.id <= i64() || intent.path.is_empty())
                return None();
            auto body = Box<control::M_LibraryRelocateRequest>::make();
            body->f_id = intent.id;
            body->f_path = rstd::move(intent.path);
            return Some(Payload::make_library_relocate(rstd::move(body)));
        }
        case Operation::Remove: {
            if (intent.id <= i64())
                return None();
            auto body = Box<control::M_LibraryRemoveRequest>::make();
            body->f_id = intent.id;
            return Some(Payload::make_library_remove(rstd::move(body)));
        }
        case Operation::AutoDetect:
            return Some(Payload::make_library_auto_detect(Box<control::M_LibraryAutoDetectRequest>::make()));
        case Operation::Count:
            break;
        }
        return None();
    }

    auto snapshot() const -> Snapshot::Ptr {
        Snapshot next;
        next.libraries = state_.libraries.clone();
        next.sources = state_.sources.clone();
        next.initialized = state_.initialized;
        next.sources_ready = state_.sources_ready;
        next.loading_sources = state_.loading_sources;
        next.connected = state_.connected;
        next.source_error = state_.source_error.clone();
        for (unsigned i = 0; i < Snapshot::count; ++i) {
            next.pending_[i] = state_.pending_[i];
            next.receipts_[i] = state_.receipts_[i].clone();
        }
        return Snapshot::Ptr::make(rstd::move(next));
    }

  public:
    LibraryManagementFeed(RuntimeHandle runtime, vui::FrameWaker wake)
        : runtime_(rstd::move(runtime)), wake_(rstd::move(wake)) {}

    void activate(const ControlSession *session, u64 generation) {
        if (closed_ || (session_ == session && generation_ == generation))
            return;
        if (generation_ != generation || (session_ && !session)) {
            for (auto &pending : writes_)
                pending = None();
            sources_ = None();
            state_ = {};
            source_refresh_ = sources_requested_;
        }
        session_ = session;
        generation_ = generation;
        state_.connected = session != nullptr;
        dirty_ = true;
    }

    void event(const control::M_Event &event) {
        if (closed_ || !event.o_payload)
            return;
        const auto &data = *event.o_payload;
        if (data.is_library_snapshot()) {
            state_.libraries.clear();
            for (const auto &row : data.as_library_snapshot()->f_libraries)
                upsert(*row);
            state_.initialized = true;
            dirty_ = true;
        } else if (data.is_library_changed() && data.as_library_changed()->f_library) {
            upsert(**data.as_library_changed()->f_library);
        } else if (data.is_library_removed()) {
            const auto id = data.as_library_removed()->f_id;
            const auto size = state_.libraries.len();
            state_.libraries.retain([id](const auto &row) {
                return row->id != id;
            });
            dirty_ |= size != state_.libraries.len();
        } else if (sources_requested_ && data.is_plugin_changed())
            refresh_sources();
    }

    void refresh_sources() {
        if (closed_)
            return;
        sources_requested_ = true;
        source_refresh_ = true;
        (void)wake_.request();
    }

    auto submit(LibraryManagementIntent intent) -> u64 {
        const unsigned i = Snapshot::index(intent.operation);
        if (closed_ || !session_ || i >= Snapshot::count || writes_[i])
            return {};
        auto payload = encode_intent(rstd::move(intent));
        if (!payload)
            return {};
        control::M_Request wire;
        wire.o_payload = rstd::move(payload);
        const auto ticket = ++ticket_;
        writes_[i].insert(request(rstd::move(wire), ticket));
        state_.pending_[i] = true;
        dirty_ = true;
        (void)wake_.request();
        return ticket;
    }

    auto drain() -> Option<Snapshot::Ptr> {
        if (closed_)
            return None();
        if (sources_) {
            if (auto reply = sources_->inbox->lock().unwrap()->take()) {
                sources_ = None();
                accept_sources(rstd::move(reply).unwrap());
            }
        }
        if (session_ && source_refresh_ && !sources_) {
            source_refresh_ = false;
            state_.loading_sources = true;
            state_.source_error = {};
            control::M_Request wire;
            wire.o_payload = Some(Payload::make_source_list(Box<control::M_SourceListRequest>::make()));
            sources_.insert(request(rstd::move(wire)));
            dirty_ = true;
        }
        for (unsigned i = 0; i < Snapshot::count; ++i) {
            auto &pending = writes_[i];
            if (!pending)
                continue;
            auto reply = pending->inbox->lock().unwrap()->take();
            if (!reply)
                continue;
            LibraryManagementReceipt result { .ticket = pending->ticket };
            if (reply->is_err())
                result.error = rstd::move(*reply).unwrap_err().message;
            else {
                result.accepted = true;
                const auto &payload = reply->unwrap().o_payload;
                if (payload && payload->is_library_auto_detect())
                    result.added = payload->as_library_auto_detect()->f_added.len();
            }
            pending = None();
            state_.pending_[i] = false;
            state_.receipts_[i] = Some(LibraryManagementReceipt::Ptr::make(rstd::move(result)));
            dirty_ = true;
        }
        return rstd::exchange(dirty_, false) ? Some(snapshot()) : None<Snapshot::Ptr>();
    }

    auto close() -> coro<void> {
        closed_ = true;
        session_ = nullptr;
        if (auto item = sources_.take()) {
            item->task.abort();
            (void)co_await rstd::move(item->task);
        }
        for (auto &pending : writes_)
            if (auto item = pending.take()) {
                item->task.abort();
                (void)co_await rstd::move(item->task);
            }
    }
};
} // namespace waywallen::vui_ui
