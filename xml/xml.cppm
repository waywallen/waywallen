export module waywallen.xml;
import rstd;

using namespace rstd::prelude;

export namespace waywallen::xml
{
struct Element {
    String       name;
    Vec<Element> children;

    auto attribute(ref<str> key) const -> ref<str>;
    auto child(ref<str> key) const -> const Element*;

private:
    friend struct Reader;
    friend struct Document;
    struct Attribute {
        String name, value;
    };
    Vec<Attribute> attributes;
    usize          begin, end;
};

struct Document {
    Element root;

    static auto parse(slice<u8> bytes) -> Option<Document>;
    auto        text(const Element& element) const -> ref<str>;

private:
    friend struct Reader;
    String content;
};
} // namespace waywallen::xml
