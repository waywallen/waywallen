export module waywallen.vui_ui:images.thumbnail_http;
import ncrequest;
import lifetchto;
import rstd;
import vui;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::async::coro;
using rstd::async::RuntimeHandle;
using rstd::sync::Arc;
using rstd::time::Duration;

export namespace waywallen::vui_ui {
using ThumbnailHttpHeader = vui::ImageHttpHeader;
using ThumbnailResourceVersion = vui::ImageHttpVersion;
using ThumbnailHttpResponse = vui::ImageHttpResponse;

auto thumbnail_http_url(ref<str> url) -> bool { return vui::image_http_url(url); }

auto thumbnail_public_cacheable(ref<str> url, slice<ThumbnailHttpHeader> headers) -> bool {
    return vui::image_http_public_cacheable(url, headers);
}

auto make_thumbnail_http(RuntimeHandle runtime, Option<Arc<rstd::dyn<lifetchto::http::CacheStore>>> store = {})
    -> Option<Arc<ncrequest::Session>> {
    ncrequest::SessionOptions options;
    options.http.total_timeout = Some(Duration::from_secs(u64(12)));
    options.buffer_allocator = vui::image_allocator(vui::ImageMemoryKind::Encoded);
    if (store) {
        options.http.persistent_cache_scope = Some("waywallen-vui-thumbnails"_Str);
        options.http.cache = Some(lifetchto::http::CacheBinding::Store(
            lifetchto::http::StoreBinding::Shared(rstd::move(store).unwrap())));
    }
    auto session = ncrequest::Session::make(rstd::move(runtime), {}, options);
    if (session.is_err())
        return None();
    return Some(rstd::move(session).unwrap());
}

auto fetch_thumbnail_http(Arc<ncrequest::Session> session, String url,
                          Vec<ThumbnailHttpHeader> headers, Arc<ncrequest::RequestControl> control,
                          bool cache_enabled, bool bypass_cache)
    -> coro<Option<ThumbnailHttpResponse>> {
    return vui::fetch_image_http(rstd::move(session), rstd::move(url), rstd::move(headers), rstd::move(control), { .private_response_header = String::make("qextra-image-source"_str), .cache_mode = bypass_cache ? vui::ImageHttpCacheMode::Bypass : cache_enabled ? vui::ImageHttpCacheMode::Default
                                                                                                                                                                                                                                                                    : vui::ImageHttpCacheMode::Disabled });
}
} // namespace waywallen::vui_ui
