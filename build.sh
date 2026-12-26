#!/bin/sh
# Builds the native service for the Creator 5 and for the SBCs, static, with Zig:  pip install ziglang==0.17.1
set -eu
cd "$(dirname -- "$0")"
build() {
    echo "$3"
    python3 -m ziglang cc -target "$1" -mcpu="$2" -Os -std=gnu99 -static -s -Wl,--gc-sections -ffunction-sections \
        -fdata-sections -pthread -o "scripts/$3" src/notifier.c src/json.c src/util.c src/macros.c -lcrypt
}
build mipsel-linux-musleabihf mips32r2+nan2008+fp64 oc-notifier        # Creator 5
build aarch64-linux-musl baseline oc-notifier-aarch64                  # 64 bit SBC
build arm-linux-musleabihf arm1176jzf_s oc-notifier-arm                # 32 bit SBC
build x86_64-linux-musl baseline oc-notifier-x86_64                    # PC
