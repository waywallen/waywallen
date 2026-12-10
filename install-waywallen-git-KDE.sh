#!/usr/bin/env bash
set -Eeuo pipefail
IFS=$'\n\t'
umask 022

# Waywallen (git) installer and updater for Fedora, Debian/Ubuntu and Arch
#
#
# When Waywallen and its dependencies are already installed, this script
# upgrades all system dependencies, toolchain components, Waywallen,
# waywallen-display, the KDE Plasma integration, and Open Wallpaper Engine
# to their latest versions.
#
# Options:
#   --skip-system-package-updates   Skip distribution package installation/updates
#   -h, --help                      Show this help message and exit
#
# Environment overrides:
#   WAYWALLEN_BRANCH=<branch>               Git branch/ref for waywallen (default: repo HEAD)
#   WAYWALLEN_DISPLAY_BRANCH=<branch>       Git branch/ref for waywallen-display (default: repo HEAD)
#   OPEN_WALLPAPER_ENGINE_BRANCH=<branch>   Git branch/ref for open-wallpaper-engine (default: repo HEAD)
#   LITO_PROFILE=plain|release              Lito build profile (default: plain)
#   SKIP_SYSTEM_PACKAGE_UPDATES=0|1         Skip distribution package updates/installs (default: 0)

# ------------------------------------------------------------
# Configuration
# ------------------------------------------------------------

RED=$'\033[0;31m'
YELLOW=$'\033[0;33m'
GREEN=$'\033[0;32m'
NC=$'\033[0m'

# Toolchain requirements.
MIN_CLANG_MAJOR=22
MIN_LITO_VERSION='0.8.5'
LLVM_APT_VERSION=22

WAYWALLEN_BRANCH=${WAYWALLEN_BRANCH:-}
WAYWALLEN_DISPLAY_BRANCH=${WAYWALLEN_DISPLAY_BRANCH:-}
OPEN_WALLPAPER_ENGINE_BRANCH=${OPEN_WALLPAPER_ENGINE_BRANCH:-}
LITO_PROFILE=${LITO_PROFILE:-plain}
SKIP_SYSTEM_PACKAGE_UPDATES=${SKIP_SYSTEM_PACKAGE_UPDATES:-0}

WORKDIR=''
CURRENT_STEP='Initialisation'
START_TIME=$SECONDS
SUDO_KEEPALIVE_PID=''
SPINNER_PID=''
CURRENT_LOGFILE=''
DISTRO_FAMILY='unknown'
CONDA_EXE_PATH=''
LLVM_BIN_DIR=''

error() { printf '%s[ERROR]%s %s\n' "$RED" "$NC" "$*" >&2; }
warn() { printf '%s[WARN]%s %s\n' "$YELLOW" "$NC" "$*" >&2; }
info() { printf '%s[INFO]%s %s\n' "$GREEN" "$NC" "$*"; }

usage() {
        cat <<'EOF'
Usage: install-waywallen-git-KDE.sh [OPTIONS]

Options:
  --skip-system-package-updates   Skip distro package manager upgrades/installs
  -h, --help                      Show this help message and exit

Environment overrides:
  WAYWALLEN_BRANCH                Git branch/ref for waywallen (default: repo HEAD)
  WAYWALLEN_DISPLAY_BRANCH        Git branch/ref for waywallen-display (default: repo HEAD)
  OPEN_WALLPAPER_ENGINE_BRANCH    Git branch/ref for open-wallpaper-engine (default: repo HEAD)
  LITO_PROFILE                    Lito build profile: plain|release (default: plain)
  SKIP_SYSTEM_PACKAGE_UPDATES     Set to 1 to skip distro package steps (default: 0)
EOF
}

parse_args() {
        while (($# > 0)); do
                case "$1" in
                --skip-system-package-updates | --skip-system-packages)
                        SKIP_SYSTEM_PACKAGE_UPDATES=1
                        ;;
                -h | --help)
                        usage
                        exit 0
                        ;;
                *)
                        error "Unknown option: $1"
                        usage >&2
                        exit 1
                        ;;
                esac
                shift
        done
}

parse_args "$@"

# ------------------------------------------------------------
# Cleanup and signal handling
# ------------------------------------------------------------

cleanup() {
        local status=$?
        trap - EXIT ERR INT TERM
        set +e

        if [[ -n "$SPINNER_PID" ]]; then
                kill "$SPINNER_PID" 2>/dev/null
                wait "$SPINNER_PID" 2>/dev/null
                SPINNER_PID=''
        fi

        if [[ -n "$SUDO_KEEPALIVE_PID" ]]; then
                kill "$SUDO_KEEPALIVE_PID" 2>/dev/null
                wait "$SUDO_KEEPALIVE_PID" 2>/dev/null
                SUDO_KEEPALIVE_PID=''
        fi

        if [[ -n "$CURRENT_LOGFILE" && -f "$CURRENT_LOGFILE" ]]; then
                rm -f -- "$CURRENT_LOGFILE"
                CURRENT_LOGFILE=''
        fi

        if [[ -n "$WORKDIR" && -d "$WORKDIR" ]]; then
                rm -rf -- "$WORKDIR"
        fi

        if ((status == 0)); then
                printf '\n'
                info "Installation/upgrade completed successfully."
                info "Elapsed time: $((SECONDS - START_TIME)) seconds."
        else
                printf '\n' >&2
                error "Installation/upgrade failed with exit code $status."
                error "Last active step: $CURRENT_STEP"
                error "Temporary build files have been cleaned up."
        fi

        exit "$status"
}

on_error() {
        local status=$?
        local line=${BASH_LINENO[0]:-unknown}

        error "Command failed with exit code $status at line $line."
        error "Step: $CURRENT_STEP"

        return "$status"
}

on_signal() {
        local signal=$1
        local status=$2

        error "Received $signal; stopping installation/upgrade."

        if [[ -n "$SPINNER_PID" ]]; then
                kill -TERM "$SPINNER_PID" 2>/dev/null || true
        fi

        exit "$status"
}

trap cleanup EXIT
trap on_error ERR
trap 'on_signal INT 130' INT
trap 'on_signal TERM 143' TERM

# ------------------------------------------------------------
# Spinner and checked command execution
# ------------------------------------------------------------

spinner() {
        local pid=$1
        local label=$2
        local frames='⠋⠙⠹⠸⠼⠴⠦⠧⠇⠏'
        local i=0

        while kill -0 "$pid" 2>/dev/null; do
                printf '\r\033[K%s %s' "${frames:i%10:1}" "$label"
                i=$((i + 1))
                sleep 0.1
        done

        printf '\r\033[K'
}

run_with_spinner() {
        local label=$1
        shift

        local logfile
        local status

        local logdir="${WORKDIR:-${TMPDIR:-/tmp}}"
        [[ -d "$logdir" ]] || logdir="${TMPDIR:-/tmp}"
        logfile=$(mktemp "$logdir/waywallen-log.XXXXXX")
        CURRENT_LOGFILE="$logfile"

        info "$label"

        "$@" >"$logfile" 2>&1 &
        SPINNER_PID=$!

        spinner "$SPINNER_PID" "$label"

        if wait "$SPINNER_PID"; then
                status=0
        else
                status=$?
        fi

        SPINNER_PID=''

        if ((status == 0)); then
                printf '%s[OK]%s %s\n' "$GREEN" "$NC" "$label"
                rm -f -- "$logfile"
                CURRENT_LOGFILE=''
                return 0
        fi

        error "$label failed (exit code $status)."
        printf '%s\n' '-------- Command output --------' >&2
        cat "$logfile" >&2 || true
        printf '%s\n' '------ End command output ------' >&2

        rm -f -- "$logfile"
        CURRENT_LOGFILE=''
        return "$status"
}

# ------------------------------------------------------------
# Generic helpers
# ------------------------------------------------------------

# version_ge A B: succeeds when version A >= version B.
version_ge() {
        [[ "$(printf '%s\n%s\n' "$2" "$1" | sort -V | head -n 1)" == "$2" ]]
}

# clone_git_repo URL DEST [BRANCH]
# Full clone with submodules and Git LFS (when configured) so git describe,
# submodules, and LFS assets work reliably.
clone_git_repo() {
        local url=$1
        local dest=$2
        local branch=${3:-}

        local clone_args=(--quiet --recurse-submodules)
        if [[ -n "$branch" ]]; then
                clone_args+=(--branch "$branch")
        fi

        git clone "${clone_args[@]}" "$url" "$dest"

        if [[ -f "$dest/.gitattributes" ]] && grep -q 'filter=lfs' "$dest/.gitattributes"; then
                git -C "$dest" lfs install --local
                git -C "$dest" lfs pull
        fi
}

log_git_revision() {
        local name=$1
        local dir=$2
        local rev
        local ref

        rev=$(git -C "$dir" rev-parse --short HEAD 2>/dev/null || echo 'unknown')
        ref=$(git -C "$dir" symbolic-ref --short HEAD 2>/dev/null || echo 'detached')
        info "$name checked out at ${ref} (${rev})."
}

# ------------------------------------------------------------
# Distribution detection and dependency installation / upgrade
# ------------------------------------------------------------

# Prints one of: fedora, debian, arch, unknown.
detect_distro_family() {
        local ids=" ${ID:-} ${ID_LIKE:-} "

        ids=${ids//$'\n'/ }
        ids=${ids//$'\t'/ }

        case "$ids" in
        *" fedora "* | *" rhel "* | *" centos "*) printf 'fedora\n' ;;
        *" arch "* | *" archlinux "*) printf 'arch\n' ;;
        *" debian "* | *" ubuntu "*) printf 'debian\n' ;;
        *) printf 'unknown\n' ;;
        esac
}

install_deps_fedora() {
        info "Upgrading packages and installing required build dependencies (Fedora)"

        local packages=(
                cmake conda gcc gcc-c++ make ninja-build nasm ccache
                pkgconf-pkg-config pipewire-devel clang clang-tools-extra llvm llvm-devel lld
                glslang glfw-devel
                git git-lfs
                curl gettext
                rust cargo kf6-kpackage kf6-kpackage-devel plasma-workspace
                sqlite-devel libzstd-devel
                vulkan-headers vulkan-loader vulkan-loader-devel
                libglvnd-devel libva libva-devel libva-utils mesa-libGL-devel mesa-libEGL-devel mesa-libGLES-devel mesa-libgbm-devel
                libdrm-devel pulseaudio-libs-devel pulseaudio-libs freetype-devel expat-devel
                lz4-devel zlib-ng-compat-devel
                wayland-devel wayland-protocols-devel
                libX11-devel libXcomposite-devel libXdamage-devel
                libXext-devel libXfixes-devel libXrandr-devel libXrender-devel
                libXScrnSaver-devel libxcb-devel libxkbcommon-devel
                alsa-lib-devel gtk3-devel nss-devel
                gbm protobuf-compiler
                qt6-qtbase-private-devel
                qt6-qtdeclarative-private-devel
                qt6-qtbase-devel
                qt6-qtdeclarative-devel
                qt6-qtwebsockets-devel
                qt6-qttools-devel
                qt6-qtgrpc-devel
                qt6-qtshadertools-devel
                ffmpeg-free-devel libdav1d-devel
        )

        sudo dnf upgrade -y --refresh
        sudo dnf install -y --skip-unavailable "${packages[@]}"
}

# Adds/refreshes the official apt.llvm.org repository and installs/upgrades LLVM/Clang/LLD.
install_llvm_apt() {
        local codename=${UBUNTU_CODENAME:-${VERSION_CODENAME:-}}
        local keyring=/etc/apt/keyrings/apt.llvm.org.asc
        local suite

        if [[ -z "$codename" ]]; then
                error "Could not determine the distribution codename for the LLVM repository."
                return 1
        fi

        suite="llvm-toolchain-${codename}-${LLVM_APT_VERSION}"

        info "Adding/refreshing the official LLVM apt repository ($suite)"

        sudo env DEBIAN_FRONTEND=noninteractive apt-get install -y ca-certificates curl gnupg

        # Make sure LLVM publishes this version for this release.
        if ! curl --proto '=https' --tlsv1.2 -fsSI \
                "https://apt.llvm.org/${codename}/dists/${suite}/Release" >/dev/null 2>&1; then
                error "apt.llvm.org has no LLVM ${LLVM_APT_VERSION} repository for '${codename}'."
                error "Install clang >= ${MIN_CLANG_MAJOR} manually and re-run the script."
                return 1
        fi

        sudo install -d -m 755 /etc/apt/keyrings
        curl --proto '=https' --tlsv1.2 -fsSL https://apt.llvm.org/llvm-snapshot.gpg.key |
                sudo tee "$keyring" >/dev/null

        printf 'deb [signed-by=%s] https://apt.llvm.org/%s/ %s main\n' \
                "$keyring" "$codename" "$suite" |
                sudo tee /etc/apt/sources.list.d/apt-llvm-org.list >/dev/null

        sudo apt-get update

        sudo env DEBIAN_FRONTEND=noninteractive apt-get install -y \
                "clang-${LLVM_APT_VERSION}" \
                "clang-tools-${LLVM_APT_VERSION}" \
                "lld-${LLVM_APT_VERSION}" \
                "llvm-${LLVM_APT_VERSION}" \
                "llvm-${LLVM_APT_VERSION}-dev"

        LLVM_BIN_DIR="/usr/lib/llvm-${LLVM_APT_VERSION}/bin"
}

install_deps_debian() {
        info "Upgrading packages and installing required build dependencies (Debian/Ubuntu)"

        local packages=(
                # Toolchain (clang/llvm/lld come from apt.llvm.org below)
                build-essential cmake gcc g++ make ninja-build nasm ccache
                pkg-config
                rustc cargo libssl-dev
                git git-lfs curl gettext
                libsqlite3-dev libzstd-dev
                # Shaders, windowing, GPU
                glslang-tools glslang-dev libglfw3-dev
                libvulkan-dev vulkan-tools
                libglvnd-dev libgl-dev libegl-dev libgles-dev libgbm-dev
                libva-dev vainfo libdrm-dev
                # Audio and multimedia
                libpipewire-0.3-dev libpulse-dev libasound2-dev
                libavcodec-dev libavformat-dev libavutil-dev
                libswscale-dev libswresample-dev libdav1d-dev
                # Misc libraries
                libfreetype-dev libexpat1-dev liblz4-dev zlib1g-dev
                libgtk-3-dev libnss3-dev
                protobuf-compiler libprotobuf-dev
                # Wayland / X11
                libwayland-dev wayland-protocols libxkbcommon-dev
                libx11-dev libxcomposite-dev libxdamage-dev libxext-dev
                libxfixes-dev libxrandr-dev libxrender-dev libxss-dev
                libxcb1-dev
                # Qt 6
                qt6-base-dev qt6-base-private-dev
                qt6-declarative-dev qt6-declarative-private-dev
                qt6-websockets-dev qt6-tools-dev qt6-tools-dev-tools
                qt6-l10n-tools qt6-grpc-dev qt6-shadertools-dev
                # KDE Plasma / KDE Frameworks 6
                plasma-workspace plasma-workspace-dev
                libkf6package-dev kpackagetool6 libkf6package-bin
        )

        local available=()
        local missing=()
        local pkg

        sudo apt-get update
        sudo env DEBIAN_FRONTEND=noninteractive apt-get upgrade -y

        # apt aborts on unknown package names, so filter the list first.
        for pkg in "${packages[@]}"; do
                if apt-cache show "$pkg" >/dev/null 2>&1; then
                        available+=("$pkg")
                else
                        missing+=("$pkg")
                fi
        done

        if ((${#missing[@]} > 0)); then
                local IFS=' '
                warn "Packages not available on this release (skipped): ${missing[*]}"
        fi

        if ((${#available[@]} > 0)); then
                sudo env DEBIAN_FRONTEND=noninteractive \
                        apt-get install -y "${available[@]}"
        fi

        install_llvm_apt
}

install_deps_arch() {
        info "Upgrading packages and installing required build dependencies (Arch)"

        # Always perform a full system upgrade first so existing deps are up to date
        # and partial upgrades are avoided.
        sudo pacman -Syu --noconfirm

        local packages=(
                # Toolchain (base-devel provides gcc, make, pkgconf, ...)
                base-devel cmake gcc make ninja nasm ccache pkgconf
                clang llvm lld rust
                git git-lfs curl gettext
                sqlite zstd
                # Shaders, windowing, GPU (mesa ships GL/EGL/GLES/GBM headers)
                glslang glfw vulkan-headers vulkan-icd-loader
                libglvnd mesa libva libva-utils libdrm
                # Audio and multimedia
                pipewire libpulse alsa-lib ffmpeg dav1d
                # Misc libraries
                freetype2 expat lz4 zlib gtk3 nss protobuf
                # Wayland / X11
                wayland wayland-protocols libxkbcommon
                libx11 libxcomposite libxdamage libxext libxfixes
                libxrandr libxrender libxss libxcb
                # Qt 6 (private headers are included in the base packages)
                qt6-base qt6-declarative qt6-websockets qt6-tools
                qt6-grpc qt6-shadertools qt6-wayland
                # KDE Plasma / KDE Frameworks 6 (kpackagetool6 is in kpackage)
                plasma-workspace kpackage
        )

        local needed=()
        mapfile -t needed < <(pacman -T "${packages[@]}" 2>/dev/null || true)

        if ((${#needed[@]} == 0)); then
                info "All Arch build dependencies are installed and up to date."
                return 0
        fi

        local available=()
        local missing=()
        local pkg

        # pacman aborts on unknown targets, so filter the list first.
        for pkg in "${needed[@]}"; do
                if pacman -Si "$pkg" >/dev/null 2>&1; then
                        available+=("$pkg")
                else
                        missing+=("$pkg")
                fi
        done

        if ((${#missing[@]} > 0)); then
                local IFS=' '
                warn "Packages not found in the sync databases (skipped): ${missing[*]}"
        fi

        if ((${#available[@]} > 0)); then
                sudo pacman -S --needed --noconfirm "${available[@]}"
        fi
}

# ------------------------------------------------------------
# Toolchain checks and build environment
# ------------------------------------------------------------

upgrade_rust_toolchain() {
        if command -v rustup >/dev/null 2>&1; then
                if rustup toolchain list 2>/dev/null | grep -q '^stable'; then
                        run_with_spinner "Updating Rust toolchain (stable)" \
                                rustup update stable
                else
                        run_with_spinner "Installing Rust toolchain (stable)" \
                                rustup toolchain install stable
                fi
        fi
}

check_toolchain() {
        local clang_major
        local lito_version

        if ! command -v clang >/dev/null 2>&1; then
                error "clang was not found. clang >= ${MIN_CLANG_MAJOR} is required."
                return 1
        fi

        clang_major=$(clang --version | sed -nE 's/.*version ([0-9]+).*/\1/p' | head -n 1)

        if ((${clang_major:-0} < MIN_CLANG_MAJOR)); then
                error "clang >= ${MIN_CLANG_MAJOR} is required (found ${clang_major:-unknown})."
                return 1
        fi
        info "clang $clang_major detected."

        if ! command -v ld.lld >/dev/null 2>&1; then
                error "lld (ld.lld) was not found; it is required by the build."
                return 1
        fi

        if ! command -v cargo >/dev/null 2>&1 || ! command -v rustc >/dev/null 2>&1; then
                error "Rust toolchain (cargo/rustc) was not found."
                return 1
        fi
        info "$(rustc --version) detected."

        lito_version=$(lito --version 2>/dev/null |
                grep -oE '[0-9]+\.[0-9]+\.[0-9]+' | head -n 1 || true)

        if [[ -z "$lito_version" ]]; then
                warn "Could not determine the lito version; need >= ${MIN_LITO_VERSION}."
        elif ! version_ge "$lito_version" "$MIN_LITO_VERSION"; then
                error "lito >= ${MIN_LITO_VERSION} is required (found ${lito_version})."
                return 1
        else
                info "lito $lito_version detected."
        fi
}

setup_build_env() {
        # Only meaningful with rustup; harmless to skip otherwise.
        if command -v rustup >/dev/null 2>&1; then
                export RUSTUP_TOOLCHAIN=stable
        fi

        # Link against system sqlite and zstd instead of bundled copies.
        export LIBSQLITE3_SYS_USE_PKG_CONFIG=1
        export ZSTD_SYS_USE_PKG_CONFIG=1

        # https://github.com/llvm/llvm-project/issues/121709
        export CXXFLAGS="${CXXFLAGS:-} -U_FORTIFY_SOURCE"
        CXXFLAGS="${CXXFLAGS//-Wp,-D_FORTIFY_SOURCE=3/}"
        CXXFLAGS="${CXXFLAGS//-Wp,-D_FORTIFY_SOURCE=2/}"
        CXXFLAGS="${CXXFLAGS//-D_FORTIFY_SOURCE=3/}"
        CXXFLAGS="${CXXFLAGS//-D_FORTIFY_SOURCE=2/}"

        # --icf=safe is not supported by GNU ld.
        export RUSTFLAGS="${RUSTFLAGS:-} -C link-arg=-fuse-ld=lld"
}

ensure_conda() {
        local arch
        local installer

        if command -v conda >/dev/null 2>&1; then
                CONDA_EXE_PATH=$(command -v conda)
        elif [[ -x "$HOME/miniconda3/bin/conda" ]]; then
                CONDA_EXE_PATH="$HOME/miniconda3/bin/conda"
        fi

        if [[ -n "$CONDA_EXE_PATH" ]]; then
                if [[ "$CONDA_EXE_PATH" == "$HOME"/* ]]; then
                        run_with_spinner "Updating user Conda installation" \
                                "$CONDA_EXE_PATH" update -y -n base conda ||
                                warn "Could not update Conda; continuing with existing installation."
                else
                        info "System-managed Conda detected at $CONDA_EXE_PATH."
                fi
                return 0
        fi

        case "$(uname -m)" in
        x86_64) arch='x86_64' ;;
        aarch64 | arm64) arch='aarch64' ;;
        *)
                warn "No Miniconda build for $(uname -m); skipping Conda."
                return 0
                ;;
        esac

        installer="$WORKDIR/miniconda.sh"

        run_with_spinner "Downloading Miniconda" \
                curl --proto '=https' --tlsv1.2 -fsSL \
                "https://repo.anaconda.com/miniconda/Miniconda3-latest-Linux-${arch}.sh" \
                -o "$installer"

        # Batch mode as the normal user; installs to ~/miniconda3.
        run_with_spinner "Installing Miniconda to ~/miniconda3" \
                bash "$installer" -b -u -p "$HOME/miniconda3"

        CONDA_EXE_PATH="$HOME/miniconda3/bin/conda"
}

# ------------------------------------------------------------
# Preflight checks
# ------------------------------------------------------------

CURRENT_STEP='Preflight checks'

printf '%s\n' \
        "Waywallen (git) installer & updater" \
        "Supported targets: Fedora, Debian/Ubuntu and Arch based Linux with KDE Plasma." \
        "Do not run this script as root."

if ((EUID == 0)); then
        error "Run this script as your normal user, without sudo."
        exit 1
fi

if [[ -r /etc/os-release ]]; then
        # shellcheck disable=SC1091
        source /etc/os-release
else
        warn "/etc/os-release not found; cannot detect the distribution."
fi

DISTRO_FAMILY=$(detect_distro_family)

case "$DISTRO_FAMILY" in
fedora) info "Detected Fedora based distribution (${PRETTY_NAME:-${ID:-unknown}})." ;;
debian) info "Detected Debian/Ubuntu based distribution (${PRETTY_NAME:-${ID:-unknown}})." ;;
arch) info "Detected Arch based distribution (${PRETTY_NAME:-${ID:-unknown}})." ;;
*)
        warn "Unsupported or unrecognised distribution: ${PRETTY_NAME:-${ID:-unknown}}."
        warn "Dependency installation/upgrade will be skipped; install them manually if the build fails."
        ;;
esac

for cmd in bash curl tar git sudo mktemp sed head sort sha256sum; do
        if ! command -v "$cmd" >/dev/null 2>&1; then
                error "Required command not found: $cmd"
                exit 1
        fi
done

if [[ -n "${XDG_CURRENT_DESKTOP:-}" ]] &&
        [[ "${XDG_CURRENT_DESKTOP,,}" != *kde* &&
                "${XDG_CURRENT_DESKTOP,,}" != *plasma* ]]; then
        warn "KDE Plasma was not detected as the current desktop."
        warn "Some desktop integration steps may not work."
fi

if [[ -z "${HOME:-}" || ! -d "$HOME" ]]; then
        error "HOME is unset or does not point to an existing directory."
        exit 1
fi

info "Checking administrative privileges"
sudo -v

# Refresh sudo credentials while lengthy builds are running.
(
        while true; do
                sudo -n -v 2>/dev/null || true
                sleep 50
        done
) &
SUDO_KEEPALIVE_PID=$!

WORKDIR=$(mktemp -d "${TMPDIR:-/tmp}/waywallen-git-install.XXXXXX")
DOWNLOAD_DIR=$(xdg-user-dir DOWNLOAD 2>/dev/null || echo "$HOME/Downloads")

mkdir -p \
        "$HOME/.local/bin" \
        "$HOME/.local/share/applications" \
        "$HOME/.local/share/locale" \
        "$DOWNLOAD_DIR"

export PATH="$HOME/.local/bin:$HOME/.cargo/bin:$PATH"

# ------------------------------------------------------------
# Install / upgrade distribution dependencies
# ------------------------------------------------------------

CURRENT_STEP='Upgrading and installing distribution dependencies'

if ((SKIP_SYSTEM_PACKAGE_UPDATES)); then
        info "Skipping system package updates/installation (--skip-system-package-updates)."
else
        case "$DISTRO_FAMILY" in
        fedora) install_deps_fedora ;;
        debian) install_deps_debian ;;
        arch) install_deps_arch ;;
        *) warn "Skipping dependency installation/upgrade (unknown distribution)." ;;
        esac
fi

# Prefer the versioned LLVM toolchain when it was installed separately.
if [[ -z "$LLVM_BIN_DIR" && -d "/usr/lib/llvm-${LLVM_APT_VERSION}/bin" ]]; then
        LLVM_BIN_DIR="/usr/lib/llvm-${LLVM_APT_VERSION}/bin"
fi
if [[ -n "$LLVM_BIN_DIR" && -d "$LLVM_BIN_DIR" ]]; then
        export PATH="$LLVM_BIN_DIR:$PATH"
fi

run_with_spinner "Configuring Git LFS" git lfs install

upgrade_rust_toolchain

# ------------------------------------------------------------
# Install / upgrade Lito
# ------------------------------------------------------------

CURRENT_STEP='Installing or upgrading Lito'

if command -v lito >/dev/null 2>&1; then
        existing_lito=$(lito --version 2>/dev/null |
                grep -oE '[0-9]+\.[0-9]+\.[0-9]+' | head -n 1 || true)
        info "Existing lito detected (${existing_lito:-unknown}); upgrading to the latest version."
else
        info "Lito not found; installing the latest version."
fi

run_with_spinner "Downloading Lito installer" \
        curl --proto '=https' --tlsv1.2 -fsSL \
        https://lito.litocpp.org/install.sh \
        -o "$WORKDIR/lito-install.sh"

run_with_spinner "Installing/upgrading Lito" \
        bash "$WORKDIR/lito-install.sh"

if ! command -v lito >/dev/null 2>&1; then
        error "Lito was not found on PATH after installation."
        exit 1
fi

CURRENT_STEP='Checking the toolchain'
check_toolchain
setup_build_env

# ------------------------------------------------------------
# Conda (needed by the Open Wallpaper Engine plugin build)
# ------------------------------------------------------------

CURRENT_STEP='Setting up Conda'

ensure_conda

if [[ -n "$CONDA_EXE_PATH" ]]; then
        if ! grep -q 'conda initialize' "$HOME/.bashrc" 2>/dev/null; then
                run_with_spinner "Initializing Conda for the current user" \
                        "$CONDA_EXE_PATH" init bash || true
        else
                info "Conda already initialized in ~/.bashrc, skipping."
        fi
fi

# ------------------------------------------------------------
# Clone and build Waywallen (git)
# ------------------------------------------------------------

CURRENT_STEP='Cloning Waywallen (git)'

WAYWALLEN_SRC="$WORKDIR/waywallen"

run_with_spinner "Cloning Waywallen repository" \
        clone_git_repo https://github.com/waywallen/waywallen.git \
        "$WAYWALLEN_SRC" "$WAYWALLEN_BRANCH"

log_git_revision "waywallen" "$WAYWALLEN_SRC"

cd "$WAYWALLEN_SRC"

CURRENT_STEP='Fetching Waywallen build dependencies'

host_target=$(rustc -vV | sed -n 's/host: //p')
if ! run_with_spinner "Prefetching Cargo dependencies" \
        cargo fetch --target "$host_target"; then
        warn "cargo fetch failed; the build will fetch crates on demand."
fi

run_with_spinner "Fetching Lito dependencies" lito fetch --all-features

CURRENT_STEP='Building Waywallen (git)'

LITO_FLAGS=(--profile "$LITO_PROFILE")
if [[ "$LITO_PROFILE" == 'plain' ]]; then
        LITO_FLAGS+=(--use-env-flags)
fi

run_with_spinner "Building Waywallen ($LITO_PROFILE)" \
        lito build "${LITO_FLAGS[@]}"

CURRENT_STEP='Installing/upgrading Waywallen'

# Unlink any existing binaries first to avoid ETXTBSY if Waywallen is running.
if [[ -f "$HOME/.local/bin/waywallen" ]]; then
        info "Previous Waywallen installation found; upgrading."
        rm -f \
                "$HOME/.local/bin/waywallen" \
                "$HOME/.local/bin/waywallen-ui" \
                "$HOME/.local/bin/waywallen-i18n" \
                "$HOME/.local/bin/waywallen-image-renderer" \
                "$HOME/.local/bin/waywallen-video-renderer" \
                "$HOME/.local/share/icons/hicolor/scalable/apps/org.waywallen.waywallen.svg"
fi

run_with_spinner "Installing Waywallen to ~/.local" \
        lito install --prefix "$HOME/.local" --profile "$LITO_PROFILE" --no-build --force

export QML_IMPORT_PATH="$HOME/.local/lib/qt6/qml:$HOME/.local/lib64/qt6/qml${QML_IMPORT_PATH:+:$QML_IMPORT_PATH}"
export LD_LIBRARY_PATH="$HOME/.local/lib:$HOME/.local/lib64${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"

# ------------------------------------------------------------
# Configure Waywallen desktop entry and launcher
# ------------------------------------------------------------

CURRENT_STEP='Updating Waywallen desktop integration'

DESKTOP_FILE="$HOME/.local/share/applications/org.waywallen.waywallen.desktop"

cat >"$HOME/.local/bin/waywallen-start" <<'EOF'
#!/usr/bin/env bash
set -e

export PATH="$HOME/.local/bin:$HOME/.cargo/bin:$PATH"
export QML_IMPORT_PATH="$HOME/.local/lib/qt6/qml:$HOME/.local/lib64/qt6/qml${QML_IMPORT_PATH:+:$QML_IMPORT_PATH}"
export LD_LIBRARY_PATH="$HOME/.local/lib:$HOME/.local/lib64${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"

exec "$HOME/.local/bin/waywallen" \
    --ui "$HOME/.local/bin/waywallen-ui" \
    --plugin "$HOME/.local/share/waywallen" \
    "$@"
EOF

chmod 755 "$HOME/.local/bin/waywallen-start"

cat >"$DESKTOP_FILE" <<EOF
[Desktop Entry]
Categories=Graphics;Qt;
Comment=Wallpaper Manager for Linux
GenericName=Wallpaper Manager for Linux
Exec=$HOME/.local/bin/waywallen-start
Icon=$HOME/.local/share/icons/hicolor/scalable/apps/org.waywallen.waywallen.svg
Keywords=wallpaper;pipewire;vulkan;
Name=Waywallen
StartupNotify=true
Terminal=false
Type=Application
X-KDE-SubstituteUID=false
EOF

info "Updated $DESKTOP_FILE"

# ------------------------------------------------------------
# Clone and build waywallen-display (git)
# ------------------------------------------------------------

CURRENT_STEP='Cloning waywallen-display (git)'

DISPLAY_SRC="$WORKDIR/waywallen-display"

run_with_spinner "Cloning waywallen-display repository" \
        clone_git_repo https://github.com/waywallen/waywallen-display.git \
        "$DISPLAY_SRC" "$WAYWALLEN_DISPLAY_BRANCH"

log_git_revision "waywallen-display" "$DISPLAY_SRC"

cd "$DISPLAY_SRC"

CURRENT_STEP='Configuring waywallen-display'

run_with_spinner "Configuring waywallen-display with CMake" \
        cmake -S . -B build \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX=/usr

CURRENT_STEP='Compiling waywallen-display'

run_with_spinner "Compiling waywallen-display" \
        cmake --build build --parallel "$(nproc)"

CURRENT_STEP='Installing/upgrading waywallen-display'

run_with_spinner "Installing waywallen-display system-wide" \
        sudo cmake --install build

run_with_spinner "Refreshing system linker cache" sudo ldconfig

# ------------------------------------------------------------
# Build Rust layer-shell component
# ------------------------------------------------------------

CURRENT_STEP='Compiling the Rust layer-shell component'

if ! run_with_spinner "Prefetching layer-shell Cargo dependencies" \
        cargo fetch --target "$host_target"; then
        warn "cargo fetch failed; the build will fetch crates on demand."
fi

run_with_spinner "Compiling waywallen-layer-shell" \
        cargo build --release

if [[ ! -f target/release/waywallen-layer-shell ]]; then
        error "The layer-shell executable was not produced."
        exit 1
fi

rm -f "$HOME/.local/bin/waywallen-layer-shell"
run_with_spinner "Installing waywallen-layer-shell for the current user" \
        install -Dm755 target/release/waywallen-layer-shell \
        "$HOME/.local/bin/waywallen-layer-shell"

# ------------------------------------------------------------
# Compile translations
# ------------------------------------------------------------

CURRENT_STEP='Compiling layer-shell translations'

shopt -s nullglob
po_files=(po/layer-shell/*.po)
shopt -u nullglob

if ((${#po_files[@]} == 0)); then
        warn "No translation files were found in po/layer-shell."
else
        for po in "${po_files[@]}"; do
                lang=$(basename "$po" .po)
                mo_dir="$HOME/.local/share/locale/$lang/LC_MESSAGES"

                mkdir -p "$mo_dir"

                run_with_spinner "Compiling translation: $lang" \
                        msgfmt -o "$mo_dir/waywallen-layer-shell.mo" "$po"
        done
fi

CURRENT_STEP='Building layer-shell translation targets'

run_with_spinner "Building layer-shell translation targets" \
        cmake --build build --target waywallen-layer-shell-translations

# ------------------------------------------------------------
# Configure and build the KDE Plasma extension
# ------------------------------------------------------------

CURRENT_STEP='Configuring the KDE Plasma extension'

run_with_spinner "Configuring the KDE Plasma extension" \
        cmake -S . -B build-kde \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX=/usr \
        -DWAYWALLEN_DISPLAY_PLUGIN_QML=ON \
        -DWAYWALLEN_DISPLAY_WITH_VULKAN=ON

CURRENT_STEP='Compiling the KDE Plasma extension'

run_with_spinner "Compiling the KDE Plasma extension" \
        cmake --build build-kde --parallel "$(nproc)"

CURRENT_STEP='Packaging the KDE Plasma extension'

run_with_spinner "Packaging the KDE Plasma extension" \
        cmake --build build-kde --target package

# Verify the result rather than passing an unexpanded wildcard to kpackagetool6.
shopt -s nullglob
kde_packages=(build-kde/*.zip)
shopt -u nullglob

if ((${#kde_packages[@]} == 0)) || [[ ! -f "${kde_packages[0]}" ]]; then
        error "No Plasma package ZIP was produced."
        error "Check the package filename in build-kde/."
        exit 1
fi

CURRENT_STEP='Installing/upgrading the KDE Plasma package'

if ! command -v kpackagetool6 >/dev/null 2>&1; then
        warn "kpackagetool6 was not found; skipping Plasma wallpaper package install."
        warn "Install it (Debian/Ubuntu: kpackagetool6 or libkf6package-bin, Arch: kpackage)"
        warn "and run: kpackagetool6 --type Plasma/Wallpaper --install ${kde_packages[0]}"
# Upgrade the existing package when already installed; on failure, reinstall.
elif kpackagetool6 --type Plasma/Wallpaper --show org.waywallen.kde \
        >/dev/null 2>&1; then
        info "Existing KDE Plasma integration found; attempting upgrade."

        if run_with_spinner "Upgrading the Plasma wallpaper package" \
                kpackagetool6 --type Plasma/Wallpaper \
                --upgrade "${kde_packages[0]}"; then
                info "KDE Plasma integration upgraded successfully."
        else
                warn "Upgrade failed; removing the existing integration and installing the new package."

                run_with_spinner "Removing existing Plasma wallpaper package" \
                        kpackagetool6 --type Plasma/Wallpaper \
                        -r org.waywallen.kde

                run_with_spinner "Installing the new Plasma wallpaper package" \
                        kpackagetool6 --type Plasma/Wallpaper \
                        --install "${kde_packages[0]}"
        fi
else
        run_with_spinner "Installing the Plasma wallpaper package" \
                kpackagetool6 --type Plasma/Wallpaper \
                --install "${kde_packages[0]}"
fi

CURRENT_STEP='Installing/upgrading the KDE Plasma extension system-wide'

run_with_spinner "Installing the KDE Plasma extension system-wide" \
        sudo cmake --install build-kde

run_with_spinner "Refreshing system linker cache" sudo ldconfig

# ------------------------------------------------------------
# Clone and build Open Wallpaper Engine plugin (git)
# ------------------------------------------------------------

CURRENT_STEP='Cloning Open Wallpaper Engine (git)'

PLUGIN_SRC="$WORKDIR/open-wallpaper-engine"

run_with_spinner "Cloning Open Wallpaper Engine repository" \
        clone_git_repo https://github.com/waywallen/open-wallpaper-engine.git \
        "$PLUGIN_SRC" "$OPEN_WALLPAPER_ENGINE_BRANCH"

log_git_revision "open-wallpaper-engine" "$PLUGIN_SRC"

CURRENT_STEP='Building Open Wallpaper Engine plugin'
export PYTHONNOUSERSITE=1

if [[ -n "$CONDA_EXE_PATH" ]]; then
        # Conda's activation scripts are not safe under 'set -u'.
        set +u
        eval "$("$CONDA_EXE_PATH" shell.bash hook)"
        conda activate base
        set -u
else
        warn "Conda not available; building the plugin with the system Python."
fi

cd "$PLUGIN_SRC"

run_with_spinner "Fetching Open Wallpaper Engine dependencies" \
        lito fetch --all-features

run_with_spinner "Building Open Wallpaper Engine dependencies" \
        lito build --profile release

if [[ ! -d "$PLUGIN_SRC/scripts" ]]; then
        error "Open Wallpaper Engine build scripts directory was not found: $PLUGIN_SRC/scripts"
        exit 1
fi

if [[ ! -f "$PLUGIN_SRC/scripts/build_waywallen_plugin.sh" ]]; then
        error "Build script not found: $PLUGIN_SRC/scripts/build_waywallen_plugin.sh"
        exit 1
fi

cd "$PLUGIN_SRC/scripts"

chmod +x build_waywallen_plugin.sh
run_with_spinner "Building Open Wallpaper Engine plugin" \
        ./build_waywallen_plugin.sh

CURRENT_STEP='Copying Open Wallpaper Engine package'

shopt -s nullglob
plugin_packages=("$PLUGIN_SRC"/dist/org.waywallen.open-wallpaper-engine*.zip)
shopt -u nullglob

if ((${#plugin_packages[@]} == 0)) ||
        [[ ! -f "${plugin_packages[0]}" ]]; then
        error "The plugin build did not produce the expected ZIP package."
        error "Expected: $PLUGIN_SRC/dist/org.waywallen.open-wallpaper-engine*.zip"
        exit 1
fi

PLUGIN_ZIP="$DOWNLOAD_DIR/$(basename "${plugin_packages[0]}")"

# Replace any older plugin archives in Downloads so only the newly built ZIP remains.
shopt -s nullglob
old_plugin_zips=("$DOWNLOAD_DIR"/org.waywallen.open-wallpaper-engine*.zip)
shopt -u nullglob
if ((${#old_plugin_zips[@]} > 0)); then
        rm -f -- "${old_plugin_zips[@]}"
fi

run_with_spinner "Copying plugin package to Downloads" \
        install -Dm644 "${plugin_packages[0]}" "$PLUGIN_ZIP"

# ------------------------------------------------------------
# Restart KDE Plasma when possible
# ------------------------------------------------------------

CURRENT_STEP='Restarting KDE Plasma'

if [[ -n "${DBUS_SESSION_BUS_ADDRESS:-}" ]] &&
        [[ -n "${XDG_RUNTIME_DIR:-}" ]]; then
        if systemctl --user restart plasma-plasmashell.service; then
                info "KDE Plasma shell restarted."
        else
                warn "Could not restart Plasma automatically."
                warn "Log out and back in if the extension does not appear."
        fi
else
        warn "No active desktop session was detected."
        warn "Restart Plasma manually after installation."
fi

# ------------------------------------------------------------
# Finish
# ------------------------------------------------------------

CURRENT_STEP='Finalizing installation/upgrade'

info "Plugin package: $PLUGIN_ZIP"
info "Import the ZIP into Waywallen (or re-import it to update the plugin)."
info "Restart Waywallen or your system if required."

exit 0
