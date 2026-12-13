export module waywallen.vui_ui:settings.image_cache_preferences;
import rstd;
import rstd.json;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::path::Path;
using rstd::path::PathBuf;
namespace json = rstd::json;

namespace waywallen::vui_ui {
export inline constexpr auto image_cache_step_mib = u32(64);
export inline constexpr auto image_cache_default_mib = u32(64);
export inline constexpr auto image_decode_cache_max_mib = u32(512);
export inline constexpr auto image_texture_cache_max_mib = u32(256);
export enum class ImageCacheBudget { Decode,
                                     Texture };

export struct ImageCachePreferences {
    u32 decode_mib { image_cache_default_mib };
    u32 texture_mib { image_cache_default_mib };

    auto operator==(const ImageCachePreferences &) const -> bool = default;
};

export constexpr auto image_cache_limit_mib(ImageCacheBudget budget) -> u32 {
    return budget == ImageCacheBudget::Decode ? image_decode_cache_max_mib : image_texture_cache_max_mib;
}

export auto normalize_image_cache_mib(f64 value, ImageCacheBudget budget) -> u32 {
    if (!value.is_finite())
        return image_cache_default_mib;
    const auto ceiling = rstd::as_cast<f64>(image_cache_limit_mib(budget));
    const auto step = rstd::as_cast<f64>(image_cache_step_mib);
    const auto bounded = value < f64 {} ? f64 {} : (value > ceiling ? ceiling : value);
    return rstd::as_cast<u32>((bounded / step).round() * step);
}

namespace {
constexpr auto settings_file = "image-cache.json"_str;
constexpr auto settings_version = u64(1);

auto settings_dir() -> Result<PathBuf, String> {
    if (const auto dirs = rstd::dirs::BaseDirs::detect()) {
        if (const auto config = dirs->config_dir())
            return Ok(PathBuf::from(*config).join("waywallen-vui"_str));
    }
    return Err("Could not locate UI configuration directory."_Str);
}

auto load_preferences(ref<Path> path) -> Result<ImageCachePreferences, String> {
    auto metadata = rstd::fs::symlink_metadata(path);
    if (!metadata) {
        const auto error = metadata.unwrap_err();
        if (error.kind() == rstd::io::ErrorKind { rstd::io::ErrorKind::NotFound })
            return Ok(ImageCachePreferences {});
        return Err(rstd::format("Could not read image cache preferences: {}", error));
    }
    if (!metadata->file_type().is_file())
        return Err("Image cache preferences must be a regular file."_Str);
    auto file = rstd::fs::File::open(path);
    if (!file)
        return Err(rstd::format("Could not open image cache preferences: {}", file.unwrap_err()));
    Vec<u8> bytes;
    auto read = rstd::io::read_to_end_limited(*file, bytes, usize(4096));
    if (!read)
        return Err(rstd::format("Could not read image cache preferences: {}", read.unwrap_err()));
    const auto source = rstd::str_::from_utf8(bytes.as_slice());
    if (!source)
        return Err("Image cache preferences are not UTF-8. The file was not changed."_Str);
    const auto fields = json::from_str(*source);
    if (!fields || !fields->is_object() || (*fields)["version"_str].as_u64() != Some(settings_version))
        return Err("Unknown image cache preferences format. The file was not changed."_Str);

    const auto fallback = rstd::as_cast<f64>(image_cache_default_mib);
    return Ok(ImageCachePreferences {
        normalize_image_cache_mib((*fields)["decode_mib"_str].as_f64().unwrap_or(fallback), ImageCacheBudget::Decode),
        normalize_image_cache_mib((*fields)["texture_mib"_str].as_f64().unwrap_or(fallback), ImageCacheBudget::Texture),
    });
}
} // namespace

export auto read_image_cache_preferences() -> Result<ImageCachePreferences, String> {
    auto dir = settings_dir();
    if (!dir)
        return Err(rstd::move(dir).unwrap_err());
    return load_preferences(dir->join(settings_file).as_path());
}

export auto save_image_cache_preference(ImageCacheBudget budget, u32 value) -> Result<ImageCachePreferences, String> {
    if (value > image_cache_limit_mib(budget) || value % image_cache_step_mib != u32 {})
        return Err("Invalid image cache preferences."_Str);

    auto dir = settings_dir();
    if (!dir)
        return Err(rstd::move(dir).unwrap_err());
    const auto path = dir->join(settings_file);
    auto previous = load_preferences(path.as_path());
    if (!previous)
        return Err(rstd::move(previous).unwrap_err());
    auto prefs = previous.unwrap();
    auto &selected = budget == ImageCacheBudget::Decode ? prefs.decode_mib : prefs.texture_mib;
    if (selected == value)
        return Ok(prefs);
    selected = value;
    auto created = rstd::fs::create_dir_all(dir->as_path());
    if (!created)
        return Err(rstd::format("Could not create UI configuration directory: {}", created.unwrap_err()));

    const auto output = rstd::format("{{\"version\":{},\"decode_mib\":{},\"texture_mib\":{}}}\n",
                                     settings_version,
                                     prefs.decode_mib,
                                     prefs.texture_mib);
    auto written = rstd::fs::write_atomic(path.as_path(), output.as_str().as_bytes());
    if (!written)
        return Err(rstd::format("Could not save image cache preferences: {}", written.unwrap_err()));
    return Ok(prefs);
}
} // namespace waywallen::vui_ui
