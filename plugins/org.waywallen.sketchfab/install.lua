local plugin = "share/waywallen/plugins/org.waywallen.sketchfab"

local function plugin_path(path)
    return plugin .. "/" .. path
end

lito.install({
    artifacts = {
        {
            target = { kind = "bin", name = "waywallen-sketchfab-prepare" },
            destination = plugin_path("helpers/waywallen-sketchfab-prepare"),
        },
    },
    files = {
        { source = "plugin.toml", destination = plugin_path("plugin.toml") },
        { source = "main.lua", destination = plugin_path("main.lua") },
        { source = "sketchfab/api.lua", destination = plugin_path("sketchfab/api.lua") },
        { source = "sketchfab/discover.lua", destination = plugin_path("sketchfab/discover.lua") },
        { source = "sketchfab/environment.lua", destination = plugin_path("sketchfab/environment.lua") },
        { source = "sketchfab/map.lua", destination = plugin_path("sketchfab/map.lua") },
        { source = "sketchfab/presentation.lua", destination = plugin_path("sketchfab/presentation.lua") },
        { source = "sketchfab/session.lua", destination = plugin_path("sketchfab/session.lua") },
        { source = "sketchfab/source.lua", destination = plugin_path("sketchfab/source.lua") },
        { source = "sketchfab/wallpaper.lua", destination = plugin_path("sketchfab/wallpaper.lua") },
        { source = "i18n/de.po", destination = plugin_path("i18n/de.po") },
        { source = "i18n/es.po", destination = plugin_path("i18n/es.po") },
        { source = "i18n/fr.po", destination = plugin_path("i18n/fr.po") },
        { source = "i18n/pl.po", destination = plugin_path("i18n/pl.po") },
        { source = "i18n/it.po", destination = plugin_path("i18n/it.po") },
        { source = "i18n/pt-BR.po", destination = plugin_path("i18n/pt-BR.po") },
        { source = "i18n/ru.po", destination = plugin_path("i18n/ru.po") },
        { source = "i18n/uk.po", destination = plugin_path("i18n/uk.po") },
        { source = "i18n/zh-CN.po", destination = plugin_path("i18n/zh-CN.po") },
    },
    inventories = {
        {
            destination = plugin_path("files.txt"),
            relative_to = plugin,
        },
    },
})
