#!/bin/sh
# Configure, build and install dsk. Safe to rerun: changed sources are
# rebuilt and the installed binary is updated.
set -eu

cd "$(dirname "$0")"

case "${1:-}" in
-h | --help)
    echo "usage: $0 [prefix]"
    echo "Installs dsk under PREFIX/bin (default: \$PREFIX or \$HOME/.local)."
    exit 0
    ;;
esac

prefix=${1:-${PREFIX:-"$HOME/.local"}}
builddir=build-release

if ! command -v meson >/dev/null 2>&1; then
    echo "install.sh: meson is required (e.g. python3 -m pip install meson ninja)" >&2
    exit 1
fi

if [ -f "$builddir/build.ninja" ]; then
    meson setup --reconfigure "$builddir" --buildtype=release --prefix "$prefix"
else
    meson setup "$builddir" --buildtype=release --prefix "$prefix"
fi
meson compile -C "$builddir"
meson install -C "$builddir"

case ":$PATH:" in
*":$prefix/bin:"*) ;;
*)
    echo "add $prefix/bin to your PATH:" >&2
    echo "  export PATH=\"$prefix/bin:\$PATH\"" >&2
    ;;
esac
