export module waywallen.vui_ui:library.detail_properties_condition;
import rstd;
import rstd.json;

using namespace rstd::prelude;
using namespace rstd::literals;
namespace json = rstd::json;

namespace waywallen::vui_ui {
namespace {
enum class Op { Literal,
                Read,
                Not,
                AssignResult,
                And,
                Or,
                Equal,
                Unequal,
                StrictEqual,
                StrictUnequal,
                Less,
                Greater,
                AtMost,
                AtLeast };

struct Instruction {
    Op op;
    json::Value literal;
    String key;
};

using Program = Vec<Instruction>;

class ConditionParser {
    ref<str> source_;
    usize pos_;
    Program program_;

    auto rest() const -> ref<str> { return source_->get(pos_, source_->len()).unwrap(); }

    void skip() {
        for (auto c : rest()->chars()) {
            if (!c.is_whitespace())
                break;
            pos_ += c.len_utf8();
        }
    }

    auto take(ref<str> token) -> bool {
        skip();
        if (!rest()->starts_with(token))
            return false;
        pos_ += token->len();
        return true;
    }

    auto identifier() -> ref<str> {
        skip();
        const auto begin = pos_;
        for (auto c : rest()->chars()) {
            const auto value = c.to_primitive();
            if (!c.is_letter() && value != '_' && value != '$' && (pos_ == begin || !c.is_numeric()))
                break;
            pos_ += c.len_utf8();
        }
        return source_->get(begin, pos_).unwrap();
    }

    auto quoted(char32_t quote) -> Option<json::Value> {
        pos_ += usize(1);
        String escaped = "\""_Str;
        bool slash = false;
        for (auto c : rest()->chars()) {
            const auto value = c.to_primitive();
            pos_ += c.len_utf8();
            if (slash) {
                if (value != '\'')
                    escaped.push_ascii(u8('\\'));
                escaped.push(c);
                slash = false;
            } else if (value == quote) {
                escaped.push_ascii(u8('"'));
                auto result = json::from_str(escaped.as_str());
                return result ? Some(rstd::move(result).unwrap()) : None<json::Value>();
            } else if (value == '\\') {
                slash = true;
            } else {
                if (value == '"')
                    escaped.push_ascii(u8('\\'));
                escaped.push(c);
            }
        }
        return None();
    }

    auto literal() -> Option<json::Value> {
        skip();
        const auto begin = pos_;
        const auto next = rest()->as_bytes().first();
        if (next && *next == u8('\''))
            return quoted(U'\'');
        if (next && *next == u8('"'))
            return quoted(U'"');
        const auto keyword = identifier();
        if (keyword == "true"_str)
            return Some(json::Value::Bool(true));
        if (keyword == "false"_str)
            return Some(json::Value::Bool(false));
        if (keyword == "null"_str)
            return Some(json::Value::Null());
        pos_ = begin;
        for (auto b : rest()->as_bytes()) {
            if (!rstd::ascii::is_digit(b) && b != u8('+') && b != u8('-') && b != u8('.') &&
                b != u8('E') && b != u8('e'))
                break;
            ++pos_;
        }
        if (pos_ != begin) {
            auto number = rstd::from_str<f64>(source_->get(begin, pos_).unwrap());
            if (number && number->is_finite()) {
                auto represented = json::Number::from_f64(*number);
                if (represented)
                    return Some(json::Value::Number(*represented));
            }
        }
        pos_ = begin;
        return None();
    }

    struct Binary {
        ref<str> spelling;
        Op op;
        int priority;
    };

    auto append(Instruction item) -> bool {
        if (program_.len() >= usize(512))
            return false;
        program_.push(rstd::move(item));
        return true;
    }

    auto parse_primary(unsigned depth) -> bool {
        if (depth > 512)
            return false;
        if (take("!"_str))
            return parse_primary(depth + 1) && append({ .op = Op::Not });
        if (take("("_str))
            return expression(1, depth + 1) && take(")"_str);
        const auto begin = pos_;
        const auto id = identifier();
        if (!id->is_empty() && take("."_str) && identifier() == "value"_str)
            return append({ .op = Op::Read, .key = String::make(id) });
        pos_ = begin;
        if (auto value = literal())
            return append({ .op = Op::Literal, .literal = rstd::move(value).unwrap() });
        return false;
    }

    auto expression(int minimum, unsigned depth) -> bool {
        static constexpr Binary operators[] {
            { "||"_str, Op::Or, 1 },
            { "&&"_str, Op::And, 2 },
            { "==="_str, Op::StrictEqual, 3 },
            { "!=="_str, Op::StrictUnequal, 3 },
            { "=="_str, Op::Equal, 3 },
            { "!="_str, Op::Unequal, 3 },
            { "<="_str, Op::AtMost, 4 },
            { ">="_str, Op::AtLeast, 4 },
            { "<"_str, Op::Less, 4 },
            { ">"_str, Op::Greater, 4 },
        };
        if (!parse_primary(depth))
            return false;
        for (;;) {
            skip();
            const Binary *found = nullptr;
            for (const auto &candidate : operators)
                if (rest()->starts_with(candidate.spelling)) {
                    found = &candidate;
                    break;
                }
            if (!found || found->priority < minimum)
                return true;
            pos_ += found->spelling->len();
            if (!expression(found->priority + 1, depth + 1) || !append({ .op = found->op }))
                return false;
        }
    }

  public:
    explicit ConditionParser(ref<str> source) : source_(source) {}

    auto parse() -> Program {
        usize units;
        for (auto c : source_->chars()) {
            units += usize(c.to_primitive() > 0xffff ? 2 : 1);
            if (units > usize(4096))
                return {};
        }
        if (!expression(1, 0))
            return {};
        // Match the old read-only interpretation of malformed assignment conditions.
        if (program_.len() == usize(1) && program_[usize()].op == Op::Read && take("="_str)) {
            auto value = literal();
            if (!value)
                return {};
            if (!append({ .op = Op::Literal, .literal = rstd::move(value).unwrap() }) ||
                !append({ .op = Op::AssignResult }))
                return {};
        }
        skip();
        return rest()->is_empty() ? rstd::move(program_) : Program {};
    }
};

using Term = Option<json::Value>;

auto truth(const json::Value &value) -> bool {
    if (auto flag = value.as_bool())
        return *flag;
    if (auto number = value.as_f64())
        return *number != f64(0);
    if (auto text = value.as_str())
        return !(*text)->is_empty();
    return !value.is_null();
}

auto numeric(const json::Value &value) -> Option<f64> {
    if (auto number = value.as_f64())
        return number;
    if (auto flag = value.as_bool())
        return Some(f64(*flag ? 1 : 0));
    if (value.is_null())
        return Some(f64(0));
    if (auto text = value.as_str()) {
        const auto trimmed = (*text)->trim();
        if (trimmed->is_empty())
            return Some(f64(0));
        auto number = rstd::from_str<f64>(trimmed);
        if (number && number->is_finite())
            return Some(f64(*number));
    }
    return None();
}

auto compare_strings(ref<str> lhs, ref<str> rhs) -> int {
    // A supplementary code point sorts as its leading surrogate in QString.
    auto left = lhs->chars();
    auto right = rhs->chars();
    const auto rank = [](char32_t c) {
        return c > 0xffff ? c + 0xd800 - 0x10000 : (c >= 0xd800 ? c + 0x100000 : c);
    };
    for (;;) {
        const auto a = left.next();
        const auto b = right.next();
        if (!a || !b)
            return a ? 1 : (b ? -1 : 0);
        const auto x = rank(a->to_primitive());
        const auto y = rank(b->to_primitive());
        if (x != y)
            return x < y ? -1 : 1;
    }
}

auto same(const json::Value &left, const json::Value &right, bool strict) -> bool {
    if (left.is_null() || right.is_null())
        return left.is_null() && right.is_null();
    if (left.is_string() && right.is_string())
        return *left.as_str() == *right.as_str();
    if (left.is_boolean() && right.is_boolean())
        return *left.as_bool() == *right.as_bool();
    if ((left.is_array() && right.is_array()) || (left.is_object() && right.is_object()))
        return left == right;
    if (!strict || (left.is_number() && right.is_number())) {
        const auto a = numeric(left), b = numeric(right);
        return a && b && *a == *b;
    }
    return false;
}

auto binary(Op op, const Term &a, const Term &b) -> Term {
    const auto value = [](bool result) -> Term {
        return Some(json::Value::Bool(result));
    };
    if (op == Op::And && ((a && !truth(*a)) || (b && !truth(*b))))
        return value(false);
    if (op == Op::Or && ((a && truth(*a)) || (b && truth(*b))))
        return value(true);
    if (!a || !b)
        return None();
    if (op == Op::AssignResult)
        return Some(b->clone());
    if (op == Op::And || op == Op::Or)
        return value(op == Op::And);
    if (op == Op::Equal || op == Op::Unequal || op == Op::StrictEqual || op == Op::StrictUnequal) {
        const auto equal = same(*a, *b, op == Op::StrictEqual || op == Op::StrictUnequal);
        return value(equal == (op == Op::Equal || op == Op::StrictEqual));
    }
    int order {};
    if (a->is_string() && b->is_string()) {
        order = compare_strings(*a->as_str(), *b->as_str());
    } else {
        const auto left = numeric(*a), right = numeric(*b);
        if (!left || !right)
            return value(false);
        order = *left < *right ? -1 : (*left > *right ? 1 : 0);
    }
    if (op == Op::Less)
        return value(order < 0);
    if (op == Op::AtMost)
        return value(order <= 0);
    if (op == Op::Greater)
        return value(order > 0);
    return value(order >= 0);
}
} // namespace

export class WallpaperPropertyCondition {
    Program program_;

  public:
    WallpaperPropertyCondition() = default;
    explicit WallpaperPropertyCondition(ref<str> condition) : program_(ConditionParser(condition).parse()) {}

    auto visible(const json::Map &values) const -> bool {
        if (program_.is_empty())
            return true;
        Vec<Term> stack;
        for (const auto &instruction : program_) {
            if (instruction.op == Op::Literal) {
                stack.push(Some(instruction.literal.clone()));
            } else if (instruction.op == Op::Read) {
                const auto found = values.get(instruction.key.as_str());
                stack.push(found ? Some((*found)->clone()) : None<json::Value>());
            } else if (instruction.op == Op::Not) {
                auto term = stack.pop().unwrap();
                stack.push(term ? Some(json::Value::Bool(!truth(*term))) : None<json::Value>());
            } else {
                const auto right = stack.pop().unwrap();
                const auto left = stack.pop().unwrap();
                stack.push(binary(instruction.op, left, right));
            }
        }
        const auto result = stack.pop().unwrap();
        return !result || truth(*result);
    }
};
} // namespace waywallen::vui_ui
