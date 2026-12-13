export module waywallen.vui_ui:settings.release_notes;
import rstd;
import waywallen.xml;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace waywallen::vui_ui {
export struct ReleaseNoteSection {
    String title;
    Vec<String> items;
};

export struct ReleaseNote {
    String version, date;
    Vec<ReleaseNoteSection> sections;
};

namespace {
auto release_text(ref<str> text) -> String {
    String result;
    bool space = false;
    for (auto character : text.chars()) {
        if (character.is_whitespace()) {
            space = !result.is_empty();
            continue;
        }
        if (space)
            result.push_ascii(u8(' '));
        result.push(character);
        space = false;
    }
    return result;
}

void release_section(Vec<ReleaseNoteSection> &sections, String title, Vec<String> items) {
    if (items.is_empty())
        return;
    if (title.is_empty()) {
        auto previous = sections.last_mut();
        if (previous && (*previous)->title.is_empty()) {
            for (auto &item : items)
                (*previous)->items.push(rstd::move(item));
            return;
        }
    }
    sections.push({ rstd::move(title), rstd::move(items) });
}

void release_description(const xml::Document &document, const xml::Element &parent,
                         Vec<ReleaseNoteSection> &sections) {
    String paragraph;
    const auto flush = [&] {
        if (paragraph.is_empty())
            return;
        Vec<String> items;
        items.push(rstd::exchange(paragraph, String {}));
        release_section(sections, {}, rstd::move(items));
    };
    for (const auto &node : parent.children) {
        if (node.name == "p"_str) {
            flush();
            paragraph = release_text(document.text(node));
        } else if (node.name == "ul"_str || node.name == "ol"_str) {
            Vec<String> items;
            for (const auto &li : node.children) {
                if (li.name != "li"_str)
                    continue;
                auto text = release_text(document.text(li));
                if (!text.is_empty())
                    items.push(rstd::move(text));
            }
            release_section(sections, rstd::exchange(paragraph, String {}), rstd::move(items));
        }
    }
    flush();
}

auto load_release_notes() -> Vec<ReleaseNote> {
    static constexpr unsigned char source[] = {
#embed "../../assets/waywallen-ui.releases.xml"
    };
    String input = "<releases>"_Str;
    auto fragment = rstd::str_::from_utf8(
        slice<u8>::from_raw_parts(reinterpret_cast<const byte *>(source), usize(sizeof source)));
    if (!fragment)
        return {};
    input.push_str(fragment.unwrap());
    input.push_str("</releases>"_str);

    auto document = xml::Document::parse(input.as_str().as_bytes());
    if (!document)
        return {};
    Vec<ReleaseNote> releases;
    for (const auto &item : document->root.children) {
        if (item.name != "release"_str)
            continue;
        ReleaseNote release { release_text(item.attribute("version"_str)),
                              release_text(item.attribute("date"_str)),
                              {} };
        for (const auto &part : item.children)
            if (part.name == "description"_str)
                release_description(*document, part, release.sections);
        releases.push(rstd::move(release));
    }
    return releases;
}
} // namespace

export auto about_release_notes() -> slice<ReleaseNote> {
    static const auto releases = load_release_notes();
    return releases.as_slice();
}
} // namespace waywallen::vui_ui
