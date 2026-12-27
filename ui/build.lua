local target = lito.target({ kind = "bin", name = "waywallen-ui" })
local arb = lito.host_tool(target, "vui-tools", "vui-arb")

for _, domain in ipairs({ "window", "settings", "library", "filters", "discover", "remote", "manage",
  "displays", "playlists", "playlist_edit", "status", "plugins", "plugin_settings",
  "settings_exclusions", "library_selection", "detail_properties", "detail_presets", "errors" }) do
  local inputs = {}
  local args = { "waywallen.vui_ui:l10n." .. domain, "waywallen::vui_ui::l10n::" .. domain, "@OUTPUT@" }
  for index, locale in ipairs({ "en", "de", "es", "fr", "it", "pl", "pt_BR", "ru", "uk", "zh_Hans" }) do
    inputs[index] = "l10n/" .. domain .. "_" .. locale .. ".arb"
    args[#args + 1] = "@INPUT:" .. index .. "@"
  end
  local generated = lito.run({
    tool = arb,
    cwd = ".",
    inputs = inputs,
    outputs = { "src/l10n/" .. domain .. ".cppm" },
    args = args,
  })
  lito.target_add_generated_source(target, generated.outputs[1])
end
