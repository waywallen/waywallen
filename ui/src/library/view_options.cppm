export module waywallen.vui_ui:library.view_options;
import rstd;
import licrypto;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::path::Path;
using rstd::path::PathBuf;

export namespace waywallen::vui_ui {
enum class LibraryLayout { Grid,
                           Masonry };
enum class LibraryGridSizing { Fill,
                               Fixed };
enum class LibraryGridRatio { Square,
                              Standard,
                              Wide,
                              Portrait };

struct LibraryViewOptions {
    LibraryLayout layout { LibraryLayout::Grid };
    LibraryGridSizing sizing { LibraryGridSizing::Fill };
    LibraryGridRatio ratio { LibraryGridRatio::Square };
    u32 item_size { 160 };
    u32 spacing { 12 };

    auto operator==(const LibraryViewOptions &) const -> bool = default;
};

auto library_grid_aspect(LibraryGridRatio ratio) -> double {
    switch (ratio) {
    case LibraryGridRatio::Square:
        return 1.0;
    case LibraryGridRatio::Standard:
        return 4.0 / 3.0;
    case LibraryGridRatio::Wide:
        return 16.0 / 9.0;
    case LibraryGridRatio::Portrait:
        return 9.0 / 16.0;
    }
    return 1.0;
}

auto normalize_library_view(LibraryViewOptions options) -> LibraryViewOptions {
    if (options.layout != LibraryLayout::Masonry)
        options.layout = LibraryLayout::Grid;
    if (options.sizing != LibraryGridSizing::Fixed)
        options.sizing = LibraryGridSizing::Fill;
    switch (options.ratio) {
    case LibraryGridRatio::Square:
    case LibraryGridRatio::Standard:
    case LibraryGridRatio::Wide:
    case LibraryGridRatio::Portrait:
        break;
    default:
        options.ratio = LibraryGridRatio::Square;
        break;
    }
    const auto size = rstd::cmp::min(options.item_size, u32(260));
    const auto stepped = ((size + u32(4)) / u32(8)) * u32(8);
    options.item_size = rstd::cmp::min(rstd::cmp::max(stepped, u32(112)), u32(260));
    options.spacing = rstd::cmp::min(options.spacing, u32(16));
    return options;
}
} // namespace waywallen::vui_ui

namespace waywallen::vui_ui {
namespace {
constexpr auto options_file = "library-view.conf"_str;
constexpr auto version_header = "version=1"_str;

auto options_dir() -> Result<PathBuf, String> {
    if (const auto dirs = rstd::dirs::BaseDirs::detect())
        if (const auto config = dirs->config_dir())
            return Ok(PathBuf::from(*config).join("waywallen-vui"_str));
    return Err("Could not locate UI configuration directory."_Str);
}

constexpr auto ratio_name(LibraryGridRatio ratio) -> ref<str> {
    switch (ratio) {
    case LibraryGridRatio::Standard:
        return "standard"_str;
    case LibraryGridRatio::Wide:
        return "wide"_str;
    case LibraryGridRatio::Portrait:
        return "portrait"_str;
    case LibraryGridRatio::Square:
        break;
    }
    return "square"_str;
}

auto decode_options(ref<str> contents) -> Result<LibraryViewOptions, String> {
    const auto header = contents.split_once("\n"_str);
    const auto first = header ? header->get<0>() : contents;
    if (first.trim() != version_header)
        return Err("Unknown library view configuration format. The file was not changed."_Str);

    LibraryViewOptions options;
    auto rest = header ? header->get<1>() : ""_str;
    while (!rest.is_empty()) {
        const auto separator = rest.split_once("\n"_str);
        const auto line = (separator ? separator->get<0>() : rest).trim();
        rest = separator ? separator->get<1>() : ""_str;
        if (line.is_empty())
            continue;
        const auto field = line.split_once("="_str);
        if (!field)
            return Err("Could not read library view options. The file was not changed."_Str);
        const auto key = field->get<0>().trim();
        const auto value = field->get<1>().trim();
        if (key == "layout"_str) {
            options.layout = value == "masonry"_str ? LibraryLayout::Masonry : LibraryLayout::Grid;
        } else if (key == "sizing"_str) {
            options.sizing = value == "fixed"_str ? LibraryGridSizing::Fixed : LibraryGridSizing::Fill;
        } else if (key == "ratio"_str) {
            if (value == "standard"_str)
                options.ratio = LibraryGridRatio::Standard;
            else if (value == "wide"_str)
                options.ratio = LibraryGridRatio::Wide;
            else if (value == "portrait"_str)
                options.ratio = LibraryGridRatio::Portrait;
            else
                options.ratio = LibraryGridRatio::Square;
        } else if (key == "item_size"_str) {
            const auto size = rstd::from_str<u32>(value);
            if (size)
                options.item_size = *size;
        } else if (key == "spacing"_str) {
            const auto spacing = rstd::from_str<u32>(value);
            if (spacing)
                options.spacing = *spacing;
        } else {
            return Err("Unknown library view option. The file was not changed."_Str);
        }
    }
    return Ok(normalize_library_view(options));
}

auto load_options(ref<Path> path) -> Result<LibraryViewOptions, String> {
    auto metadata = rstd::fs::symlink_metadata(path);
    if (!metadata) {
        const auto error = metadata.unwrap_err();
        if (error.kind() == rstd::io::ErrorKind { rstd::io::ErrorKind::NotFound })
            return Ok(LibraryViewOptions {});
        return Err(rstd::format("Could not read library view options: {}", error));
    }
    if (!metadata->file_type().is_file())
        return Err("Library view options must be a regular file."_Str);
    auto file = rstd::fs::File::open(path);
    if (!file)
        return Err(rstd::format("Could not open library view options: {}", file.unwrap_err()));
    Vec<u8> bytes;
    auto read = rstd::io::read_to_end_limited(*file, bytes, usize(4096));
    if (!read)
        return Err(rstd::format("Could not read library view options: {}", read.unwrap_err()));
    const auto contents = rstd::str_::from_utf8(bytes.as_slice());
    if (!contents)
        return Err("Library view options are not UTF-8. The file was not changed."_Str);
    return decode_options(*contents);
}

auto save_options(ref<Path> path, LibraryViewOptions options) -> Result<empty, String> {
    const auto normalized = normalize_library_view(options);
    auto existing = load_options(path);
    if (!existing)
        return Err(rstd::move(existing).unwrap_err());
    auto created = rstd::fs::create_dir_all(path.parent().unwrap());
    if (!created)
        return Err(
            rstd::format("Could not create UI configuration directory: {}", created.unwrap_err()));
    const auto contents =
        rstd::format("{}\nlayout={}\nsizing={}\nratio={}\nitem_size={}\nspacing={}\n",
                     version_header,
                     normalized.layout == LibraryLayout::Masonry ? "masonry"_str : "grid"_str,
                     normalized.sizing == LibraryGridSizing::Fixed ? "fixed"_str : "fill"_str,
                     ratio_name(normalized.ratio),
                     normalized.item_size,
                     normalized.spacing);
    auto written = rstd::fs::write_atomic(path, contents.as_str().as_bytes());
    if (!written)
        return Err(rstd::format("Could not save library view options: {}", written.unwrap_err()));
    return Ok(empty {});
}

auto discover_options_path(ref<str> source_id) -> Result<PathBuf, String> {
    auto root = options_dir();
    if (!root)
        return Err(rstd::move(root).unwrap_err());
    const auto dir = root->join("discover-view"_str);
    if (source_id.is_empty())
        return Ok(dir.join("default.conf"_str));
    auto digest = licrypto::sha256_hex(source_id);
    if (!digest)
        return Err("Could not encode the Discover source ID."_Str);
    auto file = rstd::format("source-{}.conf", digest->as_str());
    return Ok(dir.join(file.as_str()));
}
} // namespace

export auto read_library_view_options() -> Result<LibraryViewOptions, String> {
    auto dir = options_dir();
    if (!dir)
        return Err(rstd::move(dir).unwrap_err());
    return load_options(dir->join(options_file).as_path());
}

export auto save_library_view_options(LibraryViewOptions options) -> Result<empty, String> {
    auto dir = options_dir();
    if (!dir)
        return Err(rstd::move(dir).unwrap_err());
    return save_options(dir->join(options_file).as_path(), options);
}

export auto read_discover_view_options(ref<str> source_id = {})
    -> Result<LibraryViewOptions, String> {
    auto path = discover_options_path(source_id);
    if (!path)
        return Err(rstd::move(path).unwrap_err());
    return load_options(path->as_path());
}

export auto save_discover_view_options(ref<str> source_id, LibraryViewOptions options)
    -> Result<empty, String> {
    auto path = discover_options_path(source_id);
    if (!path)
        return Err(rstd::move(path).unwrap_err());
    return save_options(path->as_path(), options);
}
} // namespace waywallen::vui_ui
