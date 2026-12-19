#!/usr/bin/env bash
set -euo pipefail

if [[ $# != 3 ]]; then
    echo "Usage: $0 <upstream.clap> <native.clap> <output-directory>" >&2
    exit 2
fi

upstream=$1
candidate=$2
output=$3
mkdir -p "$output"

render() {
    pulp audio render --plugin "$1" --format clap --out "$2" \
        --duration-frames 48000 --sample-rate 48000 --block 128 \
        --input-signal 'noise:1234' --wav-format float32 \
        --param 1368695258=0.375@8192 --param 3452570371=0.625@16384
}

render "$upstream" "$output/upstream-levels.wav"
render "$candidate" "$output/native-levels.wav"
pulp audio validate compare "$output/upstream-levels.wav" "$output/native-levels.wav" \
    --mode null --tolerance -95
