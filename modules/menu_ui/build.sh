#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
MODULE_DIR="$ROOT/modules/menu_ui"
BUILD_DIR="$ROOT/build"
SYSROOT="${PILOT_A6700_SYSROOT:-/home/cameraemu/.cache/a6700-kernel-20230712/a6700-original-boot/pilot-merged-root-test}"
CC="${AARCH64_CC:-aarch64-linux-gnu-gcc-11}"
MODEL="${PILOT_MODEL:-a6700}"
if [ "$MODEL" = "fx30" ]; then
    MODEL_MACRO="PILOT_MODEL_FX30"
    SRC_FILE="$MODULE_DIR/pilot_menu_ui_fx30.c"
    DEFAULT_OUT="$BUILD_DIR/pilot_menu_ui_fx30.so"
elif [ "$MODEL" = "a7c2" ]; then
    MODEL_MACRO="PILOT_MODEL_A7C2"
    SRC_FILE="$MODULE_DIR/pilot_menu_ui.c"
    DEFAULT_OUT="$BUILD_DIR/pilot_menu_ui_a7c2.so"
else
    MODEL_MACRO="PILOT_MODEL_A6700"
    SRC_FILE="$MODULE_DIR/pilot_menu_ui.c"
    DEFAULT_OUT="$BUILD_DIR/pilot_menu_ui.so"
fi
OUT="${1:-$DEFAULT_OUT}"

TMP="$(mktemp -d /tmp/pilot-menu-ui.XXXXXX)"
trap 'rm -rf "$TMP"' EXIT

mkdir -p "$(dirname "$OUT")"
"$CC" -std=c11 -O2 -march=armv8-a -mno-outline-atomics \
    -fno-stack-protector -fPIC -fvisibility=hidden -Wall -Wextra -Werror \
    -D"$MODEL_MACRO" \
    -I "$ROOT/patch" -I "$MODULE_DIR" -c "$SRC_FILE" \
    -o "$TMP/pilot_menu_ui.o"

"$CC" -shared -nostdlib -Wl,-soname,pilot_menu_ui.so \
    -Wl,--no-undefined -Wl,--no-as-needed -Wl,--build-id=none \
    -L"$SYSROOT/lib" -o "$OUT" "$TMP/pilot_menu_ui.o" \
    -l:libpthread.so.0 -l:libdl.so.2 -l:libc.so.6 -lgcc

ELF_HEADER="$(readelf -h "$OUT")"
ELF_DYNAMIC="$(readelf -d "$OUT")"
ELF_SYMBOLS="$(readelf -sW "$OUT")"
grep -q AArch64 <<<"$ELF_HEADER"
grep -q '(NEEDED)' <<<"$ELF_DYNAMIC"
if grep -q '(TEXTREL)' <<<"$ELF_DYNAMIC"; then
    echo "text relocation found in pilot_menu_ui.so" >&2
    exit 1
fi
grep -q 'pilot_module_init' <<<"$ELF_SYMBOLS"
sha256sum "$OUT"
stat -c '%n %s bytes' "$OUT"
