export module waywallen.vui_ui:settings.preferences;
import rstd;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::path::Path;
using rstd::path::PathBuf;

export namespace waywallen::vui_ui {
enum class ThemePreference { System,
                             Light,
                             Dark };
enum class AccentPreference { System,
                              Custom };
inline constexpr auto default_accent_rgb = u32(0x6750A4);
inline constexpr bool default_quit_with_daemon = true;
inline constexpr bool default_single_ui_instance = false;
inline constexpr bool default_update_check = true;
inline constexpr bool default_diagnostics_panel = false;

struct AppearancePreferences {
    ThemePreference theme { ThemePreference::System };
    AccentPreference accent { AccentPreference::System };
    u32 accent_rgb { default_accent_rgb };
    String language;
    bool sidebar_auto_expand { true };

    AppearancePreferences() = default;
    AppearancePreferences(const AppearancePreferences &other)
        : theme(other.theme),
          accent(other.accent),
          accent_rgb(other.accent_rgb),
          language(other.language.clone()),
          sidebar_auto_expand(other.sidebar_auto_expand) {}
    AppearancePreferences(AppearancePreferences &&) noexcept = default;
    auto operator=(AppearancePreferences &&) noexcept -> AppearancePreferences & = default;

    auto operator=(const AppearancePreferences &other) -> AppearancePreferences & {
        if (this != &other)
            *this = AppearancePreferences(other);
        return *this;
    }

    friend auto operator==(const AppearancePreferences &a, const AppearancePreferences &b)
        -> bool {
        return a.theme == b.theme && a.accent == b.accent && a.accent_rgb == b.accent_rgb &&
               a.language.as_str() == b.language.as_str() && a.sidebar_auto_expand == b.sidebar_auto_expand;
    }
};
} // namespace waywallen::vui_ui

namespace waywallen::vui_ui {
namespace {
constexpr auto preferences_file = "appearance.conf"_str;
constexpr auto lifecycle_file = "lifecycle.conf"_str;
constexpr auto instance_file = "instance.conf"_str;
constexpr auto updates_file = "updates.conf"_str;
constexpr auto release_file = "last-release.json"_str;
constexpr auto updates_key = "check_for_updates"_str;
constexpr auto updates_label = "UI update preferences"_str;
constexpr auto debug_file = "debug.conf"_str;
constexpr auto quit_key = "quit_with_daemon"_str;
constexpr auto single_ui_key = "single_ui_instance"_str;
constexpr auto diagnostics_key = "diagnostics_panel"_str;
constexpr auto version_header = "version=1"_str;
constexpr auto max_packed_rgb = u32(0xffffff);
constexpr auto system = "system"_str;
constexpr auto light = "light"_str;
constexpr auto dark = "dark"_str;
constexpr auto custom = "custom"_str;

auto preferences_dir() -> Result<PathBuf, String> {
    const auto dirs = rstd::dirs::BaseDirs::detect();
    if (dirs) {
        if (const auto config = dirs->config_dir())
            return Ok(PathBuf::from(*config).join("waywallen-vui"_str));
    }
    return Err("Could not locate UI configuration directory."_Str);
}

auto valid_language(ref<str> value) -> bool {
    if (value.len() > usize(63))
        return false;
    for (auto byte : value.as_bytes()) {
        if ((byte >= u8('a') && byte <= u8('z')) ||
            (byte >= u8('A') && byte <= u8('Z')) ||
            (byte >= u8('0') && byte <= u8('9')) || byte == u8('-') || byte == u8('_'))
            continue;
        return false;
    }
    return true;
}

auto decode_preferences(ref<str> content) -> Result<AppearancePreferences, String> {
    const auto header = content.split_once("\n"_str);
    const auto first = header ? header->get<0>() : content;
    if (first.trim() != version_header)
        return Err("Unknown UI appearance preferences format. The file was not changed."_Str);

    auto prefs = AppearancePreferences {};
    auto rest = header ? header->get<1>() : ""_str;
    while (!rest.is_empty()) {
        const auto separator = rest.split_once("\n"_str);
        const auto line = (separator ? separator->get<0>() : rest).trim();
        rest = separator ? separator->get<1>() : ""_str;
        if (line.is_empty())
            continue;

        const auto field = line.split_once("="_str);
        if (!field)
            return Err("Could not read UI appearance preferences. The file was not changed."_Str);
        const auto key = field->get<0>().trim();
        const auto value = field->get<1>().trim();
        if (key == "theme"_str) {
            prefs.theme = value == dark    ? ThemePreference::Dark
                          : value == light ? ThemePreference::Light
                                           : ThemePreference::System;
        } else if (key == "accent"_str) {
            prefs.accent = value == custom ? AccentPreference::Custom : AccentPreference::System;
        } else if (key == "accent_rgb"_str) {
            const auto rgb = rstd::from_str<u32>(value);
            if (rgb && *rgb <= max_packed_rgb)
                prefs.accent_rgb = *rgb;
        } else if (key == "language"_str) {
            if (valid_language(value))
                prefs.language = String::make(value);
        } else if (key == "sidebar_auto_expand"_str) {
            prefs.sidebar_auto_expand = value != "false"_str;
        } else {
            return Err("Unknown UI appearance preference. The file was not changed."_Str);
        }
    }
    return Ok(rstd::move(prefs));
}

auto load_preferences_text(ref<Path> path, ref<str> label) -> Result<Option<String>, String> {
    auto metadata = rstd::fs::symlink_metadata(path);
    if (!metadata) {
        const auto error = metadata.unwrap_err();
        if (error.kind() == rstd::io::ErrorKind { rstd::io::ErrorKind::NotFound })
            return Ok(None<String>());
        return Err(rstd::format("Could not read {}: {}", label, error));
    }
    if (!metadata->file_type().is_file())
        return Err(rstd::format("{} must be a regular file.", label));

    auto file = rstd::fs::File::open(path);
    if (!file)
        return Err(rstd::format("Could not open {}: {}", label, file.unwrap_err()));
    Vec<u8> bytes;
    auto read = rstd::io::read_to_end_limited(*file, bytes, usize(4096));
    if (!read)
        return Err(rstd::format("Could not read {}: {}", label, read.unwrap_err()));
    const auto input = rstd::str_::from_utf8(bytes.as_slice());
    if (!input)
        return Err(rstd::format("{} are not UTF-8. The file was not changed.", label));
    return Ok(Some(String::make(*input)));
}

auto load_preferences(ref<Path> path) -> Result<AppearancePreferences, String> {
    auto input = load_preferences_text(path, "UI appearance preferences"_str);
    if (!input)
        return Err(rstd::move(input).unwrap_err());
    if (!*input)
        return Ok(AppearancePreferences {});
    return decode_preferences((*input)->as_str());
}

auto load_local_toggle(ref<Path> path, ref<str> key, ref<str> label, bool fallback) -> Result<bool, String> {
    auto input = load_preferences_text(path, label);
    if (!input)
        return Err(rstd::move(input).unwrap_err());
    if (!*input)
        return Ok(fallback);

    const auto header = (*input)->as_str().split_once("\n"_str);
    if (header && header->get<0>().trim() == version_header) {
        const auto field = header->get<1>().trim().split_once("="_str);
        if (field && field->get<0>() == key) {
            if (field->get<1>() == "true"_str)
                return Ok(true);
            if (field->get<1>() == "false"_str)
                return Ok(false);
        }
    }
    return Err(rstd::format("Unknown {} format. The file was not changed.", label));
}

auto write_preferences_text(ref<Path> dir, ref<Path> path, ref<str> text, ref<str> label)
    -> Result<empty, String> {
    auto created = rstd::fs::create_dir_all(dir);
    if (!created)
        return Err(rstd::format("Could not create UI configuration directory: {}", created.unwrap_err()));
    auto written = rstd::fs::write_atomic(path, text.as_bytes());
    if (!written)
        return Err(rstd::format("Could not save {}: {}", label, written.unwrap_err()));
    return Ok(empty {});
}

auto read_local_toggle(ref<str> file, ref<str> key, ref<str> label, bool fallback) -> Result<bool, String> {
    auto dir = preferences_dir();
    if (!dir)
        return Err(rstd::move(dir).unwrap_err());
    return load_local_toggle(dir->join(file).as_path(), key, label, fallback);
}

auto save_local_toggle(ref<str> file, ref<str> key, ref<str> label, bool fallback, bool enabled)
    -> Result<empty, String> {
    auto dir = preferences_dir();
    if (!dir)
        return Err(rstd::move(dir).unwrap_err());
    const auto path = dir->join(file);
    auto previous = load_local_toggle(path.as_path(), key, label, fallback);
    if (!previous)
        return Err(rstd::move(previous).unwrap_err());
    const auto output = rstd::format("{}\n{}={}\n", version_header, key, enabled ? "true"_str : "false"_str);
    return write_preferences_text(dir->as_path(), path.as_path(), output.as_str(), label);
}

auto encode_preferences(const AppearancePreferences &prefs) -> Result<String, String> {
    auto theme = system;
    switch (prefs.theme) {
    case ThemePreference::System:
        break;
    case ThemePreference::Light:
        theme = light;
        break;
    case ThemePreference::Dark:
        theme = dark;
        break;
    default:
        return Err("Invalid UI theme preference."_Str);
    }
    auto accent = system;
    switch (prefs.accent) {
    case AccentPreference::System:
        break;
    case AccentPreference::Custom:
        accent = custom;
        break;
    default:
        return Err("Invalid UI accent preference."_Str);
    }
    if (prefs.accent_rgb > max_packed_rgb)
        return Err("Invalid UI accent color."_Str);
    if (!valid_language(prefs.language.as_str()))
        return Err("Invalid UI language."_Str);
    return Ok(rstd::format("{}\ntheme={}\naccent={}\naccent_rgb={}\nlanguage={}\nsidebar_auto_expand={}\n",
                           version_header,
                           theme,
                           accent,
                           prefs.accent_rgb,
                           prefs.language.as_str(),
                           prefs.sidebar_auto_expand ? "true"_str : "false"_str));
}
} // namespace

export auto read_appearance_preferences() -> Result<AppearancePreferences, String> {
    auto dir = preferences_dir();
    if (!dir)
        return Err(rstd::move(dir).unwrap_err());
    const auto path = dir->join(preferences_file);
    return load_preferences(path.as_path());
}

export auto save_appearance_preferences(const AppearancePreferences &prefs) -> Result<empty, String> {
    auto output = encode_preferences(prefs);
    if (!output)
        return Err(rstd::move(output).unwrap_err());
    auto dir = preferences_dir();
    if (!dir)
        return Err(rstd::move(dir).unwrap_err());
    const auto path = dir->join(preferences_file);
    auto previous = load_preferences(path.as_path());
    if (!previous)
        return Err(rstd::move(previous).unwrap_err());
    return write_preferences_text(dir->as_path(), path.as_path(), output->as_str(), "UI appearance preferences"_str);
}

export auto read_quit_with_daemon() -> Result<bool, String> {
    return read_local_toggle(lifecycle_file, quit_key, "UI lifecycle preferences"_str, default_quit_with_daemon);
}

export auto save_quit_with_daemon(bool enabled) -> Result<empty, String> {
    return save_local_toggle(lifecycle_file, quit_key, "UI lifecycle preferences"_str, default_quit_with_daemon, enabled);
}

export auto read_single_ui_instance() -> Result<bool, String> {
    return read_local_toggle(instance_file, single_ui_key, "UI instance preferences"_str, default_single_ui_instance);
}

export auto save_single_ui_instance(bool enabled) -> Result<empty, String> {
    return save_local_toggle(instance_file, single_ui_key, "UI instance preferences"_str, default_single_ui_instance, enabled);
}

export auto read_update_check() -> Result<bool, String> {
    return read_local_toggle(updates_file, updates_key, updates_label, default_update_check);
}

export auto save_update_check(bool enabled) -> Result<empty, String> {
    return save_local_toggle(updates_file, updates_key, updates_label, default_update_check, enabled);
}

export auto read_last_release() -> Result<Option<String>, String> {
    auto dir = preferences_dir();
    if (!dir)
        return Err(rstd::move(dir).unwrap_err());
    return load_preferences_text(dir->join(release_file).as_path(), "Last release"_str);
}

export auto save_last_release(ref<str> text) -> Result<empty, String> {
    auto dir = preferences_dir();
    if (!dir)
        return Err(rstd::move(dir).unwrap_err());
    const auto path = dir->join(release_file);
    return write_preferences_text(dir->as_path(), path.as_path(), text, "last release"_str);
}

export auto read_diagnostics_panel() -> Result<bool, String> {
    return read_local_toggle(debug_file, diagnostics_key, "UI debug preferences"_str, default_diagnostics_panel);
}

export auto save_diagnostics_panel(bool enabled) -> Result<empty, String> {
    return save_local_toggle(debug_file, diagnostics_key, "UI debug preferences"_str, default_diagnostics_panel, enabled);
}
} // namespace waywallen::vui_ui
