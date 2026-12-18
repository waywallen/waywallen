local plugin = "share/waywallen/plugins/org.waywallen.pixiv"
local files = {
    "plugin.toml",
    "main.lua",
    "pixiv/api.lua",
    "pixiv/browser.lua",
    "pixiv/session.lua",
    "pixiv/session_login.lua",
    "pixiv/map.lua",
    "pixiv/discover.lua",
    "i18n/de.po",
    "i18n/es.po",
    "i18n/fr.po",
    "i18n/it.po",
    "i18n/pl.po",
    "i18n/pt-BR.po",
    "i18n/ru.po",
    "i18n/uk.po",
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
