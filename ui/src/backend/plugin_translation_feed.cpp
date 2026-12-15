module waywallen.vui_ui;
import :backend.plugin_translation_feed;
import :backend.plugin_translation;
import :backend.transport;
import rstd;
import vui;
import waywallen.control;

using namespace rstd::prelude;
using rstd::async::AbortOnDropHandle;
using rstd::async::coro;

namespace waywallen::vui_ui {
auto PluginTranslationFeed::fetch(coro<Reply> request, Inbox inbox, vui::FrameWaker wake) -> coro<void> {
    auto reply = co_await rstd::move(request);
    Option<Snapshot> snapshot;
    if (reply.is_ok() && reply->o_payload && reply->o_payload->is_plugin_translation_list())
        snapshot = Some(PluginTranslations::from_response(*reply->o_payload->as_plugin_translation_list()));
    else if (reply.is_err())
        rstd::io::eprintln("plugin translations: refresh failed: {}", reply.unwrap_err().message.as_str());
    *inbox->lock().unwrap() = Some(Fetch { rstd::move(snapshot) });
    (void)wake.request();
}

void PluginTranslationFeed::activate(const ControlSession *session, u64 generation) {
    if (closed_ || (session_ == session && generation_ == generation))
        return;
    session_ = session;
    generation_ = generation;
    active_ = None();
    published_ = Some(Snapshot::make());
    needs_refresh_ = session != nullptr;
}

void PluginTranslationFeed::event(const control::M_Event &event) {
    if (!closed_ && session_ && event.o_payload && event.o_payload->is_plugin_changed())
        needs_refresh_ = true;
}

auto PluginTranslationFeed::drain() -> Option<Snapshot> {
    if (closed_)
        return None();
    if (active_) {
        auto reply = active_->inbox->lock().unwrap()->take();
        if (reply) {
            active_ = None();
            if (!needs_refresh_ && reply->value)
                published_ = rstd::move(reply->value);
        }
    }
    if (session_ && needs_refresh_ && !active_) {
        needs_refresh_ = false;
        control::M_Request request;
        request.o_payload = Some(control::M_Request::C_o_payload::make_plugin_translation_list(
            Box<control::M_PluginTranslationListRequest>::make()));
        auto inbox = Inbox::make(Option<Fetch> {});
        auto task = runtime_.spawn(fetch(session_->request(rstd::move(request)), inbox.clone(), wake_));
        active_.insert(Active { rstd::move(inbox), AbortOnDropHandle(rstd::move(task)) });
    }
    return published_.take();
}

void PluginTranslationFeed::close() {
    closed_ = true;
    active_ = None();
    published_ = None();
    session_ = nullptr;
}
} // namespace waywallen::vui_ui
