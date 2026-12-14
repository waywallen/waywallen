local lito = require("@lito")
local appimage = require("@lito.appimage")

local output = assert(lito.env("WAYWALLEN_APPIMAGE_NAME"), "run scripts/build_appimage_lito.sh")
local lib = assert(lito.env("CONDA_PREFIX")) .. "/lib"
local display = "../build/appimage/display/release/"
local id = "org.waywallen.waywallen"

appimage.package {
  install = { workspace = true, prefix = "usr" },
  binaries = { display .. "waywallen-layer-shell", display .. "waywallen-x11" },
  output = output,
  debug_output = lito.env("WAYWALLEN_APPIMAGE_DEBUG"),
  tools_dir = "../build/_tools",
  desktop = "share/applications/" .. id .. ".desktop",
  icon = "share/icons/hicolor/scalable/apps/" .. id .. ".svg",
  apprun = "assets/AppRun",
  library_paths = { lib },
  libraries = {
    lib .. "/libstdc++.so.6",
    lib .. "/libopenal.so.1",
    lib .. "/liblz4.so.1",
    lib .. "/libexpat.so.1",
  },
  exclude_libraries = {
    "libvulkan.so.*", "libgcc_s.so.*", "libdbus-1.so.*", "libcom_err.so.*",
    "libkrb5*", "libk5crypto.so.*", "libgssapi_krb5*", "libxkbcommon*",
  },
  strip_libraries = true,
  no_appstream = true,
  update_information = function(arch)
    return "gh-releases-zsync|waywallen|waywallen|latest|waywallen-*-" .. arch .. ".AppImage.zsync"
  end,
  zsync_output = lito.env("WAYWALLEN_APPIMAGE_ZSYNC") or "../" .. output .. ".zsync",
}
