#!/bin/sh
# Builds the native service for the Creator 5, static, with Zig:  pip install ziglang==0.17.1
set -eu
cd "$(dirname -- "$0")"
build() {
    echo "$3"
    python3 -m ziglang cc -target "$1" -mcpu="$2" -Os -std=gnu99 -static -s -Wl,--gc-sections -ffunction-sections \
        -fdata-sections -pthread -o "scripts/$3" src/notifier.c src/json.c src/util.c src/macros.c src/happyscreen.c src/happypage.c -lcrypt
}
build mipsel-linux-musleabihf mips32r2+nan2008+fp64 oc-notifier        # Creator 5
