export module waywallen.vui_ui:settings.image_cache_preferences;
import :images.thumbnail_types;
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
export inline constexpr auto gif_fps_step = u32(10);
export inline constexpr auto gif_fps_maximum = u32(60);
export enum class ImageCacheBudget { Decode,
                                     Texture };

export struct ImageCachePreferences {
    u32 decode_mib { image_cache_default_mib };
    u32 texture_mib { image_cache_default_mib };
    PreviewQuality preview_quality { PreviewQuality::Balanced };
    u32 gif_fps { gif_fps_maximum };

    auto operator==(const ImageCachePreferences &) const -> bool = default;
};

export struct ImageCacheEdit {
    Option<u32> decode_mib, texture_mib;
    Option<PreviewQuality> preview_quality;
    Option<u32> gif_fps;

    auto apply(ImageCachePreferences prefs) const -> ImageCachePreferences {
        if (decode_mib)
            prefs.decode_mib = *decode_mib;
        if (texture_mib)
            prefs.texture_mib = *texture_mib;
        if (preview_quality)
            prefs.preview_quality = *preview_quality;
        if (gif_fps)
            prefs.gif_fps = *gif_fps;
        return prefs;
    }

    static auto reset() -> ImageCacheEdit {
        const ImageCachePreferences defaults;
        return { Some(u32(defaults.decode_mib)), Some(u32(defaults.texture_mib)), Some(PreviewQuality(defaults.preview_quality)), Some(u32(defaults.gif_fps)) };
    }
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

export auto normalize_gif_fps(f64 value) -> u32 {
    if (!value.is_finite())
        return gif_fps_maximum;
    const auto step = rstd::as_cast<f64>(gif_fps_step);
    const auto ceiling = rstd::as_cast<f64>(gif_fps_maximum);
    const auto bounded = value < step ? step : (value > ceiling ? ceiling : value);
    return rstd::as_cast<u32>((bounded / step).round() * step);
}

namespace {
constexpr auto settings_file = "image-cache.json"_str;
constexpr auto settings_version = u64(1);

auto quality_name(PreviewQuality quality) -> ref<str> {
    if (quality == PreviewQuality::Economy)
        return "economy"_str;
    if (quality == PreviewQuality::Full)
        return "full"_str;
    return "balanced"_str;
}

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
    const auto quality = (*fields)["preview_quality"_str].as_str().unwrap_or(""_str);
    return Ok(ImageCachePreferences {
        normalize_image_cache_mib((*fields)["decode_mib"_str].as_f64().unwrap_or(fallback), ImageCacheBudget::Decode),
        normalize_image_cache_mib((*fields)["texture_mib"_str].as_f64().unwrap_or(fallback), ImageCacheBudget::Texture),
        quality == quality_name(PreviewQuality::Economy) ? PreviewQuality::Economy
        : quality == quality_name(PreviewQuality::Full)  ? PreviewQuality::Full
                                                         : PreviewQuality::Balanced,
        normalize_gif_fps((*fields)["gif_fps"_str].as_f64().unwrap_or(rstd::as_cast<f64>(gif_fps_maximum))),
    });
}
} // namespace

export auto read_image_cache_preferences() -> Result<ImageCachePreferences, String> {
    auto dir = settings_dir();
    if (!dir)
        return Err(rstd::move(dir).unwrap_err());
    return load_preferences(dir->join(settings_file).as_path());
}

export auto save_image_cache_preference(const ImageCacheEdit &edit) -> Result<ImageCachePreferences, String> {
    auto dir = settings_dir();
    if (!dir)
        return Err(rstd::move(dir).unwrap_err());
    const auto path = dir->join(settings_file);
    auto previous = load_preferences(path.as_path());
    if (!previous)
        return Err(rstd::move(previous).unwrap_err());
    const auto prefs = edit.apply(*previous);
    if (prefs.decode_mib > image_decode_cache_max_mib || prefs.decode_mib % image_cache_step_mib != u32 {} ||
        prefs.texture_mib > image_texture_cache_max_mib || prefs.texture_mib % image_cache_step_mib != u32 {} ||
        prefs.gif_fps < gif_fps_step || prefs.gif_fps > gif_fps_maximum || prefs.gif_fps % gif_fps_step != u32 {})
        return Err("Invalid image cache preferences."_Str);
    if (prefs == *previous)
        return Ok(prefs);
    auto created = rstd::fs::create_dir_all(dir->as_path());
    if (!created)
        return Err(rstd::format("Could not create UI configuration directory: {}", created.unwrap_err()));

    const auto output = rstd::format("{{\"version\":{},\"decode_mib\":{},\"texture_mib\":{},\"preview_quality\":\"{}\",\"gif_fps\":{}}}\n",
                                     settings_version,
                                     prefs.decode_mib,
                                     prefs.texture_mib,
                                     quality_name(prefs.preview_quality),
                                     prefs.gif_fps);
    auto written = rstd::fs::write_atomic(path.as_path(), output.as_str().as_bytes());
    if (!written)
        return Err(rstd::format("Could not save image cache preferences: {}", written.unwrap_err()));
    return Ok(prefs);
}
} // namespace waywallen::vui_ui
