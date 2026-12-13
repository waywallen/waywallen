export module waywallen.vui_ui:settings.exclusions_model;
import rstd;

using namespace rstd::prelude;

namespace waywallen::vui_ui {
export enum class WindowExclusionType { ApplicationId,
                                        WindowTitle };
export enum class WindowExclusionBucket { ApplicationId,
                                          ApplicationPattern,
                                          WindowTitle,
                                          TitlePattern };

export enum class PlaybackField { ApplicationId,
                                  ApplicationName,
                                  ProcessBinary,
                                  NodeName,
                                  MediaName };
export inline constexpr PlaybackField playback_fields[] {
    PlaybackField::ApplicationId, PlaybackField::ApplicationName, PlaybackField::ProcessBinary, PlaybackField::NodeName, PlaybackField::MediaName
};

export struct PlaybackExclusionBucket {
    PlaybackField field;
    bool pattern {};
    bool operator==(const PlaybackExclusionBucket &) const = default;
};

constexpr unsigned playback_field_count = sizeof(playback_fields) / sizeof(PlaybackField);

export struct PlaybackStream {
    String values[playback_field_count];

    auto value(PlaybackField field) const -> ref<str> { return values[unsigned(field)].as_str(); }
};

auto has_wildcard(ref<str> value) -> bool {
    for (auto byte : value.as_bytes())
        if (byte == u8('*') || byte == u8('?'))
            return true;
    return false;
}

export auto exclusion_type(WindowExclusionBucket bucket) -> WindowExclusionType {
    return unsigned(bucket) < 2 ? WindowExclusionType::ApplicationId : WindowExclusionType::WindowTitle;
}

export auto exclusion_bucket(WindowExclusionType type, ref<str> value) -> WindowExclusionBucket {
    const bool wildcard = has_wildcard(value);
    if (type == WindowExclusionType::ApplicationId)
        return wildcard ? WindowExclusionBucket::ApplicationPattern : WindowExclusionBucket::ApplicationId;
    return wildcard ? WindowExclusionBucket::TitlePattern : WindowExclusionBucket::WindowTitle;
}

export auto exclusion_bucket(PlaybackField field, ref<str> value) -> PlaybackExclusionBucket {
    return { field, has_wildcard(value) };
}

auto bucket_index(WindowExclusionBucket bucket) -> unsigned { return unsigned(bucket); }
auto bucket_index(PlaybackExclusionBucket bucket) -> unsigned {
    return unsigned(bucket.field) * 2 + unsigned(bucket.pattern);
}

auto comes_before(ref<str> first, ref<str> second) -> bool {
    const auto a = first.as_bytes();
    const auto b = second.as_bytes();
    const auto count = rstd::cmp::min(a.len(), b.len());
    for (auto i = usize {}; i < count; ++i) {
        if (a[i] != b[i])
            return a[i] < b[i];
    }
    return a.len() < b.len();
}

template <class Bucket, unsigned Fields>
struct ExclusionRules {
    Vec<String> lists[Fields * 2];

    auto clone() const -> ExclusionRules {
        ExclusionRules result;
        for (unsigned i {}; i < Fields * 2; ++i)
            result.lists[i] = lists[i].clone();
        return result;
    }

    auto rules(Bucket bucket) const -> const Vec<String> & { return lists[bucket_index(bucket)]; }
    auto count() const -> usize {
        usize total {};
        for (const auto &list : lists)
            total += list.len();
        return total;
    }

    auto contains(Bucket bucket, ref<str> value) const -> bool {
        for (const auto &item : rules(bucket))
            if (item.as_str() == value)
                return true;
        return false;
    }

    auto can_add(Bucket bucket, ref<str> value) const -> bool {
        if (value.is_empty() || value.len() > usize(256))
            return false;
        for (auto byte : value.as_bytes())
            if (byte == u8(0))
                return false;
        const auto first = (bucket_index(bucket) / 2) * 2;
        return lists[first].len() + lists[first + 1].len() < usize(64) && !contains(bucket, value);
    }

    auto add(Bucket bucket, ref<str> value) -> bool {
        if (!can_add(bucket, value))
            return false;
        auto &list = lists[bucket_index(bucket)];
        auto index = usize {};
        while (index < list.len() && comes_before(list[index].as_str(), value))
            ++index;
        list.insert(index, String::make(value));
        return true;
    }

    auto remove(Bucket bucket, ref<str> value) -> bool {
        auto &list = lists[bucket_index(bucket)];
        const auto before = list.len();
        list.retain([value](const String &item) {
            return item.as_str() != value;
        });
        return before != list.len();
    }
};

export using WindowExclusionRules = ExclusionRules<WindowExclusionBucket, 2>;
export using PlaybackExclusionRules = ExclusionRules<PlaybackExclusionBucket, playback_field_count>;
}
