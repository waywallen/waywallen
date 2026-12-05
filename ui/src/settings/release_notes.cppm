module;
#include <libxml/parser.h>
#include <libxml/tree.h>

export module waywallen.vui_ui:settings.release_notes;
import rstd;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::ffi::CStr;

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
auto release_tag(const xmlNode& node, const char* name) -> bool {
    return node.type == XML_ELEMENT_NODE &&
           xmlStrEqual(node.name, reinterpret_cast<const xmlChar*>(name));
}

auto release_text(xmlChar* raw) -> String {
    String result;
    if (raw) {
        const auto text = CStr::from_ptr(reinterpret_cast<const char*>(raw)).to_str().unwrap_or(""_str);
        bool space = false;
        for (auto character : text.chars()) {
            if (character.is_whitespace()) {
                space = !result.is_empty();
                continue;
            }
            if (space) result.push_ascii(u8(' '));
            result.push(character);
            space = false;
        }
        xmlFree(raw);
    }
    return result;
}

auto release_attribute(const xmlNode& node, const char* key) -> String {
    return release_text(xmlGetProp(&node, reinterpret_cast<const xmlChar*>(key)));
}

void release_section(Vec<ReleaseNoteSection>& sections, String title, Vec<String> items) {
    if (items.is_empty()) return;
    if (title.is_empty()) {
        auto previous = sections.last_mut();
        if (previous && (*previous)->title.is_empty()) {
            for (auto& item : items) (*previous)->items.push(rstd::move(item));
            return;
        }
    }
    sections.push({rstd::move(title), rstd::move(items)});
}

void release_description(const xmlNode& parent, Vec<ReleaseNoteSection>& sections) {
    String paragraph;
    const auto flush = [&] {
        if (paragraph.is_empty()) return;
        Vec<String> items;
        items.push(rstd::exchange(paragraph, String{}));
        release_section(sections, {}, rstd::move(items));
    };
    for (auto* node = parent.children; node; node = node->next) {
        if (release_tag(*node, "p")) {
            flush();
            paragraph = release_text(xmlNodeGetContent(node));
        } else if (release_tag(*node, "ul") || release_tag(*node, "ol")) {
            Vec<String> items;
            for (auto* li = node->children; li; li = li->next) {
                if (!release_tag(*li, "li")) continue;
                auto text = release_text(xmlNodeGetContent(li));
                if (!text.is_empty()) items.push(rstd::move(text));
            }
            release_section(sections, rstd::exchange(paragraph, String{}), rstd::move(items));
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
        slice<u8>::from_raw_parts(reinterpret_cast<const byte*>(source), usize(sizeof source)));
    if (!fragment) return {};
    input.push_str(fragment.unwrap());
    input.push_str("</releases>"_str);

    struct Document {
        xmlDoc* doc;
        ~Document() { if (doc) xmlFreeDoc(doc); }
    } document{xmlReadMemory(reinterpret_cast<const char*>(input.as_str().as_bytes().as_raw_ptr()),
                            static_cast<int>(input.len().to_primitive()), "waywallen-ui.releases.xml", nullptr,
                            XML_PARSE_NONET | XML_PARSE_NOERROR | XML_PARSE_NOWARNING)};
    const auto* root = document.doc ? xmlDocGetRootElement(document.doc) : nullptr;
    Vec<ReleaseNote> releases;
    for (auto* item = root ? root->children : nullptr; item; item = item->next) {
        if (!release_tag(*item, "release")) continue;
        ReleaseNote release{release_attribute(*item, "version"), release_attribute(*item, "date"), {}};
        for (auto* part = item->children; part; part = part->next)
            if (release_tag(*part, "description")) release_description(*part, release.sections);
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
