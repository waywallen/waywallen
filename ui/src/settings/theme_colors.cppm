export module waywallen.vui_ui:settings.theme_colors;
import rstd;
import vui.material3;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::path::Path;
using rstd::path::PathBuf;

namespace mat = vui::material3;

export namespace waywallen::vui_ui {
using ThemeColorRole = vui::Color mat::ColorScheme::*;
enum class ThemeColorMode { Any,
                            Light,
                            Dark };

struct ThemeColorOverride {
    ThemeColorRole role {};
    ThemeColorMode mode { ThemeColorMode::Any };
    mat::Argb argb {};
};

// Role colors set by the user (or by an embedding host) on top of the generated scheme.
struct ThemeColorOverrides {
    Vec<ThemeColorOverride> entries;

    ThemeColorOverrides() = default;
    ThemeColorOverrides(const ThemeColorOverrides &other) {
        for (const auto &entry : other.entries)
            entries.push(ThemeColorOverride(entry));
    }
    ThemeColorOverrides(ThemeColorOverrides &&) noexcept = default;
    auto operator=(ThemeColorOverrides &&) noexcept -> ThemeColorOverrides & = default;
    auto operator=(const ThemeColorOverrides &other) -> ThemeColorOverrides & {
        if (this != &other)
            *this = ThemeColorOverrides(other);
        return *this;
    }

    void apply(mat::ColorScheme &scheme, bool dark) const {
        for (const auto &entry : entries) {
            if (entry.mode == ThemeColorMode::Dark && !dark)
                continue;
            if (entry.mode == ThemeColorMode::Light && dark)
                continue;
            scheme.*entry.role = mat::color_from_argb(entry.argb);
        }
    }
};
} // namespace waywallen::vui_ui

namespace waywallen::vui_ui {
namespace {
constexpr auto colors_file = "colors.conf"_str;
constexpr auto colors_header = "version=1"_str;
constexpr auto colors_label = "UI theme colors"_str;

struct RoleName {
    ref<str> name;
    ThemeColorRole role;
};

using S = mat::ColorScheme;
constexpr RoleName role_names[] = {
    { "primary"_str, &S::primary },
    { "on_primary"_str, &S::on_primary },
    { "primary_container"_str, &S::primary_container },
    { "on_primary_container"_str, &S::on_primary_container },
    { "inverse_primary"_str, &S::inverse_primary },
    { "secondary"_str, &S::secondary },
    { "on_secondary"_str, &S::on_secondary },
    { "secondary_container"_str, &S::secondary_container },
    { "on_secondary_container"_str, &S::on_secondary_container },
    { "tertiary"_str, &S::tertiary },
    { "on_tertiary"_str, &S::on_tertiary },
    { "tertiary_container"_str, &S::tertiary_container },
    { "on_tertiary_container"_str, &S::on_tertiary_container },
    { "background"_str, &S::background },
    { "on_background"_str, &S::on_background },
    { "surface"_str, &S::surface },
    { "on_surface"_str, &S::on_surface },
    { "surface_variant"_str, &S::surface_variant },
    { "on_surface_variant"_str, &S::on_surface_variant },
    { "surface_tint"_str, &S::surface_tint },
    { "inverse_surface"_str, &S::inverse_surface },
    { "inverse_on_surface"_str, &S::inverse_on_surface },
    { "error"_str, &S::error },
    { "on_error"_str, &S::on_error },
    { "error_container"_str, &S::error_container },
    { "on_error_container"_str, &S::on_error_container },
    { "outline"_str, &S::outline },
    { "outline_variant"_str, &S::outline_variant },
    { "scrim"_str, &S::scrim },
    { "surface_bright"_str, &S::surface_bright },
    { "surface_dim"_str, &S::surface_dim },
    { "surface_container"_str, &S::surface_container },
    { "surface_container_high"_str, &S::surface_container_high },
    { "surface_container_highest"_str, &S::surface_container_highest },
    { "surface_container_low"_str, &S::surface_container_low },
    { "surface_container_lowest"_str, &S::surface_container_lowest },
    { "primary_fixed"_str, &S::primary_fixed },
    { "primary_fixed_dim"_str, &S::primary_fixed_dim },
    { "on_primary_fixed"_str, &S::on_primary_fixed },
    { "on_primary_fixed_variant"_str, &S::on_primary_fixed_variant },
    { "secondary_fixed"_str, &S::secondary_fixed },
    { "secondary_fixed_dim"_str, &S::secondary_fixed_dim },
    { "on_secondary_fixed"_str, &S::on_secondary_fixed },
    { "on_secondary_fixed_variant"_str, &S::on_secondary_fixed_variant },
    { "tertiary_fixed"_str, &S::tertiary_fixed },
    { "tertiary_fixed_dim"_str, &S::tertiary_fixed_dim },
    { "on_tertiary_fixed"_str, &S::on_tertiary_fixed },
    { "on_tertiary_fixed_variant"_str, &S::on_tertiary_fixed_variant },
    { "shadow"_str, &S::shadow },
};

auto find_role(ref<str> name) -> Option<ThemeColorRole> {
    for (const auto &entry : role_names)
        if (entry.name == name)
            return Some(ThemeColorRole(entry.role));
    return None();
}

auto hex_digit(u8 byte) -> Option<u32> {
    if (byte >= u8('0') && byte <= u8('9'))
        return Some((byte - u8('0')).into<u32>());
    if (byte >= u8('a') && byte <= u8('f'))
        return Some((byte - u8('a') + u8(10)).into<u32>());
    if (byte >= u8('A') && byte <= u8('F'))
        return Some((byte - u8('A') + u8(10)).into<u32>());
    return None();
}

// Accepts #RRGGBB and #AARRGGBB.
auto parse_color(ref<str> value) -> Option<mat::Argb> {
    const auto digits = value.strip_prefix("#"_str);
    if (!digits || (digits->len() != usize(6) && digits->len() != usize(8)))
        return None();
    auto argb = u32(0);
    for (auto byte : digits->as_bytes()) {
        const auto digit = hex_digit(byte);
        if (!digit)
            return None();
        argb = (argb << 4_u64) | *digit;
    }
    if (digits->len() == usize(6))
        argb = argb | u32(0xff000000);
    return Some(mat::Argb(argb));
}

auto decode_colors(ref<str> content) -> ThemeColorOverrides {
    ThemeColorOverrides colors;
    const auto header = content.split_once("\n"_str);
    const auto first = header ? header->get<0>() : content;
    if (first.trim() != colors_header) {
        rstd::io::eprintln("{}: unknown format, ignoring the file", colors_label);
        return colors;
    }
    auto rest = header ? header->get<1>() : ""_str;
    while (!rest.is_empty()) {
        const auto separator = rest.split_once("\n"_str);
        const auto line = (separator ? separator->get<0>() : rest).trim();
        rest = separator ? separator->get<1>() : ""_str;
        if (line.is_empty() || line.starts_with("#"_str))
            continue;
        const auto field = line.split_once("="_str);
        if (!field) {
            rstd::io::eprintln("{}: skipping malformed line: {}", colors_label, line);
            continue;
        }
        auto key = field->get<0>().trim();
        const auto value = field->get<1>().trim();
        auto mode = ThemeColorMode::Any;
        if (const auto name = key.strip_prefix("dark."_str)) {
            mode = ThemeColorMode::Dark;
            key = *name;
        } else if (const auto name = key.strip_prefix("light."_str)) {
            mode = ThemeColorMode::Light;
            key = *name;
        }
        const auto role = find_role(key);
        if (!role) {
            rstd::io::eprintln("{}: skipping unknown color role: {}", colors_label, key);
            continue;
        }
        const auto argb = parse_color(value);
        if (!argb) {
            rstd::io::eprintln("{}: skipping {}: expected #RRGGBB or #AARRGGBB, got {}", colors_label, key, value);
            continue;
        }
        colors.entries.push(ThemeColorOverride { *role, mode, *argb });
    }
    return colors;
}

auto load_colors(ref<Path> path) -> ThemeColorOverrides {
    auto file = rstd::fs::File::open(path);
    if (!file) {
        const auto error = file.unwrap_err();
        if (error.kind() != rstd::io::ErrorKind { rstd::io::ErrorKind::NotFound })
            rstd::io::eprintln("Could not open {}: {}", colors_label, error);
        return {};
    }
    Vec<u8> bytes;
    auto read = rstd::io::read_to_end_limited(*file, bytes, usize(16384));
    if (!read) {
        rstd::io::eprintln("Could not read {}: {}", colors_label, read.unwrap_err());
        return {};
    }
    const auto input = rstd::str_::from_utf8(bytes.as_slice());
    if (!input) {
        rstd::io::eprintln("{} are not UTF-8, ignoring the file", colors_label);
        return {};
    }
    return decode_colors(*input);
}
} // namespace

// Reads $XDG_CONFIG_HOME/waywallen-vui/colors.conf. A missing file means no overrides.
// The file is edited by hand and never written by the UI:
//
//   version=1
//   surface=#1b2838
//   on_surface=#ffffff
//   dark.primary=#66c0f4
//
// Keys are Material 3 color roles in snake_case; a "dark." or "light." prefix limits a color
// to that theme. Values are #RRGGBB or #AARRGGBB. Unknown roles and bad values are skipped
// with a warning.
export auto read_theme_colors() -> ThemeColorOverrides {
    const auto dirs = rstd::dirs::BaseDirs::detect();
    if (!dirs)
        return {};
    const auto config = dirs->config_dir();
    if (!config)
        return {};
    const auto path = PathBuf::from(*config).join("waywallen-vui"_str).join(colors_file);
    return load_colors(path.as_path());
}
} // namespace waywallen::vui_ui
