#!/usr/bin/env bash
# Build the AppImage and export its update metadata, debug symbols and Conda environment.
set -euo pipefail
umask 022

info() { printf '\n==> %s\n' "$*"; }
fail() { printf 'AppImage build failed: %s\n' "$*" >&2; exit 1; }
require_commands() {
    local tool
    for tool in "$@"; do
        command -v "$tool" >/dev/null || fail "missing command: $tool"
    done
}

cd "$(dirname "${BASH_SOURCE[0]}")/.."
root=$PWD
build="$root/build/appimage"
prefix=${WAYWALLEN_CONDA_PREFIX:-$root/build/conda-envs/${WAYWALLEN_CONDA_ENV:-waywallen}}
arch=$(uname -m)
case "$arch" in
    x86_64|amd64) arch=x86_64; platform=linux-64 ;;
    aarch64|arm64) arch=aarch64; platform=linux-aarch64 ;;
    *) fail "unsupported architecture $arch" ;;
esac

require_commands conda cargo rustc curl git glslangValidator zsyncmake /usr/bin/pkg-config
for file in environment.yml lito.toml lito.lock Cargo.lock; do
    [[ -s "$file" ]] || fail "missing $root/$file"
done
if [[ -n "${WAYWALLEN_DISPLAY_SRC:-}" && ! -f "$WAYWALLEN_DISPLAY_SRC/Cargo.toml" ]]; then
    fail "missing $WAYWALLEN_DISPLAY_SRC/Cargo.toml"
fi

if [[ -n "${LITO_BIN:-}" ]] && "$LITO_BIN" --help >/dev/null 2>&1; then
    info "Using Lito from $LITO_BIN"
else
    info "Installing Lito"
    curl -fsSL --retry 3 https://raw.githubusercontent.com/litocpp/lito/main/install.sh | sh
    LITO_BIN="$HOME/.local/bin/lito"
fi
require_commands "$LITO_BIN"

version=${WAYWALLEN_BUILD_VERSION:-}
if [[ -z "$version" ]]; then
    version=$(awk -F'"' '/^version = "/ {print $2; exit}' lito.toml)
    [[ -n "$version" ]] || fail "could not read the workspace version from lito.toml"
    if sha=$(git rev-parse --short=7 HEAD 2>/dev/null); then
        dirty=
        git diff --quiet --ignore-submodules HEAD || dirty=-dirty
        if [[ -n "$dirty" ]] || ! git describe --exact-match --tags --match "v$version" >/dev/null 2>&1; then
            version+="-g$sha$dirty"
        fi
    fi
fi
[[ "$version" =~ ^[[:alnum:]][[:alnum:]_.+-]*$ ]] || fail "invalid version $version"
export WAYWALLEN_APPIMAGE_NAME="waywallen-$version-$arch.AppImage"
info "Preparing $WAYWALLEN_APPIMAGE_NAME"

# Cargo treats nested checkouts as members of the daemon workspace.
export TMPDIR=${TMPDIR:-${RUNNER_TEMP:-$root/../tmp}}
mkdir -p "$build" "$TMPDIR"
stage=$(mktemp -d "$TMPDIR/waywallen-appimage.XXXXXXXX")
trap 'rm -rf -- "$stage"' EXIT
export WAYWALLEN_APPIMAGE_ZSYNC="$stage/$WAYWALLEN_APPIMAGE_NAME.zsync"
export WAYWALLEN_APPIMAGE_DEBUG="$stage/${WAYWALLEN_APPIMAGE_NAME%.AppImage}.debug.tar.zst"
conda_explicit="$stage/${WAYWALLEN_APPIMAGE_NAME%.AppImage}.conda-explicit.txt"

export XDG_CACHE_HOME=${XDG_CACHE_HOME:-$root/build/.cache}
export CONDARC=${CONDARC:-$root/build/condarc}
if [[ ! -f "$CONDARC" ]]; then
    cat > "$CONDARC" <<'YAML'
channels:
  - conda-forge
  - nodefaults
channel_priority: strict
default_channels: []
auto_activate_base: false
YAML
fi

env_file="$stage/environment-$platform.yml"
cp environment.yml "$env_file"
# libstdc++ 15.2 lacks the std::quoted stream operators for import std.
printf '  - %s\n' "clang_$platform=22" "clangxx_$platform=22" clangdev=22 llvmdev=22 \
    "libstdcxx-devel_$platform=16" libstdcxx=16 \
    "sysroot_$platform=2.28" "mesa-libgbm-devel-conda-$arch=23.1.4" \
    libharfbuzz-devel libjpeg-turbo xorg-libxi imagemagick zstd >> "$env_file"

set +u
source "$(conda info --base)/etc/profile.d/conda.sh"
if [[ -d "$prefix/conda-meta" ]]; then
    info "Updating Conda environment at $prefix"
    conda env update -p "$prefix" -f "$env_file" --prune
else
    info "Creating Conda environment at $prefix"
    conda env create -p "$prefix" -f "$env_file"
fi
conda activate "$prefix"
conda list --prefix "$CONDA_PREFIX" --explicit --md5 > "$conda_explicit"
set -u
require_commands magick zstd tar strip protoc wayland-scanner
[[ -n "${CC:-}" && -n "${CXX:-}" ]] || fail "Conda did not activate its C/C++ compilers"
require_commands "$CC" "$CXX" "$CONDA_PREFIX/bin/"{clang-scan-deps,ld.lld,llvm-config,llvm-ar,llvm-objcopy}
llvm_include=$("$CONDA_PREFIX/bin/llvm-config" --includedir)
[[ -f "$llvm_include/clang/AST/AST.h" ]] || fail "missing Clang development headers in $llvm_include"
host=$(rustc -vV | awk '/^host: / {print $2}')
[[ -n "$host" ]] || fail "could not read the rustc host target"
host=${host//-/_}
build_id="-Wl,--build-id=sha1"
export "CARGO_TARGET_${host^^}_LINKER=$CC"
export "CARGO_TARGET_${host^^}_RUSTFLAGS=-Clink-arg=$build_id"
bash scripts/build_ffmpeg.sh
bash scripts/copy_syslibs.sh

display=${WAYWALLEN_DISPLAY_SRC:-}
if [[ -z "$display" ]]; then
    repo=${WAYWALLEN_DISPLAY_REPO:-https://github.com/waywallen/waywallen-display.git}
    ref=${WAYWALLEN_DISPLAY_REF:-295009f0bdbab690b2b643641414f7f5e9ad1903}
    cache="$build/waywallen-display.git"
    [[ -d "$cache" ]] || git init -q --bare "$cache"
    info "Preparing waywallen-display at $ref"
    if [[ ! "$ref" =~ ^[[:xdigit:]]{40}$ ]] || ! git -C "$cache" cat-file -e "$ref^{commit}" 2>/dev/null; then
        git -C "$cache" fetch --depth 1 "$repo" "$ref"
        ref=FETCH_HEAD
    fi
    display="$stage/display"
    mkdir "$display"
    git -C "$cache" archive "$ref" | tar -x -C "$display"
fi
# The display binaries are built outside the Lito workspace.
info "Building waywallen-layer-shell and waywallen-x11 from $display"
CARGO_PROFILE_RELEASE_LTO=thin CARGO_PROFILE_RELEASE_DEBUG=line-tables-only CARGO_PROFILE_RELEASE_STRIP=none \
    cargo build --manifest-path "$display/Cargo.toml" --target-dir "$build/display" \
        --bin waywallen-layer-shell --bin waywallen-x11 --features x11 --release --locked

pkg_dirs="['$CONDA_PREFIX/lib/pkgconfig','$CONDA_PREFIX/share/pkgconfig']"
args=(--no-config --locked --profile appimage --build-dir build/appimage
    -c "packages.luato.features=['vendored']"
    -c "toolchain.cc='$CC'" -c "toolchain.cxx='$CXX'"
    -c "build.linker-options=['$build_id']"
    -c "tools.pkg-config.search-path=[]" -c "tools.pkg-config.library-path=$pkg_dirs"
    -c "tools.cmake.search-path=['$CONDA_PREFIX']"
)
info "Building and packing $WAYWALLEN_APPIMAGE_NAME using lito.lock"
"$LITO_BIN" pack "${args[@]}" -p waywallen-ui --recipe appimage --output "$stage/$WAYWALLEN_APPIMAGE_NAME"
outputs=(
    "$stage/$WAYWALLEN_APPIMAGE_NAME"
    "$WAYWALLEN_APPIMAGE_ZSYNC"
    "$WAYWALLEN_APPIMAGE_DEBUG"
    "$conda_explicit"
)
for file in "${outputs[@]}"; do
    [[ -f "$file" && -s "$file" ]] || fail "missing or empty output $file"
done
[[ -x "${outputs[0]}" ]] || fail "AppImage is not executable"
mv -- "${outputs[@]}" "$root/"
info "Build complete"
printf 'AppImage: %s\nUpdate metadata: %s\nDebug symbols: %s\nConda environment: %s\n' \
    "$root/$WAYWALLEN_APPIMAGE_NAME" "$root/$WAYWALLEN_APPIMAGE_NAME.zsync" \
    "$root/${WAYWALLEN_APPIMAGE_DEBUG##*/}" "$root/${conda_explicit##*/}"
