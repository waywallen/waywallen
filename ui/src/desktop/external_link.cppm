export module waywallen.vui_ui:desktop.external_link;
import lihttpto;
import rstd;
#if defined(__linux__) && !defined(__ANDROID__)
import dbusto;
#endif

using namespace rstd::prelude;
using namespace rstd::literals;

namespace waywallen::vui_ui {
export auto containing_folder_uri(ref<str> resource, bool resource_is_directory) -> Option<String> {
    if (resource.is_empty())
        return None();
    String decoded;
    auto path = resource;
    if (auto file = resource.strip_prefix("file://"_str)) {
        if (!file->starts_with("/"_str))
            return None();
        auto value = lihttpto::decode_component(*file);
        if (value.is_err())
            return None();
        decoded = rstd::move(value).unwrap();
        path = decoded.as_str();
    }
    if (!path.starts_with("/"_str))
        return None();
    for (auto byte : path.as_bytes())
        if (byte == u8())
            return None();
    auto storage = rstd::path::PathBuf::from(path);
    auto directory = resource_is_directory ? Some(storage.as_path()) : storage.as_path().parent();
    if (!directory)
        return None();
    auto utf8 = directory->to_str();
    if (!utf8)
        return None();
    String uri = "file://"_Str;
    constexpr char hex[] = "0123456789ABCDEF";
    for (auto byte : utf8->as_bytes()) {
        const auto c = byte.to_primitive();
        if (c == '/' || c == '-' || c == '.' || c == '_' || c == '~' ||
            (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            uri.push_ascii(byte);
        } else {
            uri.push_ascii(u8('%'));
            uri.push_ascii(u8(hex[c >> 4]));
            uri.push_ascii(u8(hex[c & 15]));
        }
    }
    return Some(rstd::move(uri));
}

export auto show_containing_folder(String uri) -> rstd::async::coro<void> {
#if defined(__linux__) && !defined(__ANDROID__)
    const auto address = rstd::env::var("DBUS_SESSION_BUS_ADDRESS"_str);
    if (address.is_err() || address->is_empty() || !uri.as_str().starts_with("file:///"_str))
        co_return;
    const auto timeout = rstd::time::Duration::from_secs(u64(3));
    auto opened = co_await dbusto::connect(address->as_str(), { .setup_timeout = timeout, .call_timeout = timeout });
    if (opened.is_err())
        co_return;
    auto connected = rstd::move(opened).unwrap();
    auto driver = rstd::async::AbortOnDropHandle(rstd::async::spawn(rstd::move(connected.driver).run()));
    Vec<String> folders;
    folders.push(rstd::move(uri));
    auto reply = co_await connected.connection.call(dbusto::method_call(
        "org.freedesktop.FileManager1"_str,
        "/org/freedesktop/FileManager1"_str,
        "org.freedesktop.FileManager1"_str,
        "ShowFolders"_str,
        dbusto::pack(rstd::move(folders), String {})));
    (void)co_await connected.connection.close();
    (void)co_await rstd::move(driver);
    if (reply.is_err())
        rstd::io::eprintln("Could not open the containing folder: {}", reply.unwrap_err());
#else
    (void)uri;
#endif
}

export auto is_external_web_url(ref<str> input) -> bool {
    if (input.len() > usize(16 * 1024) ||
        (!input.starts_with("https://"_str) && !input.starts_with("http://"_str)))
        return false;
    for (auto byte : input.as_bytes()) {
        const auto character = byte.to_primitive();
        if (character <= 0x20 || character == 0x7f || character == '\\')
            return false;
    }
    auto url = lihttpto::Url::parse_http(input);
    return url.is_ok() && url->http_origin().is_some() && url->userinfo().is_none();
}

export void open_external_web_url(ref<str> input) {
    if (!is_external_web_url(input))
        return;
    auto worker = rstd::thread::spawn([url = String::make(input)] {
        auto command = rstd::process::Command::make("xdg-open"_str);
        command.arg(url.as_str())
            .set_stdin(rstd::process::Stdio::null())
            .set_stdout(rstd::process::Stdio::null())
            .set_stderr(rstd::process::Stdio::null());
        const auto result = command.status();
        if (result.is_err() || !result->success())
            rstd::io::eprintln("Could not open the web page");
    });
    if (worker.is_err())
        rstd::io::eprintln("Could not start the web page opener");
}
} // namespace waywallen::vui_ui
