local plugin = "share/waywallen/plugins/org.waywallen.wallpaper-engine"
local files = {
    "plugin.toml",
    "main.lua",
    "probe.lua",
    "wallpaper_engine/api.lua",
    "wallpaper_engine/auth.lua",
    "wallpaper_engine/discover.lua",
    "wallpaper_engine/language.lua",
    "wallpaper_engine/map.lua",
    "wallpaper_engine/profile.lua",
    "wallpaper_engine/project.lua",
    "wallpaper_engine/session.lua",
    "wallpaper_engine/source.lua",
    "wallpaper_engine/subscription.lua",
    "wallpaper_engine/wallpaper.lua",
    "wallpaper_engine/workshop.lua",
    "i18n/ru.po",
    "i18n/zh-CN.po",
}
local installed = {}
for _, path in ipairs(files) do
    installed[#installed + 1] = { source = path, destination = plugin .. "/" .. path }
end
lito.install({
    files = installed,
    inventories = { { destination = plugin .. "/files.txt", relative_to = plugin } },
})
