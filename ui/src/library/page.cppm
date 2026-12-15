export module waywallen.vui_ui:library.page;
import :images.thumbnails;
import :library.badge_settings;
import :library.model;
import :library.selection;
import :library.view_options;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using rstd::rc::Rc;
using vui::Size;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
export using OpenWallpaper = cx::Action<void(LibrarySnapshot::Row)>;
export struct LibraryToolbar {
    Option<cx::Content> sort, actions;
    bool scanning {};
    String scanning_label;
};

export struct LibrarySelectionCardActions {
    vui::state::Value<LibrarySelectionSnapshot::Ptr> state;
    cx::Action<void(LibrarySnapshot::Row, LibraryPickGesture)> pick;
    mat::ClickAction cancel;
};

export [[vui::compose]]
auto library_page(Size size, vui::state::Value<LibrarySnapshot::Ptr> source,
                  cx::Action<void(ref<str>)> search, cx::Action<void()> more,
                  cx::Action<void()> refresh, Rc<const OpenWallpaper> open,
                  vui::state::Value<rstd::sync::Arc<BadgeSettings>> badges, ThumbnailStore *images = nullptr, LibraryViewOptions options = {},
                  Option<cx::Action<void(ref<str>)>> search_edited = {},
                  LibraryToolbar toolbar = {}, Option<LibrarySelectionCardActions> selection = {}) -> cx::Element;
} // namespace waywallen::vui_ui

export template <>
struct rstd::Impl<rstd::clone::Clone, waywallen::vui_ui::LibraryToolbar>
    : rstd::DefaultInImpl<rstd::clone::Clone, waywallen::vui_ui::LibraryToolbar> {
    auto clone() const -> waywallen::vui_ui::LibraryToolbar {
        const auto &toolbar = this->self();
        return { toolbar.sort ? Some(vui::compose::Content(*toolbar.sort)) : None<vui::compose::Content>(),
                 toolbar.actions ? Some(vui::compose::Content(*toolbar.actions)) : None<vui::compose::Content>(),
                 toolbar.scanning,
                 toolbar.scanning_label.clone() };
    }
};
