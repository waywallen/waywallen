export module waywallen.vui_ui:library.filter_rules;
import rstd;
import waywallen.control;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace pb = p_waywallen::p_control::p_v1;

export namespace waywallen::vui_ui {
enum class FilterField {
    Name,
    WallpaperType,
    Library,
    Width,
    Height,
    Orientation,
    AspectRatio,
    Size,
    ContentRating,
    Tags
};
enum class FilterCondition {
    Is,
    IsNot,
    Contains,
    ContainsNot,
    Equal,
    NotEqual,
    Less,
    LessEqual,
    Greater,
    GreaterEqual
};
enum class FilterOperation {
    And,
    Or
};

enum class FilterOrientation {
    Landscape,
    Portrait,
    Square,
    Unknown
};

inline constexpr FilterOrientation filter_orientations[] = {
    FilterOrientation::Landscape,
    FilterOrientation::Portrait,
    FilterOrientation::Square,
    FilterOrientation::Unknown,
};

auto orientation_code(FilterOrientation value) -> i32;

struct FilterAspectRatio {
    u32 width, height;

    bool valid() const { return width > u32() && height > u32(); }
    bool operator==(const FilterAspectRatio &) const = default;
};

struct FilterRule {
    u64 key;
    i32 group;
    FilterField field;
    FilterCondition condition { FilterCondition::Contains };
    String text;
    i64 number {};
    Vec<String> tags;
    FilterOrientation orientation { FilterOrientation::Landscape };

    FilterRule(u64 key, i32 group, FilterField field = FilterField::Name)
        : key(key), group(group), field(field) {}

    void set_aspect_ratio(String input);
    void set_aspect_ratio(FilterAspectRatio value);
    auto aspect_ratio_text() const -> ref<str> { return ratio_text_.as_str(); }
    auto aspect_ratio() const -> Option<FilterAspectRatio> { return ratio_; }

    auto clone() const -> FilterRule;
    bool operator==(const FilterRule &) const;

  private:
    String ratio_text_;
    Option<FilterAspectRatio> ratio_;
};

struct FilterWire {
    Vec<Box<pb::M_WallpaperFilterRule>> filters;
    Vec<Box<pb::M_FilterLogic>> logics;
};

class FilterRules {
    struct Link {
        i32 first, second;
        FilterOperation operation;
        bool operator==(const Link &) const = default;
    };

    Vec<FilterRule> rows_;
    Vec<Link> links_;
    u64 next_key_ { 1 };

    auto previous_group(i32 group) const -> Option<i32>;
    auto has_group(i32 group) const -> bool;
    void prune_links(i32 group);

  public:
    FilterRules() = default;
    FilterRules(const FilterRules &);
    auto operator=(const FilterRules &) -> FilterRules &;
    FilterRules(FilterRules &&) = default;
    auto operator=(FilterRules &&) -> FilterRules & = default;

    auto clone() const -> FilterRules { return FilterRules(*this); }
    bool operator==(const FilterRules &) const;

    static auto decode(const Vec<Box<pb::M_WallpaperFilterRule>> &,
                       const Vec<Box<pb::M_FilterLogic>> &) -> Result<FilterRules, String>;
    auto encode() const -> Result<FilterWire, String>;
    auto valid() const -> bool;

    auto rules() const -> const Vec<FilterRule> & { return rows_; }
    auto find(u64 key) const -> const FilterRule *;
    auto find(u64 key) -> FilterRule *;
    auto append_group() -> Option<i32>;
    auto append_rule(i32 group) -> Option<u64>;
    auto move_rule(u64 key, i32 group) -> bool;
    auto erase_group(i32 group) -> bool;
    auto erase_rule(u64 key) -> bool;
    auto set_field(u64 key, FilterField field) -> bool;
    auto logic_before(i32 group) const -> FilterOperation;
    auto set_logic_before(i32 group, FilterOperation operation) -> bool;
    auto has_nonadjacent_logics() const -> bool;
};
} // namespace waywallen::vui_ui

namespace waywallen::vui_ui {
namespace {
template <class Value, class Wire>
struct WireCode {
    Value value;
    Wire wire;
};

using Type = pb::E_WallpaperFilterType;
using Text = pb::E_StringCondition;
using Number = pb::E_IntCondition;
using Logic = pb::E_LogicOp;
using Orientation = pb::E_WallpaperOrientation;
constexpr WireCode<FilterField, Type> fields[] = {
    { FilterField::Name, Type::v_WALLPAPER_FILTER_TYPE_NAME },
    { FilterField::WallpaperType, Type::v_WALLPAPER_FILTER_TYPE_WP_TYPE },
    { FilterField::Library, Type::v_WALLPAPER_FILTER_TYPE_LIBRARY },
    { FilterField::Width, Type::v_WALLPAPER_FILTER_TYPE_WIDTH },
    { FilterField::Height, Type::v_WALLPAPER_FILTER_TYPE_HEIGHT },
    { FilterField::Orientation, Type::v_WALLPAPER_FILTER_TYPE_ORIENTATION },
    { FilterField::AspectRatio, Type::v_WALLPAPER_FILTER_TYPE_ASPECT_RATIO },
    { FilterField::Size, Type::v_WALLPAPER_FILTER_TYPE_SIZE },
    { FilterField::ContentRating, Type::v_WALLPAPER_FILTER_TYPE_CONTENT_RATING },
    { FilterField::Tags, Type::v_WALLPAPER_FILTER_TYPE_TAG },
};
constexpr WireCode<FilterOrientation, Orientation> orientations[] = {
    { FilterOrientation::Landscape, Orientation::v_WALLPAPER_ORIENTATION_LANDSCAPE },
    { FilterOrientation::Portrait, Orientation::v_WALLPAPER_ORIENTATION_PORTRAIT },
    { FilterOrientation::Square, Orientation::v_WALLPAPER_ORIENTATION_SQUARE },
    { FilterOrientation::Unknown, Orientation::v_WALLPAPER_ORIENTATION_UNKNOWN },
};
constexpr WireCode<FilterCondition, Text> string_conditions[] = {
    { FilterCondition::Is, Text::v_STRING_CONDITION_IS },
    { FilterCondition::IsNot, Text::v_STRING_CONDITION_IS_NOT },
    { FilterCondition::Contains, Text::v_STRING_CONDITION_CONTAINS },
    { FilterCondition::ContainsNot, Text::v_STRING_CONDITION_CONTAINS_NOT },
};
constexpr WireCode<FilterCondition, Number> number_conditions[] = {
    { FilterCondition::Equal, Number::v_INT_CONDITION_EQUAL },
    { FilterCondition::NotEqual, Number::v_INT_CONDITION_EQUAL_NOT },
    { FilterCondition::Less, Number::v_INT_CONDITION_LESS },
    { FilterCondition::LessEqual, Number::v_INT_CONDITION_LESS_EQUAL },
    { FilterCondition::Greater, Number::v_INT_CONDITION_GREATER },
    { FilterCondition::GreaterEqual, Number::v_INT_CONDITION_GREATER_EQUAL },
};
constexpr WireCode<FilterOperation, Logic> operations[] = {
    { FilterOperation::And, Logic::v_LOGIC_OP_AND },
    { FilterOperation::Or, Logic::v_LOGIC_OP_OR },
};

template <class Value, class Wire, decltype(sizeof(0)) N>
auto read_code(i32 code, const WireCode<Value, Wire> (&table)[N]) -> Option<Value> {
    for (const auto &row : table)
        if (i32(static_cast<int>(row.wire)) == code)
            return Some(Value(row.value));
    return None();
}

template <class Value, class Wire, decltype(sizeof(0)) N>
auto write_code(Value value, const WireCode<Value, Wire> (&table)[N]) -> Option<i32> {
    for (const auto &row : table)
        if (row.value == value)
            return Some(i32(static_cast<int>(row.wire)));
    return None();
}

enum class Kind {
    String,
    Number,
    Orientation,
    AspectRatio,
    Tags
};

auto kind(FilterField field) -> Kind {
    switch (field) {
    case FilterField::Library:
    case FilterField::Width:
    case FilterField::Height:
    case FilterField::Size:
        return Kind::Number;
    case FilterField::Orientation:
        return Kind::Orientation;
    case FilterField::AspectRatio:
        return Kind::AspectRatio;
    case FilterField::Tags:
        return Kind::Tags;
    default:
        return Kind::String;
    }
}

auto rule_valid(const FilterRule &rule) -> bool {
    if (rule.group < i32() || !write_code(rule.field, fields))
        return false;
    if (rule.field == FilterField::Library)
        return rule.number > i64() && (rule.condition == FilterCondition::Equal ||
                                       rule.condition == FilterCondition::NotEqual);
    if (rule.field == FilterField::Orientation)
        return write_code(rule.orientation, orientations) &&
               (rule.condition == FilterCondition::Is || rule.condition == FilterCondition::IsNot);
    if (rule.field == FilterField::AspectRatio)
        return rule.aspect_ratio() && write_code(rule.condition, number_conditions);
    return kind(rule.field) == Kind::Number ? bool(write_code(rule.condition, number_conditions))
                                            : bool(write_code(rule.condition, string_conditions));
}

auto decode_rule(const pb::M_WallpaperFilterRule &value, u64 key) -> Option<FilterRule> {
    const auto field = read_code(value.f_type, fields);
    if (!field || !value.o_payload)
        return None();
    const auto &payload = *value.o_payload;
    auto row = FilterRule { key, value.f_group, *field };
    Option<FilterCondition> condition;
    const auto type = kind(*field);
    if (type == Kind::Orientation && payload.is_orientation_filter()) {
        const auto &data = *payload.as_orientation_filter();
        const auto orientation = read_code(data.f_value, orientations);
        if (!orientation)
            return None();
        row.orientation = *orientation;
        condition = Some(data.f_exclude ? FilterCondition::IsNot : FilterCondition::Is);
    } else if (type == Kind::AspectRatio && payload.is_aspect_ratio_filter()) {
        const auto &data = *payload.as_aspect_ratio_filter();
        condition = read_code(data.f_condition, number_conditions);
        row.set_aspect_ratio(FilterAspectRatio { data.f_width, data.f_height });
    } else if (type == Kind::Number && payload.is_int_filter()) {
        const auto &data = *payload.as_int_filter();
        condition = read_code(data.f_condition, number_conditions);
        row.number = data.f_value;
    } else if ((type == Kind::String || type == Kind::Tags) && payload.is_string_filter()) {
        const auto &data = *payload.as_string_filter();
        condition = read_code(data.f_condition, string_conditions);
        if (*field == FilterField::Tags)
            row.tags.push(data.f_value.clone());
        else
            row.text = data.f_value.clone();
    } else if (*field == FilterField::Tags && payload.is_tag_filter()) {
        const auto &data = *payload.as_tag_filter();
        condition = read_code(data.f_condition, string_conditions);
        row.tags = data.f_values.clone();
    }
    if (!condition)
        return None();
    row.condition = *condition;
    if (!rule_valid(row))
        return None();
    return Some(rstd::move(row));
}

auto encode_rule(const FilterRule &row) -> Box<pb::M_WallpaperFilterRule> {
    using Payload = pb::M_WallpaperFilterRule::C_o_payload;
    auto wire = Box<pb::M_WallpaperFilterRule>::make();
    wire->f_type = write_code(row.field, fields).unwrap();
    wire->f_group = row.group;
    switch (kind(row.field)) {
    case Kind::String: {
        auto value = Box<pb::M_WallpaperStringFilter>::make();
        value->f_condition = write_code(row.condition, string_conditions).unwrap();
        value->f_value = row.text.clone();
        wire->o_payload = Some(Payload::make_string_filter(rstd::move(value)));
        break;
    }
    case Kind::Number: {
        auto value = Box<pb::M_WallpaperIntFilter>::make();
        value->f_condition = write_code(row.condition, number_conditions).unwrap();
        value->f_value = row.number;
        wire->o_payload = Some(Payload::make_int_filter(rstd::move(value)));
        break;
    }
    case Kind::Orientation: {
        auto value = Box<pb::M_WallpaperOrientationFilter>::make();
        value->f_value = orientation_code(row.orientation);
        value->f_exclude = row.condition == FilterCondition::IsNot;
        wire->o_payload = Some(Payload::make_orientation_filter(rstd::move(value)));
        break;
    }
    case Kind::AspectRatio: {
        auto value = Box<pb::M_WallpaperAspectRatioFilter>::make();
        const auto ratio = row.aspect_ratio().unwrap();
        value->f_width = ratio.width;
        value->f_height = ratio.height;
        value->f_condition = write_code(row.condition, number_conditions).unwrap();
        wire->o_payload = Some(Payload::make_aspect_ratio_filter(rstd::move(value)));
        break;
    }
    case Kind::Tags: {
        auto value = Box<pb::M_WallpaperTagFilter>::make();
        value->f_condition = write_code(row.condition, string_conditions).unwrap();
        value->f_values = row.tags.clone();
        wire->o_payload = Some(Payload::make_tag_filter(rstd::move(value)));
        break;
    }
    }
    return wire;
}
} // namespace

auto orientation_code(FilterOrientation value) -> i32 {
    return write_code(value, orientations).unwrap();
}

void FilterRule::set_aspect_ratio(String input) {
    ratio_text_ = rstd::move(input);
    ratio_ = None();
    const auto parts = ratio_text_.as_str().split_once(":"_str);
    if (!parts)
        return;
    const auto width = rstd::from_str<u32>(parts->get<0>().trim());
    const auto height = rstd::from_str<u32>(parts->get<1>().trim());
    if (!width || !height)
        return;
    FilterAspectRatio ratio { *width, *height };
    if (ratio.valid())
        ratio_ = Some(rstd::move(ratio));
}

void FilterRule::set_aspect_ratio(FilterAspectRatio value) {
    ratio_text_ = rstd::format("{}:{}", value.width, value.height);
    ratio_ = value.valid() ? Some(rstd::move(value)) : None<FilterAspectRatio>();
}

auto FilterRule::clone() const -> FilterRule {
    FilterRule copy { key, group, field };
    copy.condition = condition;
    copy.text = text.clone();
    copy.number = number;
    copy.tags = tags.clone();
    copy.orientation = orientation;
    copy.ratio_text_ = ratio_text_.clone();
    copy.ratio_ = ratio_;
    return copy;
}

bool FilterRule::operator==(const FilterRule &rhs) const {
    if (group != rhs.group || field != rhs.field || condition != rhs.condition)
        return false;
    switch (kind(field)) {
    case Kind::String:
        return text.as_str() == rhs.text.as_str();
    case Kind::Number:
        return number == rhs.number;
    case Kind::Orientation:
        return orientation == rhs.orientation;
    case Kind::AspectRatio:
        if (ratio_ && rhs.ratio_)
            return *ratio_ == *rhs.ratio_;
        return aspect_ratio_text() == rhs.aspect_ratio_text();
    case Kind::Tags:
        if (tags.len() != rhs.tags.len())
            return false;
        for (usize i; i < tags.len(); ++i)
            if (tags[i].as_str() != rhs.tags[i].as_str())
                return false;
        return true;
    }
    return false;
}

FilterRules::FilterRules(const FilterRules &rhs) : next_key_(rhs.next_key_) {
    for (const auto &row : rhs.rows_)
        rows_.push(row.clone());
    for (const auto &link : rhs.links_)
        links_.push(Link(link));
}

auto FilterRules::operator=(const FilterRules &rhs) -> FilterRules & {
    if (this != &rhs)
        *this = FilterRules(rhs);
    return *this;
}

bool FilterRules::operator==(const FilterRules &rhs) const {
    if (rows_.len() != rhs.rows_.len() || links_.len() != rhs.links_.len())
        return false;
    for (usize i; i < rows_.len(); ++i)
        if (rows_[i] != rhs.rows_[i])
            return false;
    for (usize i; i < links_.len(); ++i)
        if (links_[i] != rhs.links_[i])
            return false;
    return true;
}

auto FilterRules::decode(const Vec<Box<pb::M_WallpaperFilterRule>> &filters,
                         const Vec<Box<pb::M_FilterLogic>> &logics) -> Result<FilterRules, String> {
    FilterRules decoded;
    for (const auto &wire : filters) {
        auto row = decode_rule(*wire, decoded.next_key_);
        if (!row)
            return Err(rstd::format("Unsupported filter rule {}", decoded.next_key_));
        decoded.rows_.push(rstd::move(row).unwrap());
        ++decoded.next_key_;
    }
    rstd::slice_::sort_by_key(decoded.rows_.deref_mut(), [](const FilterRule &row) {
        return row.group;
    });
    for (const auto &wire : logics) {
        const auto operation = read_code(wire->f_op, operations);
        if (!operation || !decoded.has_group(wire->f_group_a) ||
            !decoded.has_group(wire->f_group_b))
            return Err("Unsupported filter group logic"_Str);
        decoded.links_.push(Link { wire->f_group_a, wire->f_group_b, *operation });
    }
    return Ok(rstd::move(decoded));
}

auto FilterRules::encode() const -> Result<FilterWire, String> {
    if (!valid())
        return Err("Check the filter fields, conditions, and group links."_Str);
    FilterWire wire;
    for (const auto &row : rows_)
        wire.filters.push(encode_rule(row));
    for (const auto &link : links_) {
        auto value = Box<pb::M_FilterLogic>::make();
        value->f_op = write_code(link.operation, operations).unwrap();
        value->f_group_a = link.first;
        value->f_group_b = link.second;
        wire.logics.push(rstd::move(value));
    }
    return Ok(rstd::move(wire));
}

auto FilterRules::valid() const -> bool {
    for (const auto &row : rows_)
        if (!rule_valid(row))
            return false;
    for (const auto &link : links_)
        if (!write_code(link.operation, operations) || !has_group(link.first) ||
            !has_group(link.second))
            return false;
    return true;
}

auto FilterRules::find(u64 key) const -> const FilterRule * {
    for (const auto &row : rows_)
        if (row.key == key)
            return &row;
    return nullptr;
}

auto FilterRules::find(u64 key) -> FilterRule * {
    for (auto &row : rows_)
        if (row.key == key)
            return &row;
    return nullptr;
}

auto FilterRules::previous_group(i32 group) const -> Option<i32> {
    Option<i32> previous;
    for (const auto &row : rows_) {
        if (row.group == group)
            return previous;
        previous = Some(i32(row.group));
    }
    return None();
}

auto FilterRules::has_group(i32 group) const -> bool {
    for (const auto &row : rows_)
        if (row.group == group)
            return true;
    return false;
}

auto FilterRules::append_group() -> Option<i32> {
    if (next_key_ == u64::MAX)
        return None();
    auto previous = rows_.last().map([](ref<FilterRule> row) {
        return row->group;
    });
    if (previous && *previous == i32::MAX)
        return None();
    const auto group = previous ? *previous + i32(1) : i32();
    rows_.push(FilterRule { next_key_++, group });
    if (previous)
        links_.push(Link { *previous, group, FilterOperation::And });
    return Some(i32(group));
}

auto FilterRules::append_rule(i32 group) -> Option<u64> {
    if (!has_group(group) || next_key_ == u64::MAX)
        return None();
    usize at;
    while (at < rows_.len() && rows_[at].group <= group)
        ++at;
    const auto key = next_key_++;
    rows_.insert(at, FilterRule { key, group });
    return Some(u64(key));
}

void FilterRules::prune_links(i32 group) {
    if (has_group(group))
        return;
    for (auto i = links_.len(); i > usize();) {
        --i;
        if (links_[i].first == group || links_[i].second == group)
            (void)links_.remove(i);
    }
}

auto FilterRules::erase_group(i32 group) -> bool {
    auto removed = false;
    for (auto i = rows_.len(); i > usize();) {
        --i;
        if (rows_[i].group == group) {
            (void)rows_.remove(i);
            removed = true;
        }
    }
    if (removed)
        prune_links(group);
    return removed;
}

auto FilterRules::erase_rule(u64 key) -> bool {
    for (usize i; i < rows_.len(); ++i) {
        if (rows_[i].key != key)
            continue;
        const auto group = rows_[i].group;
        (void)rows_.remove(i);
        prune_links(group);
        return true;
    }
    return false;
}

auto FilterRules::move_rule(u64 key, i32 group) -> bool {
    if (!has_group(group))
        return false;
    for (usize i; i < rows_.len(); ++i) {
        if (rows_[i].key != key)
            continue;
        const auto previous = rows_[i].group;
        if (previous == group)
            return true;
        auto row = rows_.remove(i);
        row.group = group;
        usize at;
        while (at < rows_.len() && rows_[at].group <= group)
            ++at;
        rows_.insert(at, rstd::move(row));
        prune_links(previous);
        return true;
    }
    return false;
}

auto FilterRules::set_field(u64 key, FilterField field) -> bool {
    auto *row = find(key);
    if (!row || !write_code(field, fields))
        return false;
    if (row->field == field)
        return true;
    *row = FilterRule { row->key, row->group, field };
    if (field == FilterField::AspectRatio)
        row->set_aspect_ratio(FilterAspectRatio { u32(16), u32(9) });
    if (field != FilterField::Name)
        row->condition = kind(field) == Kind::Number || field == FilterField::AspectRatio
                             ? FilterCondition::Equal
                             : FilterCondition::Is;
    return true;
}

auto FilterRules::logic_before(i32 group) const -> FilterOperation {
    const auto previous = previous_group(group);
    if (!previous)
        return FilterOperation::And;
    auto result = FilterOperation::And;
    for (const auto &link : links_) {
        if ((link.first != *previous || link.second != group) &&
            (link.second != *previous || link.first != group))
            continue;
        if (link.operation == FilterOperation::And)
            return FilterOperation::And;
        result = FilterOperation::Or;
    }
    return result;
}

auto FilterRules::set_logic_before(i32 group, FilterOperation operation) -> bool {
    const auto previous = previous_group(group);
    if (!previous || !write_code(operation, operations))
        return false;
    if (logic_before(group) == operation)
        return true;
    for (auto i = links_.len(); i > usize();) {
        --i;
        auto &link = links_[i];
        if ((link.first == *previous && link.second == group) ||
            (link.second == *previous && link.first == group))
            (void)links_.remove(i);
    }
    links_.push(Link { *previous, group, operation });
    return true;
}

auto FilterRules::has_nonadjacent_logics() const -> bool {
    for (const auto &link : links_) {
        const auto before = previous_group(rstd::cmp::max(link.first, link.second));
        if (!before || *before != rstd::cmp::min(link.first, link.second))
            return true;
    }
    return false;
}
} // namespace waywallen::vui_ui
