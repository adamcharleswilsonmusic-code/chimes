#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Run from the project root: tests/run.sh [current.fwsc [previous.fwsc]]
set -eu
cd "$(dirname "$0")/.."
current=${1:-build/chimes-1.4.12.fwsc}
previous=${2:-}
if [ "$#" -gt 2 ] || [ ! -f "$current" ]; then
    echo "Usage: tests/run.sh [current.fwsc [previous.fwsc]]. Build with ./build.sh first, or supply a package." >&2
    exit 2
fi
if [ -n "$previous" ] && [ ! -f "$previous" ]; then
    echo "Previous package missing: $previous" >&2
    exit 2
fi

cc=${CC:-cc}
out=$(mktemp -d "${TMPDIR:-/tmp}/chimes-tests.XXXXXX")
trap 'rm -rf "$out"' EXIT
trap 'exit 1' HUP INT TERM
compile() {
    name=$1
    shift
    "$cc" -std=c11 -O2 -ffp-contract=off "tests/${name}_test.c" "$@" -lm -o "$out/$name"
}
audio=firmware/src/dsp/cherry_audio.c
fx=firmware/src/dsp/cherry_fx.c
bank=firmware/src/dsp/pearled_bank.S
for name in cherry_audio range noise sound_palette scene_hue; do
    compile "$name" "$audio" "$fx" "$bank"
    "$out/$name"
done
compile pearled -DCHIME_ONLY "$fx" "$bank"
"$out/pearled"
compile wind_chimes -DCHIME_ONLY "$audio" "$fx" "$bank"
"$out/wind_chimes"
compile wind_dynamics -DCHIME_ONLY "$audio" "$fx" "$bank"
"$out/wind_dynamics"
compile wind_brush -DCHIME_ONLY "$fx" "$bank"
"$out/wind_brush"
compile wind_memory -DCHIME_ONLY "$fx" "$bank"
"$out/wind_memory"
compile cherry_fx "$fx"
"$out/cherry_fx"
compile horizon
"$out/horizon"
compile panel -DCHIME_ONLY "$audio" "$fx" "$bank" firmware/src/app/cherry_scene.c
"$out/panel"
compile ota
"$out/ota" "$current"
compile ldr
if [ -n "$previous" ]; then
    "$out/ldr" "$previous" "$current"
else
    "$out/ldr" "$current"
fi
echo "All fifteen Chimes host test suites passed."
