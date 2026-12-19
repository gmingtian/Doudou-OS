#!/usr/bin/env bash
# Run after the first ESP-IDF build, with a host C compiler and ffmpeg (libmp3lame).
set -eu
cd "$(dirname "$0")/.."
inc=managed_components/espressif__esp_audio_codec/include
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
flags=(-O2 -std=gnu17 -Isrc -I"$inc" -I"$inc/decoder" -I"$inc/decoder/impl" '-DMP3_CACHE_DIR="tf/seek"')
cc=${CC:-cc}
"$cc" "${flags[@]}" -Dfread=counted_read -Dfwrite=counted_write -Dmalloc=limited_malloc -Drealloc=limited_realloc \
    -c src/track.c -o "$tmp/track.o"
"$cc" "${flags[@]}" tests/audio_seek.c src/wav.c "$tmp/track.o" -lm -o "$tmp/test"
ffmpeg -v error -nostdin -f lavfi -i "anoisesrc=r=44100:d=141:amplitude=0.5:seed=191" \
    -ac 2 -codec:a libmp3lame -b:a 128k -write_xing 1 "$tmp/info.mp3" \
    -ar 48000 -codec:a libmp3lame -q:a 4 -write_xing 0 "$tmp/vbr.mp3"
for file in "$tmp"/*.mp3; do
    mkdir "$file.test"
    (cd "$file.test" && "$tmp/test" "$file")
done
