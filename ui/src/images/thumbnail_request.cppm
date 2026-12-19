export module waywallen.vui_ui:images.thumbnail_request;
export import :images.thumbnail_types;
import rstd;
import vui;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace waywallen::vui_ui {
export auto thumbnail_http_url(ref<str> url) -> bool { return vui::image_http_url(url); }

inline constexpr vui::Index thumbnail_extent = 512;
inline constexpr usize thumbnail_byte_limit { thumbnail_extent * thumbnail_extent * 4 };
export inline constexpr usize inline_image_limit { 4 * 1024 * 1024 };

constexpr auto preview_limit(PreviewQuality quality) -> vui::Index {
    return quality == PreviewQuality::Economy ? 192 : thumbnail_extent;
}

auto local_thumbnail_input(ref<str> value) -> ref<str> {
    if (value.len() <= usize(16 * 1024) && !value.contains("\0"_str) &&
        (value.starts_with("/"_str) || value.starts_with("file://"_str)))
        return value;
    return {};
}

auto remote_thumbnail_input(ref<str> value) -> bool {
    return (value.starts_with("http://"_str) || value.starts_with("https://"_str)) &&
           thumbnail_http_url(value);
}

auto embedded_image_offset(ref<str> uri) -> usize {
    if (uri.len() > inline_image_limit || !uri.starts_with("data:"_str))
        return {};
    const auto parts = uri.split_once(","_str);
    if (!parts || parts->get<1>().is_empty() || parts->get<0>().len() > usize(256))
        return {};
    auto header = String::make(parts->get<0>().trim_ascii());
    header.as_mut_str().make_ascii_lowercase();
    const auto media = header.as_str().strip_suffix(";base64"_str);
    if (!media)
        return {};
    const auto subtype = media->strip_prefix("data:image/"_str);
    if (!subtype || subtype->is_empty() || subtype->starts_with(";"_str))
        return {};
    return uri.len() - parts->get<1>().len();
}

auto copy_headers(slice<ThumbnailHttpHeader> headers) -> Vec<ThumbnailHttpHeader> {
    Vec<ThumbnailHttpHeader> copy;
    for (const auto &header : headers) {
        auto current = header.clone();
        current.name.as_mut_str().make_ascii_lowercase();
        usize next;
        while (next < copy.len() && copy[next].name < current.name)
            ++next;
        copy.insert(next, rstd::move(current));
    }
    return copy;
}

auto extent_bucket(vui::Scalar pixels) -> vui::Index {
    if (!vui::finite(pixels) || pixels <= 0)
        return 0;
    if (pixels <= 128)
        return 128;
    if (pixels <= 256)
        return 256;
    if (pixels <= 384)
        return 384;
    return thumbnail_extent;
}

export enum class ThumbnailResource { Image,
                                      Timeline,
                                      Video };

export class ThumbnailRequest {
    struct Sources {
        String preview, fallback;
        Vec<ThumbnailHttpHeader> headers;
        bool remote_preview, remote_fallback;
        ThumbnailResource resource;
        usize embedded_offset;
    };
    using Shared = rstd::sync::Arc<Sources>;
    Shared sources_;
    vui::Index extent_;

    ThumbnailRequest(Shared sources, vui::Index extent) : sources_(rstd::move(sources)), extent_(extent) {}

  public:
    static auto from_sources(ref<str> preview, ref<str> fallback, vui::Scalar pixels,
                             slice<ThumbnailHttpHeader> headers = {},
                             ThumbnailResource resource = ThumbnailResource::Image) -> ThumbnailRequest {
        if (fallback == preview)
            fallback = {};
        const bool remote_preview = remote_thumbnail_input(preview);
        const bool remote_fallback = resource != ThumbnailResource::Video && remote_thumbnail_input(fallback);
        const auto embedded = embedded_image_offset(preview);
        if (!remote_preview) {
            if (embedded == usize())
                preview = local_thumbnail_input(preview);
            headers = {};
        }
        if (!remote_fallback)
            fallback = local_thumbnail_input(fallback);
        if (headers.len() > usize(16)) {
            preview = {};
            headers = {};
        }
        for (const auto &header : headers) {
            if (header.name.len() > usize(64) || header.value.len() > usize(8192)) {
                preview = {};
                headers = {};
                break;
            }
        }
        auto sources = Shared::make(Sources { String::make(preview), String::make(fallback), copy_headers(headers), remote_preview && !preview.is_empty(), remote_fallback, resource, embedded });
        return { rstd::move(sources), extent_bucket(pixels) };
    }

    auto valid() const -> bool {
        return extent_ && (!sources_->preview.is_empty() || has_fallback());
    }
    auto extent() const -> vui::Index { return extent_; }
    auto resource() const -> ThumbnailResource { return sources_->resource; }
    auto has_fallback() const -> bool { return !sources_->fallback.is_empty(); }
    auto input(bool fallback) const -> ref<str> {
        return fallback ? sources_->fallback.as_str() : sources_->preview.as_str();
    }
    auto remote(bool fallback) const -> bool {
        return fallback ? sources_->remote_fallback : sources_->remote_preview;
    }
    auto embedded_image(bool fallback) const -> Option<ref<str>> {
        if (fallback || sources_->embedded_offset == usize())
            return None();
        return sources_->preview.as_str().get(sources_->embedded_offset, sources_->preview.len());
    }
    auto headers(bool fallback) const -> slice<ThumbnailHttpHeader> {
        return fallback ? slice<ThumbnailHttpHeader> {} : sources_->headers.as_slice();
    }
    auto resized(vui::Scalar pixels) const -> ThumbnailRequest {
        return { sources_.clone(), extent_bucket(pixels) };
    }
    auto clone() const -> ThumbnailRequest { return { sources_.clone(), extent_ }; }
    auto operator==(const ThumbnailRequest &other) const -> bool {
        if (extent_ != other.extent_)
            return false;
        if (Shared::ptr_eq(sources_, other.sources_))
            return true;
        return resource() == other.resource() && sources_->preview == other.sources_->preview &&
               sources_->fallback == other.sources_->fallback && sources_->headers == other.sources_->headers;
    }
};
} // namespace waywallen::vui_ui

template <>
struct rstd::Impl<rstd::clone::Clone, waywallen::vui_ui::ThumbnailRequest>
    : rstd::DefaultInImpl<rstd::clone::Clone, waywallen::vui_ui::ThumbnailRequest> {
    auto clone() const -> waywallen::vui_ui::ThumbnailRequest { return this->self().clone(); }
};
