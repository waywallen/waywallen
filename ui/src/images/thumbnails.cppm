export module waywallen.vui_ui:images.thumbnails;
export import :images.thumbnail_request;
export import :images.thumbnail_local;
import :images.thumbnail_disk;
import :images.thumbnail_decode;
import :settings.disk_cache_preferences;
import rstd;
import vui.compose;
import vui;

using namespace rstd::prelude;
using rstd::async::RuntimeHandle;
using rstd::async::coro;
using rstd::rc::Rc;
namespace cx = vui::compose;

namespace waywallen::vui_ui {
export struct ThumbnailPresentation {
    Option<DecodedThumbnail> frame;
    vui::ImageResidentRef resident;
    vui::Serial ticket {};
    u32 resident_width {}, resident_height {};
    bool bound {}, animated {};

    auto seen() const -> vui::Serial { return frame ? frame->image.id() : ticket; }
    auto intrinsic_width() const -> u32 { return frame ? frame->intrinsic_width : bound ? resident_width
                                                                                        : u32(); }
    auto intrinsic_height() const -> u32 { return frame ? frame->intrinsic_height : bound ? resident_height
                                                                                          : u32(); }
    auto clone() const -> ThumbnailPresentation {
        return { frame ? Some(DecodedThumbnail(*frame)) : None<DecodedThumbnail>(),
                 resident,
                 ticket,
                 resident_width,
                 resident_height,
                 bound,
                 animated };
    }
};

export using NetworkThumbnailCacheView = ThumbnailCacheView<network_cache_default_mib.to_primitive()>;
export using NetworkThumbnailCacheNotice = ThumbnailCacheNotice;
export using NetworkThumbnailCacheUpdate = ThumbnailCacheUpdate<NetworkThumbnailCacheView>;
} // namespace waywallen::vui_ui

template <>
struct rstd::Impl<rstd::clone::Clone, waywallen::vui_ui::ThumbnailPresentation>
    : rstd::DefaultInImpl<rstd::clone::Clone, waywallen::vui_ui::ThumbnailPresentation> {
    auto clone() const -> waywallen::vui_ui::ThumbnailPresentation { return this->self().clone(); }
};

namespace waywallen::vui_ui {
export class ThumbnailStore {
    using Ticket = vui::Serial;
    class State;
    Box<State, rstd::alloc::SharedAllocator> state_;

  public:
    ThumbnailStore(RuntimeHandle runtime, vui::FrameWaker wake);
    ThumbnailStore(const ThumbnailStore &) = delete;
    auto operator=(const ThumbnailStore &) -> ThumbnailStore & = delete;
    ~ThumbnailStore();

    void request_stop();
    auto close() -> coro<void>;
    void set_animation_active(bool active);
    void set_thumbnail_playing(Rc<bool> playing, bool value);
    void refresh_network_cache();
    void clear_network_cache();
    void refresh_local_cache();
    void clear_local_cache();
    void set_local_cache_maximum(u32 maximum);
    auto drain_local_cache() -> Option<LocalThumbnailCacheUpdate>;
    void set_network_cache_maximum(u32 maximum);
    auto drain_network_cache() -> Option<NetworkThumbnailCacheUpdate>;
    auto set_retained_decode_bytes(vui::Serial bytes) -> bool;
    void set_surface_generation(Ticket generation);
    void observe_residency(const vui::FrameIdentity &frame, slice<vui::ImageResidentResult> results);
    auto sample_frame(const ThumbnailRequest &request) const -> Option<DecodedThumbnail>;
    auto sample_presentation(const ThumbnailRequest &request) const -> ThumbnailPresentation;
    auto watch(const ThumbnailRequest &request, Ticket seen, cx::Action<void()> changed,
               bool accepts_residency = false, Rc<bool> playing = {}) -> cx::EffectLease;
    void drain();
};

export using ThumbnailContent = cx::ContentFor<ThumbnailPresentation>;

export struct ThumbnailViewport {
    cx::LazyState scroll;
    vui::Index index;
};

export auto thumbnail_watch_keys(ThumbnailStore *store, const ThumbnailRequest &request) -> Option<cx::EffectKeys>;

export [[vui::compose]]
auto inline_thumbnail(ThumbnailStore *store, const ThumbnailRequest &request) -> Option<DecodedThumbnail>;

export [[vui::compose]]
auto with_thumbnail(ThumbnailStore *store, const ThumbnailRequest &request, const ThumbnailContent &content,
                    Option<ThumbnailViewport> viewport = {})
    -> cx::Element;

export auto thumbnail_artwork(ThumbnailPresentation frame, vui::ImageFit fit) -> cx::Element;

export [[vui::compose]]
auto thumbnail(ThumbnailStore *store, const ThumbnailRequest &request, cx::Element placeholder,
               vui::ImageFit fit, Option<vui::Size> extent, Option<ThumbnailViewport> viewport = {}) -> cx::Element;

export [[vui::compose]]
auto thumbnail(ThumbnailStore *store, ref<str> preview, ref<str> fallback_image,
               vui::Scalar pixel_extent, cx::Element placeholder,
               vui::ImageFit fit = vui::ImageFit::Cover, Option<vui::Size> extent = {},
               slice<ThumbnailHttpHeader> headers = {})
    -> cx::Element;
} // namespace waywallen::vui_ui
