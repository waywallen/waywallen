export module waywallen.vui_ui:discover.detail_page;
import :backend.plugin_translation;
import :backend.renderer_plugins;
import :discover.acquisition_view;
import :discover.detail_feed;
import :discover.model;
import :images.thumbnails;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using vui::Scalar;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
export struct DiscoverDetailLabels {
    vui::state::Value<PluginTranslations::Ptr> translations;
    vui::state::Value<RendererPluginsSnapshot::Ptr> renderers;
    vui::state::Value<DiscoverSnapshot::Ptr> browser;
};

export struct DiscoverDetailActions {
    cx::Action<void()> close;
    cx::Action<void(DiscoverArtist::Ptr)> open_artist;
    cx::Action<void(ref<str>)> open_link;
    rstd::rc::Rc<const AcquisitionActions> acquisition;
    rstd::rc::Rc<const mat::ClickAction> open_info;
    rstd::rc::Rc<const DiscoverDetailLabels> labels;
};

export [[vui::compose]]
auto discover_detail_content(DiscoverDetail::Ptr detail, ThumbnailStore *images, Scalar scale,
                             const DiscoverDetailActions &actions) -> cx::Element;

export [[vui::compose]]
auto discover_artist_heading(ref<str> source, DiscoverArtist::Ptr artist, ThumbnailStore *images,
                             Scalar scale, cx::Action<void(ref<str>)> open_link) -> cx::Element;
} // namespace waywallen::vui_ui
