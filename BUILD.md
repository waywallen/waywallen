# Building Waywallen

## System dependencies

| Dependency | Version | Notes |
|------------|---------|-------|
| [Lito](https://github.com/litocpp/lito) | 0.8.16 | Project build entry |
| Rust | stable | |
| Clang | 22+ | [LLVM-22.1.8-Linux-X64](https://github.com/llvm/llvm-project/releases/download/llvmorg-22.1.8/LLVM-22.1.8-Linux-X64.tar.xz) |
| CMake | 3.28+ | Host tool used by Lito source dependency providers |
| Ninja | - | Build tool used by Lito source dependency providers |
| Vulkan loader | ≥ 1.1 | runtime: `vulkan-icd-loader` (Arch) · `libvulkan1` (Debian/Ubuntu) · `vulkan-loader` (Fedora) |
| Vulkan headers | ≥ 1.1 | **build-time**, provides `vulkan/vulkan.h`: `vulkan-headers` (Arch/Fedora) · `libvulkan-dev` (Debian/Ubuntu) |
| Wayland and X11 development files | - | Wayland client and `wayland-scanner`, X11, Xext, Xrender, XCB and XCB RandR, xkbcommon |
| Fontconfig, FreeType, HarfBuzz | - | Native font discovery and text shaping |
| Expat | - | Wallpaper definitions, SVG and release notes. Requires `pkg-config expat` |
| ICU, OpenSSL | - | Translation codegen (host ICU), TLS |
| glslang, protoc | - | Shader and protobuf build tools |
| GBM | - | Development package |
| EGL / GLES2 headers | - | Wallpaper frame capture: `libegl-dev` and `libgles-dev` (Debian/Ubuntu), or the corresponding development packages |
| ffmpeg | - | Development packages used by the renderer plugins |

## Build, install, run

```bash
lito build --profile release
lito install --prefix install --profile release
```

This produces under `install/`:

```
install/bin/
    waywallen                          # daemon (Rust)
    waywallen-ui                       # Vui / Vui Material3 UI
install/lib/
    libwaywallen-bridge.so             # renderer bridge library
    pkgconfig/waywallen-bridge.pc      # pkg-config metadata
install/share/waywallen/plugins/
    org.waywallen.image/{plugin.toml, files.txt, main.lua, image/..., bin/waywallen-image-renderer}
    org.waywallen.video/{plugin.toml, files.txt, main.lua, video/..., bin/waywallen-video-renderer}
    org.waywallen.wallhaven/{plugin.toml, files.txt, main.lua, wallhaven/...}
install/share/{applications,metainfo,icons/...}/
```

Use `--profile debug` for development artifacts. To build or test a single package, select it
with `-p`:

```bash
lito build -p waywallen-ui --profile debug
lito test -p waywallen-bridge --profile debug
```

`--profile` takes the Lito built-in profiles: `debug`, `release`, `relwithdebinfo` and `plain`.

`-p` takes a workspace package name:

| Package | Path |
|---------|------|
| `waywallen-ui` | `ui` |
| `waywallen-bridge` | `bridge` |
| `waywallen-plugin-common` | `plugins/common` |
| `waywallen-image-plugin` | `plugins/org.waywallen.image` |
| `waywallen-video-plugin` | `plugins/org.waywallen.video` |
| `waywallen-wallhaven-plugin` | `plugins/org.waywallen.wallhaven` |
| `waywallen-i18n` | `tools/i18n` |
| `waywallen-plugin-i18n` | `tools/i18n/po` |

A bare `lito build` builds the workspace's `default-members`, including the Vui UI. The
bridge is built as a dependency of the plugin packages.

The `waywallen` daemon is not a Lito package at all. It is the Rust crate at the repository root,
declared as a Cargo external dependency of `waywallen-ui`, so Lito drives Cargo for it.

`waywallen-layer-shell` lives in the `waywallen-display` Cargo package. It is not built or
installed by the normal Lito flow; packaging that bundles the display backend builds it from the
`waywallen-display` repository.

## Launching

```bash
cd install
export LD_LIBRARY_PATH="$PWD/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
./bin/waywallen --ui ./bin/waywallen-ui
```

## Packaging

The “On battery” auto replay rule reads UPower on the system bus. Flatpak packages
need `--system-talk-name=org.freedesktop.UPower` to enable it.

Build release artifacts and stage them into the package root with Lito:

```bash
lito build --profile release
lito install --prefix package-root/usr --profile release
```

Packages should consume the staged install tree. Lito is the public project build interface; CMake
is only used internally by source dependency providers.

For a paired local build of the system background provider, set `WAYWALLEN_DISPLAY_SRC`
to the local waywallen-display checkout, or set `WAYWALLEN_DISPLAY_REPO` and
`WAYWALLEN_DISPLAY_REF` to the repository and revision to build. Update the default
AppImage pin after the display provider lands in waywallen-display.

The protocol XMLs (`protocol/*.xml`) and `proto/control.proto` / `proto/filter.proto` are build-time
codegen inputs and are not shipped in the package. Read them from the source tree if you need to
implement a third-party client.

A third-party client asks the daemon what it speaks instead of comparing release strings: read the
`Capabilities` property of `org.waywallen.waywallen.Daemon1`. The first entry is the control-plane
revision (`control.v1`), the rest are optional features to check by name before use. An
`UnknownProperty` error means a daemon older than the property; `Version` identifies a build, not a
contract.
