#!/bin/sh
# Install dsk. Works from a checkout (./install.sh) or straight from a link:
#
#   curl -fsSL https://raw.githubusercontent.com/ralphvw/dsk/main/install.sh | sh
#
# Builds with Meson, installing missing build dependencies with the system
# package manager when needed. Safe to rerun.
set -eu

repo=${DSK_REPO:-ralphvw/dsk}
ref=${DSK_REF:-}
prefix=${PREFIX:-"$HOME/.local"}
with_deps=1
start=0
builddir=build-release
tmpdir=

usage() {
    cat <<'EOF'
usage: install.sh [options] [prefix]

Installs dsk under PREFIX/bin (default: $PREFIX or ~/.local).

options:
  --prefix DIR    where to install (same as giving DIR)
  --no-deps       don't install missing build dependencies; just report them
  --run           start dsk once it is installed
  -h, --help      show this help

environment:
  PREFIX            default install prefix
  DSK_REF           branch, tag or commit to install (default: latest release,
                    or main if there are no releases yet)
  DSK_TARBALL_URL   download this source tarball instead of from GitHub
  GITHUB_TOKEN      optional GitHub token for API rate limits (also GH_TOKEN)
EOF
}

say() { printf 'dsk install: %s\n' "$*" >&2; }
die() { say "$*"; exit 1; }
have() { command -v "$1" >/dev/null 2>&1; }

cleanup() {
    if [ -n "${tmpdir:-}" ]; then rm -rf "$tmpdir"; fi
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP

tmpdir=$(mktemp -d "${TMPDIR:-/tmp}/dsk-install.XXXXXX")

while [ $# -gt 0 ]; do
    case $1 in
    -h | --help)
        usage
        exit 0
        ;;
    --no-deps) with_deps=0 ;;
    --run) start=1 ;;
    --prefix)
        [ $# -ge 2 ] || die "--prefix needs a directory"
        prefix=$2
        shift
        ;;
    --prefix=*) prefix=${1#--prefix=} ;;
    --)
        shift
        [ $# -eq 0 ] || prefix=$1
        break
        ;;
    -*) die "unknown option: $1 (try --help)" ;;
    *) prefix=$1 ;;
    esac
    shift
done

case $prefix in
/*) ;;
*) prefix="$PWD/$prefix" ;;
esac
case $prefix in
/) ;;
*/) prefix=${prefix%/} ;;
esac

# ---- dependency helpers ---------------------------------------------------

find_cc() {
    for c in cc gcc clang; do
        if have "$c"; then return 0; fi
    done
    return 1
}

meson_ok() {
    have meson || return 1
    v=$(meson --version 2>/dev/null) || return 1
    major=${v%%.*}
    rest=${v#*.}
    minor=${rest%%.*}
    case "$major$minor" in
    '' | *[!0-9]*) return 1 ;;
    esac
    [ "$major" -gt 1 ] || { [ "$major" -eq 1 ] && [ "$minor" -ge 3 ]; }
}

# Meson resolves libcurl through pkg-config (or cmake), never curl-config.
libcurl_ok() {
    have pkg-config && pkg-config --exists 'libcurl >= 7.66' 2>/dev/null
}

python_venv_ok() {
    have python3 && python3 -c 'import venv, ensurepip' >/dev/null 2>&1
}

root() {
    if [ "$(id -u)" -eq 0 ]; then
        "$@" </dev/null
    elif have sudo; then
        sudo "$@" </dev/null
    else
        die "installing packages needs root; rerun as root or with sudo"
    fi
}

brew_install() {
    env HOMEBREW_NO_AUTO_UPDATE=1 HOMEBREW_NO_INSTALL_CLEANUP=1 brew install "$@"
}

check_needs() {
    need_cc=0
    need_curl=0
    need_python=0
    need_venv_pkg=0
    find_cc || need_cc=1
    libcurl_ok || need_curl=1
    if ! meson_ok || ! have ninja; then
        if ! have python3; then
            need_python=1
        elif ! python_venv_ok; then
            need_venv_pkg=1
        fi
    fi
}

system_missing() {
    [ "$need_cc" = 1 ] || [ "$need_curl" = 1 ] || [ "$need_python" = 1 ] || [ "$need_venv_pkg" = 1 ]
}

describe_needs() {
    list=
    if [ "$need_cc" = 1 ]; then list="${list:+$list, }a C compiler"; fi
    if [ "$need_curl" = 1 ]; then list="${list:+$list, }pkg-config with libcurl >= 7.66"; fi
    if [ "$need_python" = 1 ]; then list="${list:+$list, }python3"; fi
    if [ "$need_venv_pkg" = 1 ]; then list="${list:+$list, }python3 with venv"; fi
    printf '%s' "$list"
}

# ---- installing dependencies ----------------------------------------------

install_deps() {
    case $(uname -s) in
    Darwin) install_deps_macos ;;
    Linux) install_deps_linux ;;
    *) die "unsupported platform $(uname -s): dsk builds on macOS and Linux" ;;
    esac
}

install_deps_linux() {
    os_id=$(sed -n 's/^ID=//p' /etc/os-release 2>/dev/null | tr -d '"')
    os_like=$(sed -n 's/^ID_LIKE=//p' /etc/os-release 2>/dev/null | tr -d '"')
    case " $os_id $os_like " in
    *' debian '* | *' ubuntu '*) install_deps_apt ;;
    *' fedora '* | *' rhel '* | *' centos '* | *' rocky '* | *' almalinux '*) install_deps_dnf ;;
    *' arch '*) install_deps_pacman ;;
    *' suse '* | *' sles '*) install_deps_zypper ;;
    *' alpine '*) install_deps_apk ;;
    *) die "unsupported Linux distribution ($os_id); install the build dependencies yourself" ;;
    esac
}

install_deps_apt() {
    pkgs=
    if [ "$need_cc" = 1 ]; then pkgs="$pkgs build-essential"; fi
    if [ "$need_curl" = 1 ]; then
        if ! have pkg-config; then pkgs="$pkgs pkg-config"; fi
        pkgs="$pkgs libcurl4-openssl-dev"
    fi
    if [ "$need_python" = 1 ] || [ "$need_venv_pkg" = 1 ]; then
        pkgs="$pkgs python3 python3-venv"
    fi
    say "installing:$pkgs"
    root env DEBIAN_FRONTEND=noninteractive apt-get update -qq || die "apt-get update failed"
    root env DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends $pkgs ||
        die "apt-get install failed"
}

install_deps_dnf() {
    pkgs=
    if [ "$need_cc" = 1 ]; then pkgs="$pkgs gcc"; fi
    if [ "$need_curl" = 1 ]; then
        if ! have pkg-config; then pkgs="$pkgs pkgconf-pkg-config"; fi
        pkgs="$pkgs libcurl-devel"
    fi
    if [ "$need_python" = 1 ] || [ "$need_venv_pkg" = 1 ]; then
        pkgs="$pkgs python3 python3-pip"
    fi
    say "installing:$pkgs"
    if have dnf; then
        root dnf install -y $pkgs || die "dnf install failed"
    else
        root yum install -y $pkgs || die "yum install failed"
    fi
}

install_deps_pacman() {
    pkgs=
    if [ "$need_cc" = 1 ]; then pkgs="$pkgs gcc"; fi
    if [ "$need_curl" = 1 ]; then
        if ! have pkg-config; then pkgs="$pkgs pkgconf"; fi
        pkgs="$pkgs curl"
    fi
    if [ "$need_python" = 1 ] || [ "$need_venv_pkg" = 1 ]; then
        pkgs="$pkgs python"
    fi
    say "installing:$pkgs"
    root pacman -Sy --needed --noconfirm $pkgs || die "pacman failed"
}

install_deps_zypper() {
    pkgs=
    if [ "$need_cc" = 1 ]; then pkgs="$pkgs gcc"; fi
    if [ "$need_curl" = 1 ]; then
        if ! have pkg-config; then pkgs="$pkgs pkg-config"; fi
        pkgs="$pkgs libcurl-devel"
    fi
    if [ "$need_python" = 1 ] || [ "$need_venv_pkg" = 1 ]; then
        pkgs="$pkgs python3 python3-pip"
    fi
    say "installing:$pkgs"
    root zypper --non-interactive install --no-recommends $pkgs || die "zypper install failed"
}

install_deps_apk() {
    pkgs=
    if [ "$need_cc" = 1 ]; then pkgs="$pkgs build-base"; fi
    if [ "$need_curl" = 1 ]; then
        if ! have pkg-config; then pkgs="$pkgs pkgconf"; fi
        pkgs="$pkgs curl-dev"
    fi
    if [ "$need_python" = 1 ] || [ "$need_venv_pkg" = 1 ]; then
        pkgs="$pkgs python3 py3-pip"
    fi
    say "installing:$pkgs"
    root apk add --no-cache $pkgs || die "apk add failed"
}

install_deps_macos() {
    if ! xcode-select -p >/dev/null 2>&1; then
        say "starting the Xcode Command Line Tools installer"
        xcode-select --install >/dev/null 2>&1 || true
        die "finish installing the Command Line Tools, then run this again"
    fi
    if [ "$need_cc" = 1 ]; then
        die "no C compiler found in PATH (install the Xcode Command Line Tools)"
    fi
    have brew || die "missing build dependencies and Homebrew isn't installed; install it from https://brew.sh and rerun"
    pkgs=
    if [ "$need_curl" = 1 ] && ! have pkg-config; then pkgs="$pkgs pkg-config"; fi
    if [ "$need_python" = 1 ] || [ "$need_venv_pkg" = 1 ]; then pkgs="$pkgs python"; fi
    if [ -n "$pkgs" ]; then
        say "installing with Homebrew:$pkgs"
        brew_install $pkgs || die "brew install failed"
    fi
    if [ "$need_curl" = 1 ] && ! libcurl_ok; then
        say "installing with Homebrew: curl"
        brew_install curl || die "brew install curl failed"
        curl_prefix=$(brew --prefix curl 2>/dev/null || true)
        if [ -n "$curl_prefix" ] && [ -d "$curl_prefix/lib/pkgconfig" ]; then
            PKG_CONFIG_PATH="$curl_prefix/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
            export PKG_CONFIG_PATH
        fi
    fi
}

# Meson >= 1.3 and ninja come from a throwaway venv when the system lacks them,
# which works the same on every distro.
ensure_meson() {
    if meson_ok && have ninja; then return 0; fi
    if have meson; then
        say "meson $(meson --version) is older than 1.3; getting a newer one"
    else
        say "meson and ninja are missing; installing them in a temporary environment"
    fi
    venv="$tmpdir/venv"
    python3 -m venv "$venv" || die "couldn't create a Python virtual environment"
    "$venv/bin/python" -m pip install --quiet --disable-pip-version-check 'meson>=1.3' ninja ||
        die "couldn't install meson and ninja with pip"
    PATH="$venv/bin:$PATH"
    export PATH
    meson_ok && have ninja || die "meson and ninja still aren't available"
}

# ---- fetch sources --------------------------------------------------------

download() {
    token=${GITHUB_TOKEN:-${GH_TOKEN:-}}
    if have curl; then
        if [ -n "$token" ]; then
            curl -fsSL --location-trusted -H "Authorization: Bearer $token" -o "$2" "$1"
        else
            curl -fsSL -o "$2" "$1"
        fi
    elif have wget; then
        if [ -n "$token" ]; then
            wget -q --header="Authorization: Bearer $token" -O "$2" "$1"
        else
            wget -q -O "$2" "$1"
        fi
    else
        die "curl or wget is needed to download dsk"
    fi
}

# The latest published release tag, empty when there are none (or the repo is
# unreachable). Uses the API; a GITHUB_TOKEN raises its rate limit.
latest_release() {
    token=${GITHUB_TOKEN:-${GH_TOKEN:-}}
    api="https://api.github.com/repos/$repo/releases/latest"
    if have curl; then
        if [ -n "$token" ]; then
            body=$(curl -fsSL -H "Authorization: Bearer $token" \
                -H "Accept: application/vnd.github+json" "$api" 2>/dev/null) || return 1
        else
            body=$(curl -fsSL -H "Accept: application/vnd.github+json" "$api" 2>/dev/null) || return 1
        fi
    elif have wget; then
        if [ -n "$token" ]; then
            body=$(wget -q -O - --header="Authorization: Bearer $token" \
                --header="Accept: application/vnd.github+json" "$api" 2>/dev/null) || return 1
        else
            body=$(wget -q -O - --header="Accept: application/vnd.github+json" "$api" 2>/dev/null) ||
                return 1
        fi
    else
        return 1
    fi
    tag=$(printf '%s' "$body" | sed -n 's/.*"tag_name"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' |
        head -n 1)
    [ -n "$tag" ] || return 1
    printf '%s' "$tag"
}

self_dir=
if [ -f "$0" ]; then
    self_dir=$(CDPATH= cd "$(dirname "$0")" && pwd)
fi
if [ -n "$self_dir" ] && [ -f "$self_dir/meson.build" ] && [ -f "$self_dir/src/main.c" ]; then
    src_dir=$self_dir
else
    if [ -n "${DSK_TARBALL_URL:-}" ]; then
        url=$DSK_TARBALL_URL
    else
        if [ -z "$ref" ]; then
            latest=$(latest_release || true)
            if [ -n "$latest" ]; then
                ref=$latest
                say "latest release: $ref"
            else
                ref=main
            fi
        fi
        url="https://github.com/$repo/archive/$ref.tar.gz"
    fi
    say "downloading $url"
    tar_file="$tmpdir/dsk.tar.gz"
    src_dir="$tmpdir/src"
    mkdir -p "$src_dir"
    if ! download "$url" "$tar_file"; then
        die "couldn't download $url (set GITHUB_TOKEN if GitHub rate-limits the request)"
    fi
    tar -xzf "$tar_file" -C "$src_dir" --strip-components=1 ||
        die "couldn't unpack $url"
    if [ ! -f "$src_dir/meson.build" ]; then
        die "the downloaded archive doesn't look like dsk"
    fi
fi

# ---- dependencies and build -----------------------------------------------

check_needs
if system_missing; then
    if [ "$with_deps" = 0 ]; then
        die "missing build dependencies ($(describe_needs)); rerun without --no-deps"
    fi
    install_deps
    check_needs
    if system_missing; then
        die "still missing: $(describe_needs)"
    fi
fi
ensure_meson

cd "$src_dir"
if [ -f "$builddir/build.ninja" ]; then
    meson setup --reconfigure "$builddir" --buildtype=release --prefix "$prefix"
else
    meson setup "$builddir" --buildtype=release --prefix "$prefix"
fi
meson compile -C "$builddir"
meson install -C "$builddir"

version=$("$prefix/bin/dsk" --version 2>/dev/null || true)
if [ -n "$version" ]; then
    say "installed $version to $prefix/bin"
else
    say "installed to $prefix/bin"
fi

case ":$PATH:" in
*":$prefix/bin:"*) ;;
*)
    echo "add $prefix/bin to your PATH:" >&2
    echo "  export PATH=\"$prefix/bin:\$PATH\"" >&2
    ;;
esac

if [ "$start" = 1 ]; then
    "$prefix/bin/dsk" </dev/tty
fi
