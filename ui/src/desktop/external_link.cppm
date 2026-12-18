export module waywallen.vui_ui:desktop.external_link;
import lihttpto;
import rstd;
import vui;
import vui.compose;
import vui.host;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace waywallen::vui_ui {
namespace cx = vui::compose;

export struct DesktopRequests {
    vui::host::Window &window;
    vui::Serial serial {};

    auto next() -> vui::Serial {
        if (++serial == 0)
            ++serial;
        return serial;
    }
};

export auto external_link_local() -> const cx::CompositionLocal<cx::Action<void(ref<str>)>> & {
    static const auto local = cx::CompositionLocal<cx::Action<void(ref<str>)>> {
        cx::Action<void(ref<str>)> { [](ref<str>) {} }
    };
    return local;
}

export auto local_file_path(ref<str> resource) -> Option<String> {
    String decoded;
    auto path = resource;
    if (auto file = resource.strip_prefix("file://"_str)) {
        if (auto local = file->strip_prefix("localhost"_str))
            file = local;
        if (!file->starts_with("/"_str) || file->contains("?"_str) || file->contains("#"_str))
            return None();
        auto value = lihttpto::decode_component(*file);
        if (!value)
            return None();
        decoded = rstd::move(value).unwrap();
        path = decoded.as_str();
#if defined(_WIN32)
        if (auto drive = path.strip_prefix("/"_str))
            path = *drive;
#endif
    }
    for (auto byte : path.as_bytes())
        if (byte == u8())
            return None();
    if (!rstd::path::PathBuf::from(path).as_path().is_absolute())
        return None();
    return Some(String::make(path));
}

export auto containing_folder_path(ref<str> resource, bool resource_is_directory) -> Option<String> {
    auto path = local_file_path(resource);
    if (!path || resource_is_directory)
        return path;
    auto storage = rstd::path::PathBuf::from(path->as_str());
    if (auto parent = storage.as_path().parent())
        if (auto utf8 = parent->to_str())
            return Some(String::make(*utf8));
    return None();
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
} // namespace waywallen::vui_ui
