export module waywallen.vui_ui:library.description_markup;
import rstd;

using namespace rstd::prelude;
using namespace rstd::literals;

export namespace waywallen::vui_ui {
struct DescriptionRange {
    u32 start {}, end {};
    auto operator==(const DescriptionRange &) const -> bool = default;
};

struct DescriptionStyle {
    DescriptionRange range;
    bool bold {}, italic {}, underline {}, strikethrough {}, spoiler {};
    u8 heading {};
};

struct DescriptionLink {
    DescriptionRange range;
    String uri;
};

struct DescriptionImage {
    DescriptionRange range;
    String source;
};

struct DescriptionMarkup {
    String text;
    Vec<DescriptionStyle> styles;
    Vec<DescriptionLink> links;
    Vec<DescriptionImage> images;
};
} // namespace waywallen::vui_ui

namespace waywallen::vui_ui {
namespace {
enum class Tag : unsigned char {
    Noparse,
    Bold,
    Italic,
    Underline,
    Strike,
    StrikeLong,
    Code,
    Spoiler,
    Quote,
    H1,
    H2,
    H3,
    List,
    Item,
    Rule,
    Anchor,
    NamedAnchor,
    Image,
};

struct TagName {
    ref<str> name;
    Tag tag;
};

constexpr TagName names[] {
    { "noparse"_str, Tag::Noparse },
    { "b"_str, Tag::Bold },
    { "i"_str, Tag::Italic },
    { "u"_str, Tag::Underline },
    { "s"_str, Tag::Strike },
    { "strike"_str, Tag::StrikeLong },
    { "code"_str, Tag::Code },
    { "spoiler"_str, Tag::Spoiler },
    { "quote"_str, Tag::Quote },
    { "h1"_str, Tag::H1 },
    { "h2"_str, Tag::H2 },
    { "h3"_str, Tag::H3 },
    { "list"_str, Tag::List },
    { "*"_str, Tag::Item },
    { "hr"_str, Tag::Rule },
    { "url"_str, Tag::Anchor },
    { "img"_str, Tag::Image },
};

struct Token {
    Tag tag;
    u32 start, end;
    bool close {}, matched {}, opaque {};
    usize paired {};
};

constexpr auto index(u32 offset) -> usize { return usize(offset.to_primitive()); }
constexpr auto offset(usize length) -> u32 { return u32(length.to_primitive()); }

auto bytes(ref<str> text, u32 begin, u32 end) -> ref<str> {
    return text->get(index(begin), index(end)).unwrap();
}

constexpr auto lower_ascii(u8 byte) -> u8 {
    return byte >= u8('A') && byte <= u8('Z') ? byte + u8('a' - 'A') : byte;
}

auto equal_tag(ref<str> actual, ref<str> name) -> bool {
    if (actual->len() != name->len())
        return false;
    for (usize i {}; i < name->len(); ++i)
        if (lower_ascii(actual[i]) != name[i])
            return false;
    return true;
}

constexpr auto ascii_space(char32_t code) -> bool {
    return code == ' ' || (code >= '\t' && code <= '\r');
}

auto tokenize(ref<str> text, u32 limit) -> Vec<Token> {
    Vec<Token> tokens;
    u32 next_end {};
    for (u32 i {}; i < limit; ++i) {
        if (text[index(i)] != u8('['))
            continue;
        auto begin = i + u32(1);
        if (begin == limit)
            break;
        const bool close = text[index(begin)] == u8('/');
        if (close)
            ++begin;
        auto after_name = begin;
        while (after_name < limit && after_name - begin <= u32(7)) {
            auto c = lower_ascii(text[index(after_name)]);
            if (!((c >= u8('a') && c <= u8('z')) || (c >= u8('0') && c <= u8('9')) || c == u8('*')))
                break;
            ++after_name;
        }
        if (after_name == begin || after_name == limit)
            continue;
        auto separator = text[index(after_name)];
        if (separator != u8(']') && separator != u8('='))
            continue;
        for (auto entry : names) {
            if (!equal_tag(bytes(text, begin, after_name), entry.name))
                continue;
            if (close && (entry.tag == Tag::Item || entry.tag == Tag::Rule))
                break;
            if (separator == u8(']')) {
                tokens.push({ entry.tag, i, after_name + u32(1), close });
                i = after_name;
                break;
            }
            if (close || (entry.tag != Tag::Quote && entry.tag != Tag::Anchor))
                break;
            if (next_end <= after_name) {
                next_end = after_name + u32(1);
                while (next_end < limit && text[index(next_end)] != u8(']'))
                    ++next_end;
            }
            if (next_end == limit)
                break;
            if (entry.tag == Tag::Anchor) {
                auto value = bytes(text, after_name + u32(1), next_end);
                if (!value->is_empty() && (value[usize()] == u8('"') || value[usize()] == u8('\''))) {
                    if (value->len() < usize(3) || value[usize()] != value[value->len() - usize(1)])
                        break;
                    value = value->get(usize(1), value->len() - usize(1)).unwrap();
                }
                if (value->is_empty() || value->contains("\""_str) || value->contains("'"_str))
                    break;
                entry.tag = Tag::NamedAnchor;
            }
            tokens.push({ entry.tag, i, next_end + u32(1), false });
            i = next_end;
            break;
        }
    }
    return tokens;
}

void match_tokens(Vec<Token> &tokens, Tag open, Tag close) {
    Option<usize> pending;
    for (usize i {}; i < tokens.len(); ++i) {
        auto &token = tokens[i];
        if (token.matched || token.opaque)
            continue;
        if (!token.close && token.tag == open && !pending) {
            pending = Some(i);
        } else if (token.close && token.tag == close && pending) {
            auto &opener = tokens[*pending];
            opener.matched = token.matched = true;
            opener.paired = i;
            token.paired = *pending;
            if (open == Tag::Noparse)
                for (auto inner = *pending + usize(1); inner < i; ++inner)
                    tokens[inner].opaque = true;
            pending = None();
        }
    }
}

constexpr auto is_inline_style(Tag tag) -> bool {
    return tag == Tag::Bold || tag == Tag::Italic || tag == Tag::Underline || tag == Tag::Strike ||
           tag == Tag::StrikeLong || tag == Tag::Spoiler;
}

void match_tokens(Vec<Token> &tokens) {
    // The old pass order matters for malformed crossings and [url=...] nested in [url].
    for (auto tag : { Tag::Noparse, Tag::Bold, Tag::Italic, Tag::Underline, Tag::Strike, Tag::StrikeLong, Tag::Code, Tag::Spoiler, Tag::Quote, Tag::H1, Tag::H2, Tag::H3 })
        match_tokens(tokens, tag, tag);
    match_tokens(tokens, Tag::NamedAnchor, Tag::Anchor);
    match_tokens(tokens, Tag::Anchor, Tag::Anchor);
    match_tokens(tokens, Tag::Image, Tag::Image);
    for (auto &token : tokens) {
        if (token.opaque || token.matched)
            continue;
        if (token.tag == Tag::List || token.tag == Tag::Item || token.tag == Tag::Rule)
            token.matched = true;
        // Steam opens a style on every [b] and leaves unclosed ones open to the
        // end of the text (Workshop authors often write [b]x[b]); show them the
        // same way instead of as raw tags.
        else if (!token.close && is_inline_style(token.tag))
            token.matched = true;
    }
}

auto escape_attribute(ref<str> text, bool breaks) -> String {
    String escaped;
    bool cr {};
    for (auto ch : text->chars()) {
        const auto c = ch.to_primitive();
        if (cr && (!breaks || c != '\n'))
            escaped.push_ascii('\r');
        cr = c == '\r';
        if (cr)
            continue;
        switch (c) {
        case '\0':
            return escaped;
        case '"':
        case '\'':
            return escaped;
        case '&':
            escaped.push_str("&amp;"_str);
            break;
        case '<':
            escaped.push_str("&lt;"_str);
            break;
        case '>':
            escaped.push_str("&gt;"_str);
            break;
        case '\n':
            if (breaks)
                escaped.push_str("<br>"_str);
            else
                escaped.push_ascii('\n');
            break;
        default:
            escaped.push(c);
            break;
        }
    }
    if (cr)
        escaped.push_ascii('\r');
    return escaped;
}

struct Appearance {
    bool bold {}, italic {}, underline {}, strikethrough {}, spoiler {};
    u8 heading {};
    Option<usize> anchor;

    auto equivalent(const DescriptionStyle &style) const -> bool {
        return bold == style.bold && italic == style.italic && underline == style.underline &&
               strikethrough == style.strikethrough && spoiler == style.spoiler && heading == style.heading;
    }
};

class Parser {
    static constexpr usize text_limit_ { 64 * 1024 * 1024 };
    ref<str> source_;
    u32 limit_;
    DescriptionMarkup result_;
    Vec<Appearance> appearances_;
    Vec<String> anchors_;
    Option<usize> last_anchor_;
    usize list_depth_ {}, anchor_depth_ {};
    bool pending_space_ {}, has_space_ { true }, new_line_ { true }, full_ {};

    auto appearance() const -> Appearance {
        return appearances_.is_empty() ? Appearance {} : appearances_[appearances_.len() - usize(1)];
    }

    void append(ref<str> chunk) {
        if (chunk->is_empty())
            return;
        if (full_ || chunk->len() > text_limit_ - result_.text.len()) {
            full_ = true;
            return;
        }
        const auto start = offset(result_.text.len());
        result_.text.push_str(chunk);
        const auto end = offset(result_.text.len());
        const auto a = appearance();
        if (a.bold || a.italic || a.underline || a.strikethrough || a.spoiler || a.heading != u8()) {
            auto *previous = result_.styles.is_empty() ? nullptr : &result_.styles[result_.styles.len() - usize(1)];
            if (previous && previous->range.end == start && a.equivalent(*previous))
                previous->range.end = end;
            else
                result_.styles.push({ { start, end }, a.bold, a.italic, a.underline, a.strikethrough, a.spoiler, a.heading });
        }
        if (a.anchor) {
            if (a.anchor == last_anchor_ && !result_.links.is_empty() &&
                result_.links[result_.links.len() - usize(1)].range.end == start) {
                result_.links[result_.links.len() - usize(1)].range.end = end;
            } else
                result_.links.push({ { start, end }, anchors_[*a.anchor].clone() });
        }
        last_anchor_ = a.anchor;
    }

    void flush_space() {
        if (!pending_space_)
            return;
        append(" "_str);
        pending_space_ = false;
        has_space_ = true;
    }

    auto anchor(String uri) -> bool {
        if (uri.is_empty())
            return false;
        auto next = appearance();
        next.anchor = Some(anchors_.len());
        next.underline = true;
        anchors_.push(rstd::move(uri));
        appearances_.push(rstd::move(next));
        return true;
    }

    void normalized(ref<str> text, bool breaks, bool auto_links) {
        auto each = text->char_indices();
        usize emitted {};
        while (!full_) {
            auto cp = each.next();
            if (!cp)
                break;
            const auto [begin, character] = *cp;
            const auto c = character.to_primitive();
            if (begin < emitted)
                continue;
            const auto end = begin + character.len_utf8();
            if (breaks && c == '\r' && end < text->len() && text[end] == u8('\n'))
                continue;
            if (breaks && c == '\n') {
                flush_space();
                append("\n"_str);
                has_space_ = true;
                continue;
            }
            if (character.is_whitespace()) {
                pending_space_ = !has_space_;
                new_line_ = false;
                continue;
            }
            if (auto_links && c == 'h') {
                const auto suffix = text->get(begin, text->len()).unwrap();
                const auto prefix = suffix->starts_with("https://"_str) ? usize(8) : suffix->starts_with("http://"_str) ? usize(7)
                                                                                                                        : usize();
                if (prefix != usize()) {
                    auto uri_end = begin + prefix;
                    while (uri_end < text->len()) {
                        const auto c = text[uri_end].to_primitive();
                        if (ascii_space(c) || c == '[' || c == ']')
                            break;
                        ++uri_end;
                    }
                    if (uri_end > begin + prefix) {
                        const auto url = text->get(begin, uri_end).unwrap();
                        flush_space();
                        if (anchor(escape_attribute(url, breaks))) {
                            normalized(url, breaks, false);
                            flush_space();
                            (void)appearances_.pop();
                            new_line_ = false;
                        } else
                            normalized(url, breaks, false);
                        emitted = uri_end;
                        continue;
                    }
                }
            }
            flush_space();
            append(text->get(begin, end).unwrap());
            has_space_ = false;
            new_line_ = false;
        }
    }

    auto payload(const Vec<Token> &tokens, const Token &token) const -> ref<str> {
        return bytes(source_, token.end, tokens[token.paired].start);
    }

    auto named_target(const Token &token) const -> ref<str> {
        auto inner = bytes(source_, token.start, token.end - u32(1));
        auto value = inner->get(inner->find("="_str).unwrap() + usize(1), inner->len()).unwrap();
        if (value[usize()] == u8('"') || value[usize()] == u8('\''))
            return value->get(usize(1), value->len() - usize(1)).unwrap();
        return value;
    }

    void close_token(Tag tag) {
        new_line_ = false;
        switch (tag) {
        case Tag::List:
            if (list_depth_ != usize() && --list_depth_ == usize())
                append("\n"_str);
            return;
        case Tag::Anchor:
            if (anchor_depth_ != usize())
                --anchor_depth_;
            break;
        case Tag::Quote:
            append("”"_str);
            break;
        case Tag::H1:
        case Tag::H2:
        case Tag::H3:
            append("\n"_str);
            new_line_ = has_space_ = true;
            break;
        case Tag::Rule:
        case Tag::Code:
        case Tag::Image:
        case Tag::Noparse:
        case Tag::Item:
        case Tag::NamedAnchor:
            return;
        default:
            break;
        }
        (void)appearances_.pop();
    }

    void open_token(const Vec<Token> &tokens, const Token &token, usize &i, u32 &consumed) {
        auto next = appearance();
        switch (token.tag) {
        case Tag::Bold:
            next.bold = true;
            break;
        case Tag::Italic:
            next.italic = true;
            break;
        case Tag::Underline:
            next.underline = true;
            break;
        case Tag::Strike:
        case Tag::StrikeLong:
            next.strikethrough = true;
            break;
        case Tag::Spoiler:
            next.spoiler = true;
            break;
        case Tag::Quote:
            next.italic = true;
            appearances_.push(rstd::move(next));
            append("“"_str);
            new_line_ = has_space_ = false;
            return;
        case Tag::H1:
        case Tag::H2:
        case Tag::H3:
            next.bold = true;
            next.heading = token.tag == Tag::H1 ? u8(2) : token.tag == Tag::H2 ? u8(3)
                                                                               : u8(4);
            appearances_.push(rstd::move(next));
            if (!new_line_)
                append("\n"_str);
            has_space_ = true;
            return;
        case Tag::List:
            ++list_depth_;
            return;
        case Tag::Item:
            if (!new_line_)
                append("\n"_str);
            if (list_depth_ != usize()) {
                for (usize depth {}; depth < list_depth_ && !full_; ++depth)
                    append("\u00a0\u00a0\u00a0\u00a0\u00a0\u00a0"_str);
                append("•\u00a0\u00a0"_str);
            }
            while (consumed < limit_ && ascii_space(source_[index(consumed)].to_primitive()))
                ++consumed;
            return;
        case Tag::Anchor:
        case Tag::NamedAnchor: {
            ++anchor_depth_;
            const auto target = token.tag == Tag::Anchor ? payload(tokens, token) : named_target(token);
            (void)anchor(escape_attribute(target, true));
            return;
        }
        case Tag::Image: {
            auto target = escape_attribute(payload(tokens, token), true);
            if (!target.is_empty()) {
                const auto start = offset(result_.text.len());
                append("\ufffc"_str);
                if (!full_)
                    result_.images.push({ { start, offset(result_.text.len()) }, rstd::move(target) });
                has_space_ = false;
            }
            i = token.paired;
            consumed = tokens[i].end;
            return;
        }
        case Tag::Noparse:
            normalized(payload(tokens, token), false, false);
            i = token.paired;
            consumed = tokens[i].end;
            return;
        case Tag::Rule:
        case Tag::Code:
            return;
        }
        appearances_.push(rstd::move(next));
    }

  public:
    Parser(ref<str> source, u32 limit) : source_(source), limit_(limit) {}

    auto parse() -> DescriptionMarkup {
        auto tokens = tokenize(source_, limit_);
        match_tokens(tokens);
        u32 consumed {};
        for (usize i {}; i < tokens.len() && !full_; ++i) {
            const auto &token = tokens[i];
            if (!token.matched || token.opaque)
                continue;
            normalized(bytes(source_, consumed, token.start), true, anchor_depth_ == usize());
            if (token.tag != Tag::Noparse)
                flush_space();
            consumed = token.end;
            if (token.close)
                close_token(token.tag);
            else
                open_token(tokens, token, i, consumed);
        }
        normalized(bytes(source_, consumed, limit_), true, anchor_depth_ == usize());
        return rstd::move(result_);
    }
};
} // namespace

export auto parse_description_markup(ref<str> source) -> DescriptionMarkup {
    const auto limit = source->find("\0"_str).unwrap_or(source->len());
    if (limit > index(u32::MAX))
        return {};
    return Parser(source, offset(limit)).parse();
}
} // namespace waywallen::vui_ui
