module;
#if defined(__linux__) && !defined(__ANDROID__)
#include <fcntl.h>
#endif

export module waywallen.vui_ui:desktop.file_picker;
import rstd;
import vui;
#if defined(__linux__) && !defined(__ANDROID__)
import dbusto;
import lihttpto;
import liimage;
#endif

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::async::AbortOnDropHandle;
using rstd::async::RuntimeHandle;
using rstd::async::coro;
using rstd::sync::Arc;
using rstd::sync::Mutex;
using rstd::time::Duration;

namespace waywallen::vui_ui {
export enum class FilePickerKind { File,
                                   Directory,
                                   Image };

export struct FilePickerOptions {
    String title, filter_label, pattern, all_files_label;
    FilePickerKind kind { FilePickerKind::File };
};

using FilePickerResult = Result<Option<String>, String>;

namespace {
using PickerCancel = rstd::async::oneshot::Receiver<empty>;

#if defined(__linux__) && !defined(__ANDROID__)
constexpr auto portal_name = "org.freedesktop.portal.Desktop"_str;
constexpr auto portal_path = "/org/freedesktop/portal/desktop"_str;
constexpr auto chooser_iface = "org.freedesktop.portal.FileChooser"_str;
constexpr auto request_iface = "org.freedesktop.portal.Request"_str;
constexpr auto request_path_prefix = "/org/freedesktop/portal/desktop/request/"_str;
constexpr auto response_match = "type='signal',sender='org.freedesktop.portal.Desktop',"
                                "interface='org.freedesktop.portal.Request',member='Response'"_str;

auto local_file_path(ref<str> uri) -> Option<String> {
    auto path = uri.strip_prefix("file://"_str);
    if (!path)
        return None();
    if (auto local = path->strip_prefix("localhost"_str))
        path = local;
    if (!path->starts_with("/"_str) || path->contains("?"_str) || path->contains("#"_str))
        return None();
    auto decoded = lihttpto::decode_component(*path);
    if (!decoded)
        return None();
    for (auto byte : decoded->as_str().as_bytes())
        if (byte == u8())
            return None();
    return Some(rstd::move(decoded).unwrap());
}

auto chooser_options(String token, FilePickerOptions options) -> dbusto::PropertyMap {
    auto properties = dbusto::PropertyMap::make();
    (void)properties.insert("handle_token"_Str, dbusto::Value::Text(rstd::move(token)));
    if (options.kind == FilePickerKind::Directory) {
        (void)properties.insert("directory"_Str, dbusto::Value::Boolean(true));
    } else if (options.kind == FilePickerKind::Image || (!options.filter_label.is_empty() && !options.pattern.is_empty())) {
        using Pattern = rstd::tuple<u32, String>;
        using Filter = rstd::tuple<String, Vec<Pattern>>;
        Vec<Pattern> patterns;
        if (options.kind == FilePickerKind::Image) {
            patterns.push(Pattern { u32(1), "image/png"_Str });
            patterns.push(Pattern { u32(1), "image/jpeg"_Str });
            patterns.push(Pattern { u32(1), "image/bmp"_Str });
            patterns.push(Pattern { u32(1), "image/gif"_Str });
        } else {
            patterns.push(Pattern { u32(), rstd::move(options.pattern) });
        }
        Vec<Filter> filters;
        filters.push(Filter { rstd::move(options.filter_label), rstd::move(patterns) });
        if (!options.all_files_label.is_empty()) {
            Vec<Pattern> all;
            all.push(Pattern { u32(), "*"_Str });
            filters.push(Filter { rstd::move(options.all_files_label), rstd::move(all) });
        }
        (void)properties.insert("filters"_Str, dbusto::Codec<Vec<Filter>>::encode(rstd::move(filters)));
    }
    return properties;
}

auto chooser_response(const dbusto::Body &body, FilePickerKind kind) -> FilePickerResult {
    auto result = dbusto::unpack<u32, dbusto::PropertyMap>(body);
    if (!result)
        return Err("The file chooser returned an invalid response."_Str);
    const auto status = result->get<0>();
    if (status == u32(1))
        return Ok(None<String>());
    if (status != u32())
        return Err("The file chooser could not complete the request."_Str);
    if (auto uris = result->get<1>().get("uris"_str)) {
        auto values = dbusto::Codec<Vec<String>>::decode(**uris);
        if (values && values->len() == usize(1)) {
            auto &uri = (*values)[usize()];
            // The scene renderer decodes percent escapes. Preserve the portal's URI so
            // filenames containing literal escapes (such as %20) still identify the same file.
            if (kind == FilePickerKind::Image)
                return Ok(Some(rstd::move(uri)));
            if (auto path = local_file_path(uri.as_str()))
                return Ok(rstd::move(path));
        }
    }
    return Err(kind == FilePickerKind::Directory ? "The file chooser did not return a local folder."_Str
                                                 : "The file chooser did not return a local file."_Str);
}

auto await_response(const dbusto::Connection &connection, ref<str> owner, ref<str> handle, FilePickerKind kind)
    -> coro<FilePickerResult> {
    for (;;) {
        auto event = co_await connection.next();
        if (!event)
            co_return Err("The file chooser lost its connection."_Str);
        if (event->type == dbusto::MessageType::Signal && event->sender.as_str() == owner &&
            event->path.as_str() == handle && event->interface.as_str() == request_iface &&
            event->member.as_str() == "Response"_str)
            co_return chooser_response(event->body, kind);
    }
}

auto choose_file(const dbusto::Connection &connection, FilePickerOptions options, PickerCancel cancel)
    -> coro<FilePickerResult> {
    const auto nonce = rstd::random::random(rstd::random::Standard<u64> {});
    if (!nonce)
        co_return Err("Could not start a file chooser request."_Str);
    auto token = rstd::format("waywallen_{:x}", *nonce);
    auto subscription = co_await rstd::async::select(rstd::future::by_ref(cancel),
                                                     rstd::async::into_future(connection.add_match(response_match)));
    if (subscription.is_left())
        co_return Ok(None<String>());
    if (!rstd::move(subscription).unwrap_right())
        co_return Err("Could not listen for the file chooser response."_Str);

    const auto kind = options.kind;
    auto title = rstd::move(options.title);
    auto properties = chooser_options(rstd::move(token), rstd::move(options));
    auto reply = co_await connection.call(dbusto::method_call(
        portal_name,
        portal_path,
        chooser_iface,
        "OpenFile"_str,
        dbusto::pack(String {}, rstd::move(title), rstd::move(properties))));
    if (!reply)
        co_return Err(rstd::format("Could not open the file chooser: {}", reply.unwrap_err()));
    auto request = dbusto::unpack<dbusto::ObjectPath>(reply->body);
    if (!request || !reply->sender.as_str().starts_with(":"_str) ||
        !request->get<0>().text.as_str().starts_with(request_path_prefix))
        co_return Err("The file chooser did not return a request handle."_Str);
    const auto &handle = request->get<0>().text;
    auto chosen = co_await rstd::async::select(rstd::move(cancel), rstd::async::timeout(rstd::async::into_future(await_response(connection, reply->sender.as_str(), handle.as_str(), kind)), Duration::from_secs(u64(600))));
    const bool cancelled = chosen.is_left();
    if (!cancelled) {
        auto result = rstd::move(chosen).unwrap_right();
        if (result)
            co_return rstd::move(*result);
    }
    (void)co_await connection.call(dbusto::method_call(reply->sender.as_str(), handle.as_str(), request_iface, "Close"_str));
    if (cancelled)
        co_return Ok(None<String>());
    co_return Err("The file chooser timed out."_Str);
}

auto valid_scene_image(ref<str> uri) -> bool {
    const auto path = local_file_path(uri);
    if (!path)
        return false;
    const auto native = rstd::path::PathBuf::from(path->as_str());
    auto file = rstd::fs::File::options().read(true).custom_flags(i32(O_NONBLOCK)).open(native.as_path());
    if (!file)
        return false;
    const auto metadata = file->metadata();
    if (!metadata || !metadata->is_file())
        return false;
    auto image = liimage::Image::open(rstd::move(file).unwrap(), { .require_jpeg_eof = true });
    if (!image)
        return false;
    const auto format = image->info().format;
    if (format != liimage::Format::Png && format != liimage::Format::Jpeg &&
        format != liimage::Format::Bmp && format != liimage::Format::Gif)
        return false;
    auto region = rstd::move(image).unwrap().region();
    return region && region->finish().is_ok();
}
#endif

auto pick_file(FilePickerOptions options, PickerCancel cancel) -> coro<FilePickerResult> {
#if defined(__linux__) && !defined(__ANDROID__)
    const auto address = rstd::env::var("DBUS_SESSION_BUS_ADDRESS"_str);
    if (!address || address->is_empty())
        co_return Err("The file chooser requires a session bus."_Str);
    const auto timeout = Duration::from_secs(u64(5));
    auto opened = co_await dbusto::connect(address->as_str(), { .setup_timeout = timeout, .call_timeout = timeout });
    if (!opened)
        co_return Err(rstd::format("Could not connect to the file chooser: {}", opened.unwrap_err()));
    auto connected = rstd::move(opened).unwrap();
    auto driver = AbortOnDropHandle(rstd::async::spawn(rstd::move(connected.driver).run()));
    const auto kind = options.kind;
    auto result = co_await choose_file(connected.connection, rstd::move(options), rstd::move(cancel));
    (void)co_await connected.connection.close();
    (void)co_await rstd::move(driver);
    if (kind == FilePickerKind::Image && result && *result) {
        auto validation = rstd::async::spawn_blocking([uri = rstd::move(result).unwrap().unwrap()]() mutable {
            return valid_scene_image(uri.as_str()) ? Some(rstd::move(uri)) : None<String>();
        });
        if (!validation)
            co_return Err("Could not open the selected image."_Str);
        auto checked = co_await rstd::move(validation).unwrap();
        if (!checked || !*checked)
            co_return Err("Choose a readable PNG, JPEG, BMP, or GIF image."_Str);
        co_return Ok(rstd::move(checked).unwrap());
    }
    co_return rstd::move(result);
#else
    (void)options;
    (void)cancel;
    co_return Err("The file chooser is unavailable on this platform."_Str);
#endif
}
}

export class DesktopFilePicker {
    using Inbox = Arc<Mutex<Option<FilePickerResult>>>;
    struct Pending {
        u64 ticket;
        Inbox result;
        rstd::async::oneshot::Sender<empty> cancel;
    };

    RuntimeHandle runtime_;
    vui::FrameWaker wake_;
    Option<Pending> pending_;
    u64 next_ticket_ {};

    static auto deliver(FilePickerOptions options, PickerCancel cancel, Inbox result, vui::FrameWaker wake) -> coro<void> {
        auto reply = co_await pick_file(rstd::move(options), rstd::move(cancel));
        *result->lock().unwrap() = Some(rstd::move(reply));
        (void)wake.request();
    }

  public:
    DesktopFilePicker(RuntimeHandle runtime, vui::FrameWaker wake)
        : runtime_(rstd::move(runtime)), wake_(rstd::move(wake)) {}

    static auto available() -> bool {
#if defined(__linux__) && !defined(__ANDROID__)
        const auto address = rstd::env::var("DBUS_SESSION_BUS_ADDRESS"_str);
        return address && !address->is_empty();
#else
        return false;
#endif
    }

    auto start(FilePickerOptions options) -> u64 {
        if (pending_)
            return {};
        if (++next_ticket_ == u64 {})
            ++next_ticket_;
        auto result = Inbox::make(None());
        auto cancel = rstd::async::oneshot::channel<empty>();
        (void)runtime_.spawn(deliver(rstd::move(options), rstd::move(cancel.get<1>()), result.clone(), wake_));
        pending_.insert(Pending { next_ticket_, rstd::move(result), rstd::move(cancel.get<0>()) });
        (void)wake_.request();
        return next_ticket_;
    }

    auto drain() -> Option<FilePickerResult> {
        if (!pending_)
            return None();
        auto result = pending_->result->lock().unwrap()->take();
        if (result)
            pending_ = None();
        return result;
    }

    bool busy() const { return bool(pending_); }
    void cancel() {
        if (auto pending = pending_.take()) {
            (void)pending->cancel.send(empty {});
            (void)wake_.request();
        }
    }
    auto cancel(u64 ticket) -> bool {
        if (!pending_ || pending_->ticket != ticket)
            return false;
        cancel();
        return true;
    }
};
} // namespace waywallen::vui_ui
