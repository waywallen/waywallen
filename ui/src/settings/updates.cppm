export module waywallen.vui_ui:settings.updates;
import :desktop.external_link;
import :settings.preferences;
import ncrequest;
import rstd;
import rstd.json;
import vui;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::async::AbortOnDropHandle;
using rstd::async::RuntimeHandle;
using rstd::async::coro;
using rstd::sync::Arc;
using rstd::sync::Mutex;
using rstd::time::Duration;
using rstd::time::SystemTime;
namespace json = rstd::json;

namespace waywallen::vui_ui {
namespace {
constexpr auto release_api = "https://api.github.com/repos/waywallen/waywallen/releases/latest"_str;
constexpr auto releases_page = "https://github.com/waywallen/waywallen/releases/latest"_str;
constexpr auto daily = i64(24 * 60 * 60);
constexpr auto retry = i64(60 * 60);

auto next_version_number(ref<str> &remaining) -> Option<u64> {
    usize length;
    for (auto digit : remaining.as_bytes()) {
        if (digit < u8('0') || digit > u8('9'))
            break;
        ++length;
    }
    if (length == usize()) {
        remaining = ""_str;
        return None();
    }
    auto number = rstd::from_str<u64>(remaining.get(usize {}, length).unwrap()).ok();
    remaining = remaining.get(length, remaining.len()).unwrap().strip_prefix("."_str).unwrap_or(""_str);
    return number;
}

} // namespace

export auto version_order(ref<str> lhs, ref<str> rhs) -> int {
    for (;;) {
        const auto left = next_version_number(lhs);
        const auto right = next_version_number(rhs);
        if (!left || !right)
            return left ? 1 : right ? -1
                                    : 0;
        if (*left != *right)
            return *left < *right ? -1 : 1;
    }
}

export struct AppRelease {
    String version, url;
    i64 checked_at;
};

export struct AppUpdateSnapshot {
    using Ptr = Arc<AppUpdateSnapshot>;
    bool enabled {}, checking {}, failed {};
    u64 completed {};
    Option<Arc<AppRelease>> available;
};

namespace {
auto now_seconds() -> i64 { return SystemTime::now().as_unix_time().seconds; }

auto parse_release(const json::Value &data, i64 checked_at) -> Option<Arc<AppRelease>> {
    if (!data.is_object() || checked_at <= i64 {})
        return None();
    auto tag = data["tag_name"_str].as_str().unwrap_or(""_str);
    if (tag.starts_with("v"_str) || tag.starts_with("V"_str))
        tag = tag.get(usize(1), tag.len()).unwrap();
    auto remaining = tag;
    if (tag.len() > usize(128) || !next_version_number(remaining))
        return None();
    auto url = data["html_url"_str].as_str().unwrap_or(""_str);
    if (url.len() > usize(1024) || !url.starts_with("https://github.com/waywallen/waywallen/releases/"_str) ||
        !is_external_web_url(url))
        url = releases_page;
    return Some(Arc<AppRelease>::make(AppRelease { String::make(tag), String::make(url), checked_at }));
}

auto load_release() -> Option<Arc<AppRelease>> {
    auto saved = read_last_release();
    if (!saved || !*saved)
        return None();
    const auto data = json::from_str((*saved)->as_str());
    if (!data || !data->is_object())
        return None();
    return parse_release(*data, (*data)["checked_at"_str].as_i64().unwrap_or(i64 {}));
}

void remember_release(const AppRelease &release) {
    auto data = json::Value::Null();
    data["tag_name"_str] = json::Value::String(release.version.clone());
    data["html_url"_str] = json::Value::String(release.url.clone());
    data["checked_at"_str] = json::Value::Number(json::Number::from_i64(release.checked_at));
    auto result = save_last_release(json::to_string(data).as_str());
    if (!result)
        rstd::io::eprintln("{}", result.unwrap_err());
}

auto fetch_release(Arc<ncrequest::Session> session) -> coro<Option<Arc<AppRelease>>> {
    auto request = ncrequest::Request::from_url(release_api).unwrap();
    if (request.try_set_header("Accept"_str, "application/vnd.github+json"_str).is_err() ||
        request.try_set_header("User-Agent"_str, "waywallen/" LITO_PKG_VERSION ""_str).is_err())
        co_return None();
    auto pending = session->get(rstd::move(request));
    if (!pending)
        co_return None();
    auto response = co_await pending->response();
    if (!response)
        co_return None();
    if ((*response)->head().status.value() != u16(200)) {
        (*response)->cancel();
        co_return None();
    }
    const auto body = co_await (*response)->json(usize(2 * 1024 * 1024));
    if (!body)
        co_return None();
    co_return parse_release(*body, now_seconds());
}
} // namespace

export class AppUpdateChecker {
    struct Reply {
        Option<Arc<AppRelease>> release;
    };
    using Inbox = Arc<Mutex<Option<Reply>>>;
    struct Job {
        Inbox inbox;
        AbortOnDropHandle<void> task;
    };

    RuntimeHandle runtime_;
    vui::FrameWaker wake_;
    Option<Arc<ncrequest::Session>> http_;
    Option<Job> job_;
    AppUpdateSnapshot view_;
    i64 last_check_ {};
    bool dirty_ {};

    static auto wait(i64 seconds, Inbox inbox, vui::FrameWaker wake) -> coro<void> {
        co_await rstd::async::sleep(Duration::from_secs(rstd::as_cast<u64>(seconds)));
        *inbox->lock().unwrap() = Some(Reply {});
        (void)wake.request();
    }

    static auto receive(Arc<ncrequest::Session> session, Inbox inbox, vui::FrameWaker wake) -> coro<void> {
        auto result = co_await fetch_release(rstd::move(session));
        *inbox->lock().unwrap() = Some(Reply { rstd::move(result) });
        (void)wake.request();
    }

    void schedule() {
        if (view_.checking)
            return;
        job_ = None();
        if (!view_.enabled)
            return;
        const auto now = now_seconds();
        const auto elapsed = now > last_check_ ? now - last_check_ : i64 {};
        const auto delay = view_.failed ? retry : daily - elapsed;
        if (delay <= i64 {})
            return check();
        auto inbox = Inbox::make(None<Reply>());
        auto task = runtime_.spawn(wait(delay, inbox.clone(), wake_));
        job_.insert(Job { rstd::move(inbox), AbortOnDropHandle(rstd::move(task)) });
    }

    void accept(Arc<AppRelease> release) {
        last_check_ = release->checked_at;
        if (version_order(release->version.as_str(), LITO_PKG_VERSION ""_str) > 0)
            view_.available = Some(rstd::move(release));
        else
            view_.available = None();
    }

    void finish(Option<Arc<AppRelease>> release) {
        view_.checking = false;
        view_.failed = !release;
        ++view_.completed;
        if (release) {
            remember_release(**release);
            accept(rstd::move(release).unwrap());
        }
        schedule();
        dirty_ = true;
    }

  public:
    AppUpdateChecker(RuntimeHandle runtime, vui::FrameWaker wake)
        : runtime_(rstd::move(runtime)), wake_(wake) {
#if LITO_FEAT_UPDATE_CHECK
        auto enabled = read_update_check();
        if (!enabled)
            rstd::io::eprintln("{}", enabled.unwrap_err());
        else
            view_.enabled = *enabled;
        if (auto cached = load_release())
            accept(rstd::move(cached).unwrap());
        schedule();
#endif
    }

    auto snapshot() const -> AppUpdateSnapshot::Ptr {
        return AppUpdateSnapshot::Ptr::make(AppUpdateSnapshot {
            view_.enabled,
            view_.checking,
            view_.failed,
            view_.completed,
            view_.available.clone() });
    }

    auto set_enabled(bool enabled) -> Result<empty, String> {
#if LITO_FEAT_UPDATE_CHECK
        if (view_.enabled == enabled)
            return Ok(empty {});
        auto saved = save_update_check(enabled);
        if (!saved)
            return saved;
        view_.enabled = enabled;
        schedule();
        dirty_ = true;
        (void)wake_.request();
#endif
        return Ok(empty {});
    }

    void check() {
#if LITO_FEAT_UPDATE_CHECK
        if (view_.checking)
            return;
        job_ = None();
        view_.checking = true;
        dirty_ = true;
        (void)wake_.request();
        if (!http_) {
            ncrequest::SessionOptions options;
            options.http.total_timeout = Some(Duration::from_secs(u64(30)));
            http_ = ncrequest::Session::make(runtime_.clone(), {}, options).ok();
            if (!http_)
                return finish(None());
        }
        auto inbox = Inbox::make(None<Reply>());
        auto task = runtime_.spawn(receive((*http_).clone(), inbox.clone(), wake_));
        job_.insert(Job { rstd::move(inbox), AbortOnDropHandle(rstd::move(task)) });
#endif
    }

    auto drain() -> Option<AppUpdateSnapshot::Ptr> {
        if (job_) {
            if (auto reply = job_->inbox->lock().unwrap()->take()) {
                job_ = None();
                if (view_.checking)
                    finish(rstd::move(reply->release));
                else
                    check();
            }
        }
        if (!rstd::exchange(dirty_, false))
            return None();
        return Some(snapshot());
    }

    auto close() -> coro<void> {
        if (auto job = job_.take()) {
            job->task.abort();
            (void)co_await rstd::move(job->task);
        }
        if (http_)
            (void)co_await (*http_)->close();
    }
};
} // namespace waywallen::vui_ui
