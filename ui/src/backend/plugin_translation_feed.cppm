export module waywallen.vui_ui:backend.plugin_translation_feed;
import :backend.plugin_translation;
import :backend.transport;
import rstd;
import vui;
import waywallen.control;

using namespace rstd::prelude;
using rstd::async::AbortOnDropHandle;
using rstd::async::coro;
using rstd::async::RuntimeHandle;
using rstd::sync::Arc;
using rstd::sync::Mutex;

namespace waywallen::vui_ui {
export class PluginTranslationFeed {
    using Snapshot = PluginTranslations::Ptr;
    using Reply = Result<control::M_Response, ControlError>;
    struct Fetch {
        Option<Snapshot> value;
    };
    using Inbox = Arc<Mutex<Option<Fetch>>>;
    struct Active {
        Inbox inbox;
        AbortOnDropHandle<void> task;
    };

    RuntimeHandle runtime_;
    vui::FrameWaker wake_;
    const ControlSession *session_ {};
    u64 generation_ {};
    Option<Active> active_;
    Option<Snapshot> published_;
    bool needs_refresh_ {};
    bool closed_ {};

    static auto fetch(coro<Reply> request, Inbox inbox, vui::FrameWaker wake) -> coro<void>;

  public:
    PluginTranslationFeed(RuntimeHandle runtime, vui::FrameWaker wake)
        : runtime_(rstd::move(runtime)), wake_(rstd::move(wake)) {}

    void activate(const ControlSession *session, u64 generation);

    void event(const control::M_Event &event);

    auto drain() -> Option<Snapshot>;

    void close();
};
} // namespace waywallen::vui_ui
