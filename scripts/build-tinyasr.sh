#!/usr/bin/env bash
# Builds TinyASR (small speech recognition for the Transcript tab, Apache-2.0),
# which runs on the processor alone. Without this the editor works, only its
# language packs cannot be used.
#
# Usage: scripts/build-tinyasr.sh [--prefix DIR]
#   --prefix DIR   where it goes (env GCS_TINYASR_DIR, default ./external_libs/tinyasr)
#
# Needs: git, a C compiler, and Rust 1.85 or newer. Without that Rust itself is
#        downloaded into external_libs/tinyasr-build, used from there, and not
#        installed (200 MB).
# Result: DIR/libtinyasr.so + LICENSE
set -euo pipefail

COMMIT=c2e03f26442ab2e4b9e14c3919a85eede2f86d84
RUST=rust-1.101.0-x86_64-unknown-linux-gnu
RUST_SHA=1ca5a637c974ee38f38baf6d2bc697d87dc9c221579982d00b44a179f67a8858
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PREFIX="${GCS_TINYASR_DIR:-$ROOT/external_libs/tinyasr}"
while [ $# -gt 0 ]; do
    case "$1" in
        --prefix) PREFIX="$2"; shift 2;;
        *) sed -n '2,13p' "$0"; exit 1;;
    esac
done
for tool in git cc; do
    command -v "$tool" >/dev/null || { echo "FAIL: $tool is not installed." >&2; exit 1; }
done

WORK="$ROOT/external_libs/tinyasr-build"
mkdir -p "$WORK"
if [ ! -d "$WORK/src" ]; then
    rm -rf "$WORK/src.new"
    git init -q "$WORK/src.new"
    # (without the models that lie beside the source: they are 1.3 GB)
    git -C "$WORK/src.new" remote add origin https://github.com/dkaraush/tinyasr
    git -C "$WORK/src.new" config remote.origin.promisor true
    git -C "$WORK/src.new" config remote.origin.partialclonefilter blob:none
    git -C "$WORK/src.new" fetch -q --depth 1 --filter=blob:none origin "$COMMIT"
    git -C "$WORK/src.new" sparse-checkout set --no-cone '/src/' '/include/' '/Cargo.toml' '/LICENSE' '/README.md'
    git -C "$WORK/src.new" checkout -q FETCH_HEAD
    mv "$WORK/src.new" "$WORK/src"
fi
if [ "$(git -C "$WORK/src" rev-parse HEAD)" != "$COMMIT" ]; then
    echo "FAIL: $WORK/src is another version of TinyASR - remove that folder and run again." >&2; exit 1
fi

new_enough() { command -v cargo >/dev/null && [ "$(printf '1.85\n%s\n' "$(cargo --version | cut -d' ' -f2)" | sort -V | head -1)" = 1.85 ]; }
if ! new_enough; then
    if [ ! -x "$WORK/rust/bin/cargo" ]; then
        command -v curl >/dev/null || { echo "FAIL: curl is not installed (or install Rust 1.85 or newer)." >&2; exit 1; }
        [ -f "$WORK/$RUST.tar.xz" ] || { curl -fL -o "$WORK/$RUST.part" "https://static.rust-lang.org/dist/$RUST.tar.xz" && mv "$WORK/$RUST.part" "$WORK/$RUST.tar.xz"; }
        echo "$RUST_SHA  $WORK/$RUST.tar.xz" | sha256sum -c --quiet || { rm -f "$WORK/$RUST.tar.xz"; echo "FAIL: the downloaded Rust is damaged, run again." >&2; exit 1; }
        tar -C "$WORK" -xf "$WORK/$RUST.tar.xz"
        "$WORK/$RUST/install.sh" --prefix="$WORK/rust" --components=rustc,cargo,rust-std-x86_64-unknown-linux-gnu --disable-ldconfig >/dev/null
        rm -rf "${WORK:?}/$RUST" "$WORK/$RUST.tar.xz"
    fi
    export PATH="$WORK/rust/bin:$PATH"
fi

(cd "$WORK/src" && CARGO_HOME="$WORK/cargo" CARGO_TARGET_DIR="$WORK/target" cargo rustc --release --offline --lib --features c-api --crate-type cdylib)
mkdir -p "$PREFIX"
cp -f "$WORK/target/release/libtinyasr.so" "$WORK/src/LICENSE" "$PREFIX/"
strip --strip-unneeded "$PREFIX/libtinyasr.so"
echo "=== TinyASR ${COMMIT:0:7}: $PREFIX ($(du -sh "$PREFIX" | cut -f1)) ==="
