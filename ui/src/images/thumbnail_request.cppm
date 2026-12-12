export module waywallen.vui_ui:images.thumbnail_request;
export import :images.thumbnail_http;
import rstd;
import vui;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace waywallen::vui_ui
{
constexpr vui::Index max_extent = 512;

auto local_thumbnail_input(ref<str> value) -> ref<str> {
    if (value.len() <= usize(16 * 1024) && ! value.contains("\0"_str) &&
        (value.starts_with("/"_str) || value.starts_with("file://"_str)))
        return value;
    return {};
}

auto remote_thumbnail_input(ref<str> value) -> bool {
    return (value.starts_with("http://"_str) || value.starts_with("https://"_str)) &&
           thumbnail_http_url(value);
}

auto copy_headers(slice<ThumbnailHttpHeader> headers) -> Vec<ThumbnailHttpHeader> {
    Vec<ThumbnailHttpHeader> copy;
    for (const auto& header : headers) {
        auto current = header.clone();
        current.name.as_mut_str().make_ascii_lowercase();
        usize next;
        while (next < copy.len() && copy[next].name < current.name) ++next;
        copy.insert(next, rstd::move(current));
    }
    return copy;
}

auto same_headers(slice<ThumbnailHttpHeader> left, slice<ThumbnailHttpHeader> right) -> bool {
    if (left.len() != right.len()) return false;
    for (usize i; i < left.len(); ++i)
        if (left[i] != right[i]) return false;
    return true;
}

auto extent_bucket(vui::Scalar pixels) -> vui::Index {
    if (! vui::finite(pixels) || pixels <= 0) return 0;
    if (pixels <= 128) return 128;
    if (pixels <= 256) return 256;
    if (pixels <= 384) return 384;
    return max_extent;
}

export struct ThumbnailRequest {
    String     preview;
    String     fallback;
    vui::Index extent;
    Vec<ThumbnailHttpHeader> headers;
    bool remote_preview {}, remote_fallback {};

    static auto from_sources(ref<str> preview, ref<str> fallback, vui::Scalar pixels,
                             slice<ThumbnailHttpHeader> headers = {}) -> ThumbnailRequest {
        if (fallback == preview) fallback = {};
        const bool remote_preview = remote_thumbnail_input(preview);
        const bool remote_fallback = remote_thumbnail_input(fallback);
        if (! remote_preview) {
            preview = local_thumbnail_input(preview);
            headers = {};
        }
        if (! remote_fallback) fallback = local_thumbnail_input(fallback);
        if (headers.len() > usize(16)) {
            preview = {};
            headers = {};
        }
        for (const auto& header : headers) {
            if (header.name.len() > usize(64) || header.value.len() > usize(8192)) {
                preview = {};
                headers = {};
                break;
            }
        }
        return { String::make(preview), String::make(fallback), extent_bucket(pixels),
                 copy_headers(headers), remote_preview && !preview.is_empty(), remote_fallback };
    }

    auto valid() const -> bool {
        return extent && extent <= max_extent && (! preview.is_empty() || ! fallback.is_empty());
    }

    auto clone() const -> ThumbnailRequest {
        Vec<ThumbnailHttpHeader> copy;
        for (const auto& header : headers) copy.push(header.clone());
        return { preview.clone(), fallback.clone(), extent, rstd::move(copy), remote_preview, remote_fallback };
    }
    auto operator==(const ThumbnailRequest& other) const -> bool {
        return preview.as_str() == other.preview.as_str() && fallback.as_str() == other.fallback.as_str() &&
               extent == other.extent && same_headers(headers.as_slice(), other.headers.as_slice());
    }
};
} // namespace waywallen::vui_ui

template<>
struct rstd::Impl<rstd::clone::Clone, waywallen::vui_ui::ThumbnailRequest>
    : rstd::DefaultInImpl<rstd::clone::Clone, waywallen::vui_ui::ThumbnailRequest> {
    auto clone() const -> waywallen::vui_ui::ThumbnailRequest { return this->self().clone(); }
};
