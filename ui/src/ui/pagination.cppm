export module waywallen.vui_ui:ui.pagination;
import rstd;
import vui.compose;

using namespace rstd::prelude;

namespace waywallen::vui_ui {
namespace cx = vui::compose;

export struct PageBoundary {
    vui::Index item_count;
    Option<vui::Size> viewport;
    Option<vui::Scalar> masonry_ahead;

    auto reached(const cx::LazyLayoutInfo &layout) const -> bool {
        if (layout.item_count != item_count || (viewport && layout.viewport_size != *viewport))
            return false;
        if (layout.distance_to_shortest_lane_end.is_some() != masonry_ahead.is_some())
            return false;
        if (masonry_ahead)
            return *layout.distance_to_shortest_lane_end <= *masonry_ahead;
        return layout.near_end(2);
    }
};

export [[vui::compose]]
void observe_page_end(cx::LazyState scroll, PageBoundary boundary, cx::Action<void()> more) {
    const auto layout = cx::snapshot(scroll.layout_info_value().unwrap());
    if (!boundary.reached(layout.value()))
        return;
    cx::on_commit([scroll, boundary, more](cx::CommittedContext &) -> cx::ComposeResult<empty> {
        if (const auto current = scroll.current_layout_info(); current && boundary.reached(*current))
            more();
        return Ok(empty {});
    });
}
} // namespace waywallen::vui_ui
