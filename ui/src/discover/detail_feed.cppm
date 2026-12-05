export module waywallen.vui_ui:discover.detail_feed;
import :backend.transport;
import :backend.plugin_translation;
import :discover.model;
import :images.thumbnail_http;
import rstd;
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

namespace waywallen::vui_ui
{
export struct DiscoverDetailField {
    String     key, label, value, url;
    PluginText label_text;
};

export struct DiscoverArtist {
    using Ptr = Arc<DiscoverArtist>;

    String                   source_id, id, name, avatar_url, url;
    Vec<ThumbnailHttpHeader> avatar_headers;
};

export struct DiscoverDetail {
    using Ptr = Arc<DiscoverDetail>;

    Option<DiscoverSnapshot::Row> row;
    Option<DiscoverArtist::Ptr>   author;
    String                        description, size, web_url, error;
    Vec<String>                   tags;
    Vec<DiscoverDetailField>      fields;
    u32                           width {}, height {};
    u32                           detail_width {}, detail_height {};
    bool                          loaded {}, loading {};
};

namespace
{
auto detail_request(const DiscoverRow& row) -> control::M_Request {
    using Payload        = control::M_Request::C_o_payload;
    auto details         = Box<control::M_RemoteDetailsRequest>::make();
    details->f_source_id = row.source_id.clone();
    details->f_id        = row.id.clone();
    control::M_Request req {};
    req.o_payload = Some(Payload::make_remote_details(rstd::move(details)));
    return req;
}

auto project_artist(const DiscoverRow& row, control::M_RemoteDetailsResponse* details = nullptr)
    -> Option<DiscoverArtist::Ptr> {
    auto name =
        details && row.author.is_empty() ? rstd::move(details->f_author) : row.author.clone();
    auto                     id         = details ? rstd::move(details->f_author_id) : String {};
    auto                     url        = details ? rstd::move(details->f_author_url) : String {};
    auto                     avatar_url = row.author_avatar_url.clone();
    Vec<ThumbnailHttpHeader> headers;
    if (! avatar_url.is_empty()) {
        headers = row.author_avatar_headers.clone();
    } else if (details && ! details->f_author_avatar_url.is_empty()) {
        avatar_url = rstd::move(details->f_author_avatar_url);
        for (auto [key, value] : details->f_author_avatar_headers.iter())
            headers.push({ key->clone(), value->clone() });
    }
    if (name.is_empty() && id.is_empty() && url.is_empty() && avatar_url.is_empty()) return None();
    return Some(DiscoverArtist::Ptr::make(DiscoverArtist {
        .source_id      = row.source_id.clone(),
        .id             = rstd::move(id),
        .name           = rstd::move(name),
        .avatar_url     = rstd::move(avatar_url),
        .url            = rstd::move(url),
        .avatar_headers = rstd::move(headers),
    }));
}

bool same_row(const DiscoverRow& a, const DiscoverRow& b) {
    return a.source_id.as_str() == b.source_id.as_str() && a.id.as_str() == b.id.as_str();
}

auto copy_fields(const Vec<DiscoverDetailField>& fields) -> Vec<DiscoverDetailField> {
    Vec<DiscoverDetailField> result;
    for (const auto& field : fields.as_slice()) {
        PluginText label_text { .literal = field.label_text.literal.clone() };
        if (const auto& msg = field.label_text.message)
            label_text.message = Some(PluginMessage {
                msg->plugin_id.clone(), msg->msgid.clone(), msg->arguments.clone() });
        result.push({ field.key.clone(),
                      field.label.clone(),
                      field.value.clone(),
                      field.url.clone(),
                      rstd::move(label_text) });
    }
    return result;
}
} // namespace

export class DiscoverDetailFeed {
    using Reply   = Result<control::M_Response, ControlError>;
    using Inbox   = Arc<Mutex<Option<Reply>>>;
    using Retired = Arc<Mutex<bool>>;

    struct Active {
        Inbox                   inbox;
        AbortOnDropHandle<void> task;
    };

    struct Retiring {
        Retired                 done;
        AbortOnDropHandle<void> task;
    };

    RuntimeHandle         runtime_;
    vui::FrameWaker       wake_;
    const ControlSession* session_ {};
    u64                   generation_ {};
    Option<Active>        active_;
    Option<Retiring>      retiring_;
    DiscoverDetail        view_;
    bool                  dirty_ { true };
    bool                  closed_ {};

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

    void cancel() {
        if (auto active = active_.take()) {
            // A late response can only reach the retired request's inbox.
            active->task.abort();
            auto done = Retired::make(false);
            auto task = runtime_.spawn(
                wait_retired(rstd::move(active->task).detach(), done.clone(), wake_));
            retiring_.insert(Retiring { rstd::move(done), AbortOnDropHandle(rstd::move(task)) });
        }
    }

    void select(Option<DiscoverSnapshot::Row> row) {
        cancel();
        view_ = {};
        if (row) {
            view_.author  = project_artist(**row);
            view_.width   = (*row)->width;
            view_.height  = (*row)->height;
            view_.row     = rstd::move(row);
            view_.loading = session_ != nullptr;
            if (! session_) view_.error = "Not connected to Waywallen"_Str;
        }
        dirty_ = true;
        (void)wake_.request();
    }

    void start_queued() {
        if (! session_ || retiring_ || active_ || ! view_.loading || ! view_.row) return;
        auto inbox   = Inbox::make(None());
        auto request = session_->request(detail_request(**view_.row));
        auto task    = runtime_.spawn(fetch(rstd::move(request), inbox.clone(), wake_));
        active_.insert(Active { rstd::move(inbox), AbortOnDropHandle(rstd::move(task)) });
    }

    void complete(Reply reply) {
        view_.loading = false;
        dirty_        = true;
        if (reply.is_err()) {
            auto error  = rstd::move(reply).unwrap_err();
            view_.error = error.kind == ControlErrorKind::TimedOut
                              ? "Loading remote wallpaper details timed out"_Str
                              : rstd::move(error.message);
            if (view_.error.is_empty()) view_.error = "Could not load remote wallpaper details"_Str;
            return;
        }

        auto& details = *reply->o_payload->as_remote_details();
        if (! details.f_error.is_empty()) {
            view_.error = rstd::move(details.f_error);
            return;
        }

        view_.author        = project_artist(**view_.row, rstd::addressof(details));
        view_.description   = rstd::move(details.f_description);
        view_.size          = rstd::move(details.f_size);
        view_.web_url       = rstd::move(details.f_web_url);
        view_.tags          = rstd::move(details.f_tags);
        view_.detail_width  = details.f_width;
        view_.detail_height = details.f_height;
        if (details.f_width != u32() && details.f_height != u32()) {
            view_.width  = details.f_width;
            view_.height = details.f_height;
        }
        for (auto& field : details.f_fields) {
            auto& wire  = field->f_label_text;
            auto  label = wire && ! (*wire)->f_plugin_id.is_empty() && ! (*wire)->f_msgid.is_empty()
                              ? read_plugin_text(wire, field->f_label.as_str())
                              : PluginText {};
            view_.fields.push({ rstd::move(field->f_key),
                                rstd::move(field->f_label),
                                rstd::move(field->f_value),
                                rstd::move(field->f_url),
                                rstd::move(label) });
        }
        view_.loaded = true;
    }

public:
    DiscoverDetailFeed(RuntimeHandle runtime, vui::FrameWaker wake)
        : runtime_(rstd::move(runtime)), wake_(rstd::move(wake)) {}

    void activate(const ControlSession* session, u64 generation) {
        if (closed_ || (session_ == session && generation_ == generation)) return;
        session_    = session;
        generation_ = generation;
        if (view_.row) select(view_.row.take());
    }

    void open(DiscoverSnapshot::Row row) {
        if (closed_ || ! row || row->source_id.is_empty() || row->id.is_empty() ||
            (view_.row && same_row(**view_.row, *row)))
            return;
        select(Some(rstd::move(row)));
    }

    void dismiss() {
        if (! closed_ && view_.row) select(None());
    }

    void refresh() {
        if (! closed_ && session_ && view_.row && ! view_.loading) select(view_.row.take());
    }

    auto drain() -> Option<DiscoverDetail::Ptr> {
        if (closed_) return None();
        if (retiring_ && *retiring_->done->lock().unwrap()) retiring_ = None();
        if (active_) {
            auto reply = active_->inbox->lock().unwrap()->take();
            if (reply) {
                active_ = None();
                complete(rstd::move(reply).unwrap());
            }
        }
        start_queued();
        if (! rstd::exchange(dirty_, false)) return None();
        return Some(DiscoverDetail::Ptr::make(DiscoverDetail {
            .row           = view_.row.clone(),
            .author        = view_.author.clone(),
            .description   = view_.description.clone(),
            .size          = view_.size.clone(),
            .web_url       = view_.web_url.clone(),
            .error         = view_.error.clone(),
            .tags          = view_.tags.clone(),
            .fields        = copy_fields(view_.fields),
            .width         = view_.width,
            .height        = view_.height,
            .detail_width  = view_.detail_width,
            .detail_height = view_.detail_height,
            .loaded        = view_.loaded,
            .loading       = view_.loading,
        }));
    }

    auto close() -> coro<void> {
        closed_  = true;
        session_ = nullptr;
        view_    = {};
        if (auto active = active_.take()) {
            active->task.abort();
            (void)co_await rstd::move(active->task);
        }
        if (auto retiring = retiring_.take()) (void)co_await rstd::move(retiring->task);
    }
};
} // namespace waywallen::vui_ui
