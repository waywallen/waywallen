export module waywallen.vui_ui:settings.exclusions_model;
import rstd;

using namespace rstd::prelude;

namespace waywallen::vui_ui
{
export enum class WindowExclusionType { ApplicationId, WindowTitle };
export enum class WindowExclusionBucket { ApplicationId, ApplicationPattern, WindowTitle, TitlePattern };

export auto exclusion_type(WindowExclusionBucket bucket) -> WindowExclusionType {
    return unsigned(bucket) < 2 ? WindowExclusionType::ApplicationId : WindowExclusionType::WindowTitle;
}

export auto exclusion_bucket(WindowExclusionType type, ref<str> value) -> WindowExclusionBucket {
    bool wildcard{};
    for (auto byte : value.as_bytes()) {
        if (byte == u8('*') || byte == u8('?')) { wildcard = true; break; }
    }
    if (type == WindowExclusionType::ApplicationId)
        return wildcard ? WindowExclusionBucket::ApplicationPattern : WindowExclusionBucket::ApplicationId;
    return wildcard ? WindowExclusionBucket::TitlePattern : WindowExclusionBucket::WindowTitle;
}

namespace {
auto comes_before(ref<str> first, ref<str> second) -> bool {
    const auto a = first.as_bytes();
    const auto b = second.as_bytes();
    const auto count = rstd::cmp::min(a.len(), b.len());
    for (auto i = usize{}; i < count; ++i) {
        if (a[i] != b[i]) return a[i] < b[i];
    }
    return a.len() < b.len();
}
}

export struct WindowExclusionRules {
    Vec<String> lists[4];

    auto clone() const -> WindowExclusionRules {
        WindowExclusionRules result;
        for (unsigned index{}; index < 4; ++index) result.lists[index] = lists[index].clone();
        return result;
    }

    auto rules(WindowExclusionBucket bucket) const -> const Vec<String>& { return lists[unsigned(bucket)]; }
    auto count() const -> usize { return lists[0].len() + lists[1].len() + lists[2].len() + lists[3].len(); }

    auto can_add(WindowExclusionBucket bucket, ref<str> value) const -> bool {
        const auto first = (unsigned(bucket) / 2) * 2;
        if (value.is_empty() || lists[first].len() + lists[first + 1].len() >= usize(64)) return false;
        for (const auto& item : rules(bucket)) if (item.as_str() == value) return false;
        return true;
    }

    auto add(WindowExclusionBucket bucket, ref<str> value) -> bool {
        if (!can_add(bucket, value)) return false;
        auto& list = lists[unsigned(bucket)];
        auto index = usize{};
        while (index < list.len() && comes_before(list[index].as_str(), value)) ++index;
        list.insert(index, String::make(value));
        return true;
    }

    auto remove(WindowExclusionBucket bucket, ref<str> value) -> bool {
        auto& list = lists[unsigned(bucket)];
        const auto before = list.len();
        list.retain([value](const String& item) { return item.as_str() != value; });
        return before != list.len();
    }
};
}
