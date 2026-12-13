export module waywallen.vui_ui:playlists.smart_selection;
import :library.filter_rules;
import rstd;
import waywallen.control;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::sync::Arc;

namespace waywallen::vui_ui {
namespace control = p_waywallen::p_control::p_v1;

export enum class PlaylistSmartSort { Default,
                                      Name,
                                      Type,
                                      Size,
                                      LastModified };

namespace {
using SortCode = control::E_WallpaperSortKey;
using Direction = control::E_SortDirection;

constexpr auto code(PlaylistSmartSort key) -> i32 {
    using Sort = PlaylistSmartSort;
    switch (key) {
    case Sort::Default:
        return i32();
    case Sort::Name:
        return i32(static_cast<int>(SortCode::v_WALLPAPER_SORT_KEY_NAME));
    case Sort::Type:
        return i32(static_cast<int>(SortCode::v_WALLPAPER_SORT_KEY_WP_TYPE));
    case Sort::Size:
        return i32(static_cast<int>(SortCode::v_WALLPAPER_SORT_KEY_SIZE));
    case Sort::LastModified:
        return i32(static_cast<int>(SortCode::v_WALLPAPER_SORT_KEY_LAST_MODIFIED));
    }
    return i32();
}

struct PlaylistSortRule {
    i32 key, direction;
    auto operator==(const PlaylistSortRule &) const -> bool = default;
};

auto boxes(slice<PlaylistSortRule> rules) -> Vec<Box<control::M_WallpaperSortRule>> {
    Vec<Box<control::M_WallpaperSortRule>> result;
    for (const auto &rule : rules) {
        auto value = Box<control::M_WallpaperSortRule>::make();
        value->f_key = rule.key;
        value->f_direction = rule.direction;
        result.push(rstd::move(value));
    }
    return result;
}
} // namespace

export class PlaylistSmartSelection {
    using Selection = control::M_WallpaperSelection;
    Arc<Selection> context_ = Arc<Selection>::make();
    Vec<PlaylistSortRule> sorts_;

    template <class Request>
    void populate_filters(Request &request, FilterWire wire) const {
        request.f_wp_type = context_->f_wp_type.clone();
        request.f_search_text = context_->f_search_text.clone();
        request.f_skip_types = context_->f_skip_types.clone();
        request.f_filter_tags = context_->f_filter_tags.clone();
        request.f_skip_content_ratings = context_->f_skip_content_ratings.clone();
        request.f_hidden_filter = context_->f_hidden_filter;
        request.f_filters = rstd::move(wire.filters);
        request.f_filter_logics = rstd::move(wire.logics);
        request.f_sorts = boxes(sorts_.as_slice());
    }

  public:
    FilterRules rules;

    PlaylistSmartSelection() = default;
    PlaylistSmartSelection(const PlaylistSmartSelection &other)
        : context_(other.context_.clone()), sorts_(other.sorts_.clone()), rules(other.rules) {}
    PlaylistSmartSelection(PlaylistSmartSelection &&) = default;
    auto operator=(PlaylistSmartSelection &&) -> PlaylistSmartSelection & = default;
    auto operator=(const PlaylistSmartSelection &other) -> PlaylistSmartSelection & {
        if (this != &other)
            *this = PlaylistSmartSelection(other);
        return *this;
    }

    static auto take(Selection &source) -> Result<PlaylistSmartSelection, String> {
        auto decoded = FilterRules::decode(source.f_filters, source.f_filter_logics);
        if (!decoded)
            return Err(rstd::move(decoded).unwrap_err());
        PlaylistSmartSelection selection;
        selection.rules = rstd::move(decoded).unwrap();
        for (const auto &value : source.f_sorts)
            selection.sorts_.push({ value->f_key, value->f_direction });
        source.f_sorts.clear();
        source.f_filters.clear();
        source.f_filter_logics.clear();
        selection.context_ = Arc<Selection>::make(rstd::move(source));
        return Ok(rstd::move(selection));
    }

    auto clone() const -> PlaylistSmartSelection { return *this; }

    auto operator==(const PlaylistSmartSelection &other) const -> bool {
        if (!Arc<Selection>::ptr_eq(context_, other.context_) || rules != other.rules ||
            sorts_.len() != other.sorts_.len())
            return false;
        for (usize i; i < sorts_.len(); ++i)
            if (sorts_[i] != other.sorts_[i])
                return false;
        return true;
    }

    auto sort() const -> PlaylistSmartSort {
        if (sorts_.is_empty())
            return PlaylistSmartSort::Default;
        for (auto candidate : { PlaylistSmartSort::Name,
                                PlaylistSmartSort::Type,
                                PlaylistSmartSort::Size,
                                PlaylistSmartSort::LastModified })
            if (sorts_[usize()].key == code(candidate))
                return candidate;
        return PlaylistSmartSort::Default;
    }

    auto ascending() const -> bool {
        return sorts_.is_empty() ||
               sorts_[usize()].direction != i32(static_cast<int>(Direction::v_SORT_DIRECTION_DESC));
    }

    void pick(PlaylistSmartSort key) {
        const bool asc = key == sort() ? !ascending() : ascending();
        sorts_.clear();
        if (key != PlaylistSmartSort::Default)
            sorts_.push({ code(key),
                          i32(static_cast<int>(asc ? Direction::v_SORT_DIRECTION_ASC
                                                   : Direction::v_SORT_DIRECTION_DESC)) });
    }

    auto source() const -> Result<Box<control::M_PlaylistSource>, String> {
        auto wire = rules.encode();
        if (!wire)
            return Err(rstd::move(wire).unwrap_err());
        auto selection = Box<Selection>::make();
        populate_filters(*selection, rstd::move(wire).unwrap());
        selection->f_hidden_library_ids = context_->f_hidden_library_ids.clone();
        auto playlist = Box<control::M_PlaylistSource>::make();
        playlist->o_kind =
            Some(control::M_PlaylistSource::C_o_kind::make_smart(rstd::move(selection)));
        return Ok(rstd::move(playlist));
    }

    auto preview(u32 page) const -> Result<Box<control::M_WallpaperListRequest>, String> {
        auto wire = rules.encode();
        if (!wire)
            return Err(rstd::move(wire).unwrap_err());
        auto request = Box<control::M_WallpaperListRequest>::make();
        populate_filters(*request, rstd::move(wire).unwrap());
        auto visibility = Box<control::M_WallpaperLibraryVisibility>::make();
        visibility->f_hidden_library_ids = context_->f_hidden_library_ids.clone();
        request->f_library_visibility = Some(rstd::move(visibility));
        request->f_page = page;
        request->f_page_size = u32(50);
        return Ok(rstd::move(request));
    }
};
} // namespace waywallen::vui_ui
