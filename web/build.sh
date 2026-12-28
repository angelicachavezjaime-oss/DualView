#!/bin/sh
# Rebuilds public/dualview.wasm. Needs clang and lld. The built file is committed, so Vercel has nothing to build.
set -e
cd "$(dirname "$0")"
clang --target=wasm32 -O2 -std=gnu11 -nostdlib -ffreestanding -fno-builtin -Iwasm/include -Wl,--no-entry -Wl,--strip-all -Wl,-z,stack-size=65536 \
  -o public/dualview.wasm wasm/glue.c ../core/dv_wire.c ../core/dv_view.c ../core/vendor/monocypher.c
ls -l public/dualview.wasm
