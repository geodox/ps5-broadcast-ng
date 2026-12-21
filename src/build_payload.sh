#!/usr/bin/env bash
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
OUT="$ROOT/out"
PREFIX="${DAVE_PREFIX:-$HOME/dave-ps5-test/prefix}"
BUILD="/tmp/ps5-broadcast-ng-build"

rm -rf "$BUILD"
mkdir -p "$OUT" "$BUILD"

export PS5_PAYLOAD_SDK="${PS5_PAYLOAD_SDK:-$HOME/ps5-payload-sdk}"
export LLVM_CONFIG="${LLVM_CONFIG:-$HOME/bin/llvm-config}"
export PATH="$PS5_PAYLOAD_SDK/bin:$PATH"

CC="$PS5_PAYLOAD_SDK/bin/prospero-clang"
CXX="$PS5_PAYLOAD_SDK/bin/prospero-clang++"

# Load optional gitignored local build credentials (.env.local) if present
if [ -f "$ROOT/.env.local" ]; then
    # shellcheck disable=SC1091
    source "$ROOT/.env.local"
fi

GIT_SHA="$(git -C "$ROOT" rev-parse --short HEAD 2>/dev/null || echo dev)"
CFLAGS="-Wall -Wextra -O2 -DBNG_GIT_SHA=\"$GIT_SHA\" -I$HERE -I$PREFIX/include"
if [ -n "${BNG_YT_CLIENT_ID:-}" ]; then
    CFLAGS="$CFLAGS -DBNG_DEFAULT_YT_CLIENT_ID=\"$BNG_YT_CLIENT_ID\""
fi
if [ -n "${BNG_YT_CLIENT_SECRET:-}" ]; then
    CFLAGS="$CFLAGS -DBNG_DEFAULT_YT_CLIENT_SECRET=\"$BNG_YT_CLIENT_SECRET\""
fi
if [ -n "${BNG_FB_APP_ID:-}" ]; then
    CFLAGS="$CFLAGS -DBNG_DEFAULT_FB_APP_ID=\"$BNG_FB_APP_ID\""
fi
if [ -n "${BNG_FB_CLIENT_TOKEN:-}" ]; then
    CFLAGS="$CFLAGS -DBNG_DEFAULT_FB_CLIENT_TOKEN=\"$BNG_FB_CLIENT_TOKEN\""
fi

# Rebuild hermes_cave -> src/caves_embed.h first
bash "$ROOT/caves/build_caves.sh"

OBJS=()
for f in main kmem_lock libressl_dyn https_client stream_log mic_cap stream_avcap rtmp_pub vault bng_config twitch_helix youtube_api facebook_api chat_client broadcast web_ui hermes_ui; do
    "$CC" $CFLAGS -c "$HERE/$f.c" -o "$BUILD/$f.o"
    OBJS+=("$BUILD/$f.o")
done

# Route every SDK kernel read/write entry point through kmem_lock.c (see kmem_lock.h).
KMEM_WRAP=""
for s in mdbg_copyout kernel_proc_copyin kernel_get_vmem_protection kernel_set_vmem_protection \
         kernel_mprotect kernel_dynlib_handle kernel_dynlib_resolve kernel_dynlib_mapbase_addr \
         kernel_get_fw_version kernel_get_ucred_authid kernel_set_ucred_authid \
         kernel_get_ucred_caps kernel_set_ucred_caps; do
    KMEM_WRAP="$KMEM_WRAP -Wl,--wrap=$s"
done

"$CXX" "${OBJS[@]}" $KMEM_WRAP \
    "$PREFIX/lib/libopus.a" \
    "$PREFIX/lib/libfdk-aac.a" \
    -lpthread -lkernel_sys \
    -o "$OUT/ps5-broadcast-ng.elf"

strip --strip-debug "$OUT/ps5-broadcast-ng.elf"
echo "OK -> out/ps5-broadcast-ng.elf ($(stat -c %s "$OUT/ps5-broadcast-ng.elf") bytes)"
