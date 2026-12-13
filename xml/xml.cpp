module;
#include <expat.h>
#include <limits.h>

module waywallen.xml;

using namespace rstd::literals;

namespace waywallen::xml
{
auto Element::attribute(ref<str> key) const -> ref<str> {
    for (const auto& attr : attributes)
        if (attr.name == key) return attr.value.as_str();
    return ""_str;
}

auto Element::child(ref<str> key) const -> const Element* {
    for (const auto& element : children)
        if (element.name == key) return &element;
    return nullptr;
}

auto Document::text(const Element& element) const -> ref<str> {
    return content.as_str().get(element.begin, element.end).unwrap();
}

struct Reader {
    XML_Parser   parser = XML_ParserCreateNS(nullptr, '\x1f');
    Document     document;
    Vec<Element> stack;

    ~Reader() { XML_ParserFree(parser); }

    static auto string(const XML_Char* value) -> ref<str> {
        return rstd::ffi::CStr::from_ptr(value).to_str().unwrap();
    }

    static void XMLCALL start(void* data, const XML_Char* name, const XML_Char** attrs) {
        auto& reader = *static_cast<Reader*>(data);
        if (reader.stack.len() >= usize(256)) {
            XML_StopParser(reader.parser, XML_FALSE);
            return;
        }
        Element element;
        auto    local = string(name);
        if (auto parts = local.split_once("\x1f"_str)) local = parts->get<1>();
        element.name  = String::make(local);
        element.begin = reader.document.content.len();
        for (; *attrs; attrs += 2)
            element.attributes.push(
                { String::make(string(attrs[0])), String::make(string(attrs[1])) });
        reader.stack.push(rstd::move(element));
    }

    static void XMLCALL finish(void* data, const XML_Char*) {
        auto& reader = *static_cast<Reader*>(data);
        auto  node   = reader.stack.pop().unwrap();
        node.end     = reader.document.content.len();
        if (auto parent = reader.stack.last_mut())
            (*parent)->children.push(rstd::move(node));
        else
            reader.document.root = rstd::move(node);
    }

    static void XMLCALL text(void* data, const XML_Char* value, int length) {
        auto bytes = slice<u8>::from_raw_parts(reinterpret_cast<const byte*>(value), usize(length));
        static_cast<Reader*>(data)->document.content.push_str(
            rstd::str_::from_utf8(bytes).unwrap());
    }

    static void XMLCALL reject_entity(void* data, const XML_Char*, int, const XML_Char*, int,
                                      const XML_Char*, const XML_Char*, const XML_Char*,
                                      const XML_Char*) {
        XML_StopParser(static_cast<Reader*>(data)->parser, XML_FALSE);
    }
};

auto Document::parse(slice<u8> bytes) -> Option<Document> {
    if (bytes.is_empty() || bytes.len() > usize(INT_MAX)) return None();
    Reader reader;
    if (! reader.parser) return None();
    XML_SetUserData(reader.parser, &reader);
    XML_SetElementHandler(reader.parser, Reader::start, Reader::finish);
    XML_SetCharacterDataHandler(reader.parser, Reader::text);
    XML_SetEntityDeclHandler(reader.parser, Reader::reject_entity);
    const auto* data = reinterpret_cast<const char*>(bytes.as_raw_ptr());
    if (XML_Parse(reader.parser, data, static_cast<int>(bytes.len().to_primitive()), XML_TRUE) !=
        XML_STATUS_OK)
        return None();
    return Some(rstd::move(reader.document));
}
} // namespace waywallen::xml
