export module waywallen.vui_ui:library.browser_controls;
import :library.badge_controls;
import :library.filter_settings;
import :icons.slots;
import :library.view_options;
import :l10n.library;
import :settings.image_cache_preferences;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using namespace rstd::literals;
using vui::Alignment;
using vui::NodeStyleBuilder;
using vui::Scalar;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
export enum class WallpaperToolbarIcon { Playlists,
                                         Tweak,
                                         Filter,
                                         Manage,
                                         Refresh,
                                         ManageAccounts };

export struct TweakControlsInputs {
    vui::state::Value<LibraryViewOptions> view;
    vui::state::Value<String> view_error;
    cx::Action<void(LibraryViewOptions)> save_view;
    vui::state::Value<ImageCachePreferences> image_caches;
    cx::Action<void(ImageCacheBudget, u32)> set_image_cache;
};

export struct LibraryControlsInputs {
    vui::state::Value<BrowserFilterSnapshot::Ptr> browser;
    cx::Action<void(BrowserSort)> sort;
    TweakControlsInputs tweak;
};

namespace {
namespace words = l10n::library;
constexpr Scalar toolbar_button_size = 48;

auto toolbar_icon(WallpaperToolbarIcon action) -> mat::VectorIcon {
    switch (action) {
    case WallpaperToolbarIcon::Playlists:
        return icons::playlist_play();
    case WallpaperToolbarIcon::Tweak:
        return icons::tune();
    case WallpaperToolbarIcon::Filter:
        return icons::filter_alt();
    case WallpaperToolbarIcon::Manage:
        return icons::hard_drive();
    case WallpaperToolbarIcon::Refresh:
        return icons::refresh();
    case WallpaperToolbarIcon::ManageAccounts:
        return icons::manage_accounts();
    }
    return icons::tune();
}

[[vui::compose]] auto sort_name(BrowserSortKey key) -> String {
    switch (key) {
    case BrowserSortKey::Name:
        return words::browse_name();
    case BrowserSortKey::Size:
        return words::browse_size();
    case BrowserSortKey::LastModified:
        return words::browse_modified();
    }
    return words::browse_sort();
}

auto label(ref<str> value, mat::TypographyRole role, vui::Color color, const mat::Theme &theme)
    -> cx::Element {
    auto format = theme.typography.get(role).format();
    format.wrap = vui::TextWrap::WordOrCharacter;
    return cx::text(value).format(format).color(color);
}

auto sort_arrow(bool ascending) -> mat::VectorIcon { return ascending ? icons::arrow_downward() : icons::arrow_upward(); }

template <class T>
struct Choice {
    T value;
    String (*name)(const words::Messages &);
};

constexpr Choice<LibraryGridSizing> sizing_choices[] {
    { LibraryGridSizing::Fill, [](const words::Messages &words) {
         return words.browse_fill();
     } },
    { LibraryGridSizing::Fixed, [](const words::Messages &words) {
         return words.browse_fixed();
     } },
};
constexpr Choice<LibraryLayout> layouts[] {
    { LibraryLayout::Grid, [](const words::Messages &words) {
         return words.browse_grid();
     } },
    { LibraryLayout::Masonry, [](const words::Messages &words) {
         return words.browse_masonry();
     } },
};
constexpr Choice<LibraryGridRatio> ratios[] {
    { LibraryGridRatio::Square, +[](const words::Messages &) {
         return "1:1"_Str;
     } },
    { LibraryGridRatio::Standard, +[](const words::Messages &) {
         return "4:3"_Str;
     } },
    { LibraryGridRatio::Wide, +[](const words::Messages &) {
         return "16:9"_Str;
     } },
    { LibraryGridRatio::Portrait, +[](const words::Messages &) {
         return "9:16"_Str;
     } },
};

template <class T>
[[vui::compose]]
auto view_choice(String caption, slice<Choice<T>> choices, T LibraryViewOptions::*field,
                 const LibraryViewOptions &current, const TweakControlsInputs &inputs,
                 const mat::Theme &theme) -> cx::Element {
    Vec<mat::SegmentedButtonItem> items;
    const auto messages = words::messages();
    for (auto choice : choices)
        items.push({ .key = cx::Key { vui::Serial(choice.value) }, .label = choice.name(messages), .selected = current.*field == choice.value });
    return cx::Column {
        label(caption.as_str(),
              mat::TypographyRole::LabelMedium,
              theme.colors.on_surface_variant,
              theme),
        mat::single_choice_segmented_button_row({
            .items = rstd::move(items),
            .on_selected =
                cx::Action<void(cx::Key)> {
                    [choices, field, view = inputs.view, save = inputs.save_view](cx::Key key) {
                        auto previous = vui::state::read(view);
                        if (!previous)
                            return;
                        for (auto choice : choices) {
                            if (key != cx::Key { vui::Serial(choice.value) })
                                continue;
                            auto next = previous->value();
                            next.*field = choice.value;
                            save(next);
                            break;
                        }
                    } },
            .options = { .size = Some(mat::ButtonSize::ExtraSmall), .equal_widths = false },
        }),
    }
        .gap(8);
}

[[vui::compose]]
auto tweak_value_slider(String caption, Option<String> description, u32 value, u32 minimum,
                        u32 maximum, u32 step, String (words::Messages::*display_value)(i64) const,
                        mat::ValueAction changed, const mat::Theme &theme) -> cx::Element {
    auto slider =
        mat::slider({
                        .label = caption.clone(),
                        .value = Scalar(value.to_primitive()),
                        .on_change = rstd::move(changed),
                        .input = { .minimum = Scalar(minimum.to_primitive()),
                                   .maximum = Scalar(maximum.to_primitive()),
                                   .step = Scalar(step.to_primitive()) },
                        .style = Some(mat::slider_style(theme, mat::SliderSize::ExtraSmall)),
                        .label_visibility = mat::SliderLabelVisibility::Floating,
                    })
            .weight(1);
    auto format = theme.typography.get(mat::TypographyRole::LabelMedium).format();
    format.max_lines = 1;
    const auto messages = words::messages();
    const auto value_text = (messages.*display_value)(i64(value.to_primitive()));
    const auto maximum_text = (messages.*display_value)(i64(maximum.to_primitive()));
    auto metric = cx::text(maximum_text.as_str()).format(format).style(NodeStyleBuilder {}.opacity(0).hit_test_visible(false).build());
    auto number = cx::text(value_text.as_str()).format(format).color(theme.colors.on_surface_variant).style(NodeStyleBuilder {}.horizontal(Alignment::End).vertical(Alignment::Center).hit_test_visible(false).build());
    auto readout_spacer = cx::native(vui::LayoutKind::Leaf)
                              .style(NodeStyleBuilder {}.width(2).hit_test_visible(false).build());
    auto items = cx::elements({
        label(caption.as_str(), mat::TypographyRole::LabelMedium, theme.colors.on_surface_variant, theme),
        cx::Row { rstd::move(slider), cx::Row { rstd::move(readout_spacer), cx::Stack { rstd::move(metric), rstd::move(number) } }.style(NodeStyleBuilder {}.vertical(Alignment::Center).hit_test_visible(false).build()) }
            .gap(8)
            .style(NodeStyleBuilder {}.horizontal(Alignment::Stretch).build()),
    });
    if (description) {
        items.push(label(description->as_str(), mat::TypographyRole::BodySmall, theme.colors.on_surface_variant, theme)
                       .style(NodeStyleBuilder {}.horizontal(Alignment::Stretch).build()));
    }
    return cx::column(rstd::move(items)).gap(4).style(NodeStyleBuilder {}.width(256).build());
}

[[vui::compose]]
auto view_slider(String caption, u32 LibraryViewOptions::*field, const LibraryViewOptions &current,
                 const TweakControlsInputs &inputs, u32 minimum, u32 maximum,
                 const mat::Theme &theme) -> cx::Element {
    const bool preview_size = field == &LibraryViewOptions::item_size;
    return tweak_value_slider(rstd::move(caption), None(), current.*field, minimum, maximum, preview_size ? u32(8) : u32(1), &words::Messages::browse_pixels, mat::ValueAction { [field, view = inputs.view, save = inputs.save_view](Scalar value) {
                                  auto previous = vui::state::read(view);
                                  if (!previous)
                                      return;
                                  auto next = previous->value();
                                  next.*field = u32(static_cast<unsigned>(value + 0.5));
                                  save(next);
                              } },
                              theme);
}

[[vui::compose]]
auto cache_slider(ImageCacheBudget budget, const ImageCachePreferences &values,
                  const TweakControlsInputs &inputs, const mat::Theme &theme) -> cx::Element {
    const bool decode = budget == ImageCacheBudget::Decode;
    return tweak_value_slider(decode ? words::browse_decode_cache() : words::browse_gpu_cache(),
                              Some(decode ? words::browse_decode_cache_hint() : words::browse_gpu_cache_hint()),
                              decode ? values.decode_mib : values.texture_mib,
                              u32 {},
                              image_cache_limit_mib(budget),
                              image_cache_step_mib,
                              &words::Messages::browse_mib,
                              mat::ValueAction { [budget, set = inputs.set_image_cache](Scalar value) {
                                  set(budget, normalize_image_cache_mib(f64(value), budget));
                              } },
                              theme);
}

[[vui::compose]]
auto view_form(const TweakControlsInputs &inputs, const cx::Content &badges, bool show_badges,
               const mat::Theme &theme) -> cx::Element {
    const auto view = cx::read(inputs.view);
    const cx::FlowRowOptions flow { .column_spacing = 16, .row_spacing = 16 };
    auto title = words::browse_tweak();
    auto items = cx::elements({ label(title.as_str(), mat::TypographyRole::TitleMedium, theme.colors.on_surface, theme) });
    if (show_badges)
        items.push(badges.compose(cx::Key { "tweak-badges"_str }));
    items.push(view_choice(words::browse_layout(), slice<Choice<LibraryLayout>>::from_array(layouts), &LibraryViewOptions::layout, view, inputs, theme));
    if (view.layout == LibraryLayout::Grid) {
        items.push(cx::flow_row(cx::elements({
                                    view_choice(words::browse_grid_sizing(), slice<Choice<LibraryGridSizing>>::from_array(sizing_choices), &LibraryViewOptions::sizing, view, inputs, theme),
                                    view_choice(words::browse_ratio(), slice<Choice<LibraryGridRatio>>::from_array(ratios), &LibraryViewOptions::ratio, view, inputs, theme),
                                }),
                                flow)
                       .style(NodeStyleBuilder {}.horizontal(Alignment::Stretch).build()));
    }
    items.push(cx::flow_row(cx::elements({
                                view_slider(words::browse_item_size(), &LibraryViewOptions::item_size, view, inputs, u32(112), u32(260), theme),
                                view_slider(words::browse_spacing(), &LibraryViewOptions::spacing, view, inputs, u32(0), u32(16), theme),
                            }),
                            flow)
                   .style(NodeStyleBuilder {}.horizontal(Alignment::Stretch).build()));
    const auto values = cx::read(inputs.image_caches);
    items.push(cx::flow_row(cx::elements({
                                cache_slider(ImageCacheBudget::Decode, values, inputs, theme),
                                cache_slider(ImageCacheBudget::Texture, values, inputs, theme),
                            }),
                            flow)
                   .style(NodeStyleBuilder {}.horizontal(Alignment::Stretch).build()));
    if (const auto error = cx::snapshot(inputs.view_error); !error.value().is_empty())
        items.push(label(error.value().as_str(), mat::TypographyRole::BodyMedium, theme.colors.error, theme));
    items.push(cx::native(vui::LayoutKind::Leaf).hit_test_visible(false));
    auto inset = [] {
        return cx::native(vui::LayoutKind::Leaf).style(NodeStyleBuilder {}.width(16).hit_test_visible(false).build());
    };
    return cx::Row { inset(), cx::column(rstd::move(items)).gap(16).weight(1), inset() }
        .style(NodeStyleBuilder {}.horizontal(Alignment::Stretch).build());
}
} // namespace

export [[vui::compose]]
auto library_sort_chip(const BrowserFilterSnapshot::Ptr &browser, cx::NodeRef anchor,
                       mat::ClickAction open) -> cx::Element {
    const auto sort = browser->primary_sort();
    const auto shown = sort ? *sort : BrowserSort {};
    return mat::assist_chip(
               {
                   .label = sort_name(shown.key),
                   .on_click = open,
                   .enabled = browser->loaded && !browser->saving && !browser->loading,
                   .content_padding = Some(vui::Insets { 16, 0, 8, 0 }),
                   .spacing = Some(Scalar(4)),
                   .trailing = Some(mat::ChipSlot {
                       [arrow = sort_arrow(shown.ascending)](const mat::ChipContentScope &scope) {
                           return icons::render(arrow, scope.icon_size, scope.color);
                       } }),
               })
        .reference(rstd::move(anchor));
}

export [[vui::compose]]
auto library_sort_menu(bool open, cx::NodeRef anchor, const LibraryControlsInputs &inputs,
                       mat::ClickAction close) -> cx::Element {
    auto entries = cx::Content { [inputs, close] [[vui::compose]] () -> cx::Element {
        const auto browser = cx::read(inputs.browser);
        const auto &current = *browser;
        const auto sort = current.primary_sort();
        const auto selected = sort ? *sort : BrowserSort {};
        constexpr BrowserSortKey keys[] { BrowserSortKey::Name, BrowserSortKey::Size, BrowserSortKey::LastModified };
        Vec<cx::Element> items;
        for (vui::Index index = 0; index < 3; ++index) {
            const auto key = keys[index];
            const auto active = selected.key == key;
            const BrowserSort next { key, active ? !selected.ascending : selected.ascending };
            auto leading = mat::ButtonSlot { [active, arrow = sort_arrow(selected.ascending)](
                                                 const mat::ButtonContentScope &scope) -> cx::Element {
                if (active)
                    return icons::render(arrow, scope.icon_size, scope.color);
                return cx::native(vui::LayoutKind::Leaf).style(NodeStyleBuilder {}.width(scope.icon_size).height(scope.icon_size).hit_test_visible(false).build());
            } };
            items.push(mat::dropdown_menu_item({
                .label = sort_name(key),
                .on_click = mat::ClickAction { [apply = inputs.sort, next, close] {
                    close();
                    apply(next);
                } },
                .enabled = current.loaded && !current.saving && !current.loading,
                .position = { index, 3 },
                .item_height = Some(Scalar(48)),
                .leading = Some(rstd::move(leading)),
            }));
        }
        return mat::dropdown_menu_group({
                                            .items = rstd::move(items),
                                            .options = { .item_spacing = 2 },
                                        })
            .style(NodeStyleBuilder {}.min_width(200).horizontal(Alignment::Stretch).build());
    } };
    return mat::dropdown_menu({
        .expanded = open,
        .anchor = rstd::move(anchor),
        .on_dismiss_request =
            cx::Action<void(vui::PopupCloseReason)> { [close](vui::PopupCloseReason) {
                close();
            } },
        .options = { .offset = { 0, -8 } },
        .content = rstd::move(entries),
    });
}

[[vui::compose]]
auto library_toolbar_button(WallpaperToolbarIcon action, String caption, mat::ClickAction clicked,
                            bool checked = false, bool enabled = true) -> cx::Element {
    auto icon = icons::slot(toolbar_icon(action), checked);
    return mat::tooltip_box({
        .anchor = mat::icon_button({
                                       .label = caption.clone(),
                                       .on_click = clicked,
                                       .enabled = enabled,
                                       .variant = checked ? mat::IconButtonVariant::FilledTonal
                                                          : mat::IconButtonVariant::Standard,
                                       .content = rstd::move(icon),
                                   })
                      .layout(NodeStyleBuilder {}
                                  .width(toolbar_button_size)
                                  .height(toolbar_button_size)
                                  .build()
                                  .layout),
        .options = { .placement = mat::TooltipPlacement::Below },
        .content = mat::TooltipContent { [caption = rstd::move(caption)](const mat::TooltipScope &) {
            return mat::plain_tooltip({ .label = caption.clone() });
        } },
    });
}

export auto library_toolbar_item(WallpaperToolbarIcon action, String caption, mat::ClickAction clicked,
                                 bool checked = false, bool enabled = true) -> mat::ButtonGroupItem {
    return {
        cx::Key { vui::Serial(action) },
        mat::ButtonGroupItemSlot { [action, caption = caption.clone(), clicked, checked, enabled](
                                       const mat::ButtonGroupItemScope &) {
            return library_toolbar_button(action, caption.clone(), clicked, checked, enabled);
        } },
        mat::ButtonGroupMenuSlot {
            [action, caption = rstd::move(caption), clicked, checked, enabled](
                mat::ClickAction dismiss) {
                return mat::dropdown_menu_item({
                    .label = caption.clone(),
                    .on_click = mat::ClickAction { [dismiss, clicked] {
                        dismiss();
                        clicked();
                    } },
                    .enabled = enabled,
                    .selected = Some(bool(checked)),
                    .leading = Some(icons::slot(toolbar_icon(action))),
                });
            } },
        { .preferred_width = toolbar_button_size, .compression_limit = 0, .enabled = enabled },
    };
}

export [[vui::compose]]
auto library_toolbar_actions(Vec<mat::ButtonGroupItem> actions) -> cx::Element {
    return mat::toolbar_actions({
                                    .key = cx::Key { "wallpaper-toolbar"_str },
                                    .actions = rstd::move(actions),
                                    .overflow_label = Some(words::detail_more()),
                                })
        .style(NodeStyleBuilder {}
                   .horizontal(Alignment::End)
                   .vertical(Alignment::Center)
                   .hit_self(false)
                   .build());
}

export [[vui::compose]]
auto tweak_controls_overlay(bool open, const TweakControlsInputs &inputs, Option<cx::Content> badges,
                            mat::ClickAction close, Option<cx::Content> overlay_content = {})
    -> cx::Element {
    const auto theme = mat::current_theme();
    const bool show_badges = badges.is_some();
    auto badge_content = badges ? rstd::move(badges).unwrap() : cx::Content { [] {
        return cx::Element {};
    } };
    using Sheet = mat::BottomSheetValue;
    return mat::modal_bottom_sheet({
        .value = open ? Sheet::Expanded : Sheet::Hidden,
        .on_value_change = cx::Action<void(Sheet)> { [close](Sheet value) {
            if (value == Sheet::Hidden)
                close();
        } },
        .options = { .max_width = 560,
                     .allow_partial = false,
                     .container_color = Some(vui::Color(theme.colors.surface)),
                     .wide_side_margin = Some(Scalar(56)),
                     .top_margin = 72,
                     .scroll_content = true,
                     .hide_motion = mat::MotionRole::DefaultSpatial },
        .modal = { .scrim = Some(vui::Color(0, 0, 0, 0)),
                   .overlay_content = rstd::move(overlay_content) },
        .sheet = cx::Content { [inputs, badge_content, show_badges, theme] [[vui::compose]] {
            return mat::tooltip_host({
                .content =
                    cx::Content { [inputs, badge_content, show_badges, theme] [[vui::compose]] {
                        return view_form(inputs, badge_content, show_badges, theme);
                    } },
            });
        } },
    });
}

export [[vui::compose]]
auto library_controls_overlay(bool open, const LibraryControlsInputs &inputs, const BadgeControls &badges,
                              mat::ClickAction open_badges, mat::ClickAction close,
                              Option<cx::Content> overlay_content) -> cx::Element {
    return tweak_controls_overlay(open, inputs.tweak, Some(cx::Content { [badges, open_badges] [[vui::compose]] {
                                      return badge_tweak_section(badges, open_badges);
                                  } }),
                                  rstd::move(close),
                                  rstd::move(overlay_content));
}
} // namespace waywallen::vui_ui
