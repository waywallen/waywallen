export module waywallen.vui_ui:window.start_page;
import rstd;

using namespace rstd::prelude;
using namespace rstd::literals;

export namespace waywallen::vui_ui {
// A page the window can be asked to show from outside: `--page` or the
// ShowPage D-Bus method. The first four are the navigation destinations,
// the rest are the dialogs opened from the title bar.
enum class StartPage { Wallpapers,
                       Discover,
                       Displays,
                       Status,
                       Plugins,
                       Settings,
                       About };

constexpr auto start_page_list = "wallpapers, discover, displays, status, plugins, settings, about"_str;

constexpr auto start_page_name(StartPage page) -> ref<str> {
    switch (page) {
    case StartPage::Wallpapers:
        return "wallpapers"_str;
    case StartPage::Discover:
        return "discover"_str;
    case StartPage::Displays:
        return "displays"_str;
    case StartPage::Status:
        return "status"_str;
    case StartPage::Plugins:
        return "plugins"_str;
    case StartPage::Settings:
        return "settings"_str;
    case StartPage::About:
        return "about"_str;
    }
    return "wallpapers"_str;
}

auto parse_start_page(ref<str> name) -> Option<StartPage> {
    constexpr StartPage pages[] { StartPage::Wallpapers, StartPage::Discover, StartPage::Displays, StartPage::Status, StartPage::Plugins, StartPage::Settings, StartPage::About };
    for (StartPage page : pages)
        if (start_page_name(page) == name)
            return Some(page);
    return None();
}

// One request per change of `serial`, so asking for the page already shown
// still closes what covers it.
struct PageRequest {
    u64 serial {};
    StartPage page { StartPage::Wallpapers };

    friend auto operator==(const PageRequest &, const PageRequest &) -> bool = default;
};
} // namespace waywallen::vui_ui
