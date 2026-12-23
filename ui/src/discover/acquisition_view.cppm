export module waywallen.vui_ui:discover.acquisition_view;
import :backend.plugin_translation;
import :discover.acquisition;
import :discover.detail_info;
import :discover.model;
import :l10n.remote;
import rstd;
import vui;
import vui.material3;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::rc::Rc;
using vui::Alignment;
using vui::Scalar;

namespace cx = vui::compose;
namespace mat = vui::material3;

namespace waywallen::vui_ui {
export struct AcquisitionActions {
    AcquisitionSnapshot::Ptr snapshot;
    DiscoverSnapshot::Source source;
    PluginTranslations::Ptr translations;
    cx::Action<void(AcquisitionIntent)> submit;

    AcquisitionActions(AcquisitionSnapshot::Ptr snapshot, DiscoverSnapshot::Source source,
                       PluginTranslations::Ptr translations, cx::Action<void(AcquisitionIntent)> submit)
        : snapshot(rstd::move(snapshot)),
          source(rstd::move(source)),
          translations(rstd::move(translations)),
          submit(rstd::move(submit)) {}
};

namespace {
namespace remote = l10n::remote;
using Command = AcquisitionCommand;
using Phase = AcquisitionPhase;

auto message(String text, const mat::Theme &theme, cx::Modifier modifier = {}) -> cx::Element {
    return mat::text({
        .value = rstd::move(text),
        .role = mat::TypographyRole::BodySmall,
        .color = Some(vui::Color(theme.colors.on_surface_variant)),
        .modifier = rstd::move(modifier),
        .wrap = Some(vui::TextWrap::WordOrCharacter),
    });
}

auto command_action(Command cmd, const DiscoverSnapshot::Row &row,
                    const AcquisitionActions &actions) -> mat::ClickAction {
    return mat::ClickAction {
        [cmd, row = row.clone(), source = actions.source.clone(), submit = actions.submit] {
            submit({ cmd, row.clone(), source.clone() });
        }
    };
}

[[vui::compose]]
auto footer_button(cx::Modifier modifier, String label, mat::ClickAction click, mat::ButtonVariant variant,
                   bool enabled, const mat::Theme &theme) -> cx::Element {
    auto style = mat::button_style(theme, variant);
    style.minimum_interactive_size = style.container_height;
    return mat::button({
        .label = rstd::move(label),
        .on_click = rstd::move(click),
        .enabled = enabled,
        .variant = variant,
        .style = Some(style),
        .size = Some(mat::ButtonSize::Small),
        .modifier = rstd::move(modifier),
    });
}

[[vui::compose]]
auto download_progress(Scalar width, String label, bool has_transfer, u64 received, Option<u64> total,
                       const mat::Theme &theme) -> cx::Element {
    const bool known = has_transfer && total && *total != u64();
    const auto fraction = known ? Some(Scalar(rstd::cmp::min(received, *total).to_primitive()) /
                                       Scalar(total->to_primitive()))
                                : None<Scalar>();
    auto body = cx::elements({ mat::linear_progress_indicator({ .progress = fraction,
                                                                .extent = Some(width),
                                                                .thickness = Some(Scalar(4)),
                                                                .label = rstd::move(label),
                                                                .linear_motion = { .determinate = Some(mat::ProgressIndicatorTween {
                                                                                       .duration_ns = 150'000'000,
                                                                                       .easing = mat::MotionEasing::Standard }),
                                                                                   .indeterminate = mat::LinearIndeterminateMotion::Disjoint } }) });
    if (has_transfer) {
        const auto units = l10n::remote::messages();
        auto bytes = remote_byte_count(received, units);
        if (known)
            bytes = rstd::format("{} / {}", bytes.as_str(), remote_byte_count(*total, units).as_str());
        body.push(cx::row({ .modifier = cx::Modifier {}.width(width), .gap = 8 }, [&](cx::RowScope &row) {
            row.add(message(rstd::move(bytes), theme, row.weight(1)));
            if (fraction)
                row.add(message(rstd::format("{}%", static_cast<int>(*fraction * 100)), theme));
        }));
    }
    return cx::column({ .modifier = cx::Modifier {}.width(width), .gap = 4 }, rstd::move(body));
}

[[vui::compose]]
auto download_actions(Scalar width, const DiscoverSnapshot::Row &row,
                      Rc<const AcquisitionActions> input, const mat::Theme &theme) -> cx::Element {
    const auto &actions = *input;
    const auto *entry = actions.snapshot->find(row->source_id.as_str(), row->id.as_str());
    const auto phase = entry ? entry->phase : Phase::Idle;
    const bool installed = entry && entry->installed ? *entry->installed : row->downloaded;
    const bool running = !installed && (phase == Phase::Pending || phase == Phase::Downloading);
    const auto locale = cx::current_locale().message_locale;

    String label;
    if (installed)
        label = remote::acquire_remove();
    else if (running)
        label = phase == Phase::Pending ? remote::acquire_queued() : remote::acquire_downloading();
    else {
        label = actions.source->display_download_label(*actions.translations, locale.as_str());
        if (label.is_empty())
            label = phase == Phase::Failed ? remote::acquire_retry() : remote::acquire_download();
    }
    auto body = cx::elements({});
    if (running) {
        const auto &transfer = entry->transfer;
        body.push(download_progress(width, label.clone(), bool(transfer), transfer ? transfer->received : u64(), transfer && transfer->total ? Some(u64(*transfer->total)) : None<u64>(), theme)
                      .key(cx::Key { "download-progress"_str }));
    }
    const auto variant = installed ? mat::ButtonVariant::FilledTonal : mat::ButtonVariant::Filled;
    auto tooltip = installed ? String {} : actions.source->display_download_tooltip(*actions.translations, locale.as_str());
    const bool show_tooltip = !tooltip.is_empty();
    auto modifier = cx::Modifier {}.width(width).then(mat::tooltip_trigger(
        mat::TooltipContent { [tooltip = rstd::move(tooltip)](const mat::TooltipScope &) {
            return mat::plain_tooltip({ .label = tooltip.clone() });
        } },
        { .enabled = show_tooltip, .passive_hover = true }));
    auto click = command_action(installed ? Command::Remove : Command::Download, row, actions);
    const bool enabled = installed || (actions.source->download_enabled && !running);
    body.push(footer_button(rstd::move(modifier), rstd::move(label), rstd::move(click), variant, enabled, theme)
                  .key(cx::Key { "download-control"_str }));
    return cx::column({ .modifier = cx::Modifier {}.width(width), .gap = 8 }, rstd::move(body));
}

[[vui::compose]]
auto subscription_actions(Scalar width, const DiscoverSnapshot::Row &row,
                          Rc<const AcquisitionActions> input, const mat::Theme &theme)
    -> cx::Element {
    const auto &actions = *input;
    const auto *entry = actions.snapshot->find(row->source_id.as_str(), row->id.as_str());
    const auto subscribed = entry ? entry->subscribed : None<bool>();
    const bool busy = entry && entry->busy;
    const auto command = !subscribed   ? Command::RefreshSubscription
                         : *subscribed ? Command::Unsubscribe
                                       : Command::Subscribe;
    auto label = busy ? remote::acquire_subscription_busy() : !subscribed ? remote::acquire_retry()
                                                          : *subscribed   ? remote::acquire_unsubscribe()
                                                                          : remote::acquire_subscribe();
    const auto variant = !busy && subscribed && *subscribed ? mat::ButtonVariant::FilledTonal : mat::ButtonVariant::Filled;
    return footer_button(cx::Modifier {}.width(width), rstd::move(label), command_action(command, row, actions), variant, !busy, theme);
}
} // namespace

export [[vui::compose]]
auto acquisition_view(Scalar width, DiscoverSnapshot::Row row, Rc<const AcquisitionActions> actions)
    -> cx::Element {
    if (!actions || actions->source->acquisition == AcquisitionCapability::None ||
        row->source_id != actions->source->id)
        return {};
    const auto theme = mat::current_theme();
    constexpr Scalar inset = 16;
    const auto inner = rstd::cmp::max(Scalar(1), width - inset * 2);
    auto body = actions->source->acquisition == AcquisitionCapability::Download
                    ? download_actions(inner, row, actions, theme)
                    : subscription_actions(inner, row, actions, theme);
    const auto locale = cx::current_locale().message_locale;
    auto hint = actions->source->display_hint(*actions->translations, locale.as_str());
    return cx::column(
        { .modifier = cx::Modifier {}.width(width).padding(vui::Insets { 0, 8, 0, 8 }),
          .horizontal = Some(Alignment::Center) },
        { cx::column({ .modifier = cx::Modifier {}.width(inner), .gap = 8 },
                     { rstd::move(body), hint.is_empty() ? cx::Element {} : message(rstd::move(hint), theme) }) });
}
} // namespace waywallen::vui_ui
