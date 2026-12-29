#!/usr/bin/env bash
# generate_test_library.sh - Generate a complex test music library

set -e

OUTPUT_DIR="${1:-./test_music_lib}"
AOBUS="${2:-}"

if ! command -v ffmpeg >/dev/null; then
    echo 'ffmpeg is required but was not found on PATH.' >&2
    exit 127
fi

if [[ -z $AOBUS ]]; then
    PROJECT_DIR="$(CDPATH= cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)"
    AOBUS="$PROJECT_DIR/bazel-bin/frontend/cli/aobus"
    if [[ ! -x $AOBUS ]]; then
        AOBUS=aobus
    fi
fi
if ! command -v -- "$AOBUS" >/dev/null; then
    printf 'Aobus executable not found: %s (pass its path as the second argument).\n' "$AOBUS" >&2
    exit 127
fi

OUTPUT_ROOT="$OUTPUT_DIR"
if [[ $OUTPUT_ROOT != /* ]]; then
    OUTPUT_ROOT="$PWD/$OUTPUT_ROOT"
fi
mkdir -p -- "$OUTPUT_ROOT"

TRACKS=()
generate_track() {
    local path=$1 input=$2 status
    shift 2
    ffmpeg -hide_banner -loglevel error -nostdin -xerror -y -f lavfi -i "$input" "$@" "$path" || {
        status=$?
        printf 'ffmpeg failed to encode %s (exit status %s).\n' "$path" "$status" >&2
        return "$status"
    }
    TRACKS+=("$path")
}

echo "Generating complex test music library in $OUTPUT_DIR..."

# Generate FLAC files - Rock genre
for i in 1 2 3; do
    generate_track "$OUTPUT_ROOT/rock_$i.flac" "sine=frequency=$((440+i*50)):duration=2" \
        -c:a flac \
        -metadata title="Rock Song $i" \
        -metadata artist="The Rockers" \
        -metadata album="Rock Album $i" \
        -metadata date="202$i" \
        -metadata track="$i" \
        -metadata genre="Rock"
done

# Generate M4A files - Jazz genre
for i in 1 2 3; do
    generate_track "$OUTPUT_ROOT/jazz_$i.m4a" "sine=frequency=$((520+i*50)):duration=2" \
        -c:a aac \
        -metadata title="Jazz Tune $i" \
        -metadata artist="Jazz Cats" \
        -metadata album="Jazz Collection" \
        -metadata date="201$i" \
        -metadata track="$i" \
        -metadata genre="Jazz"
done

# Generate MP3 files - Classical genre
for i in 1 2 3; do
    generate_track "$OUTPUT_ROOT/classical_$i.mp3" "sine=frequency=$((300+i*30)):duration=2" \
        -c:a libmp3lame -b:a 128k \
        -metadata title="Classical Piece $i" \
        -metadata artist="Classical Beats" \
        -metadata album="Symphony $i" \
        -metadata date="202$i" \
        -metadata track="$i" \
        -metadata genre="Classical"
done

# Generate more diverse tracks - Electronic
for i in 1 2; do
    generate_track "$OUTPUT_ROOT/electronic_$i.flac" "sine=frequency=$((660+i*70)):duration=1" \
        -c:a flac \
        -metadata title="Electronic Track $i" \
        -metadata artist="Synth Masters" \
        -metadata album="Electronic Dreams" \
        -metadata date="2022" \
        -metadata track="$i" \
        -metadata genre="Electronic"
done

# Generate Pop tracks
for i in 1 2; do
    generate_track "$OUTPUT_ROOT/pop_$i.flac" "sine=frequency=$((800+i*100)):duration=1" \
        -c:a flac \
        -metadata title="Pop Hit $i" \
        -metadata artist="Pop Stars" \
        -metadata album="Summer Hits" \
        -metadata date="2023" \
        -metadata track="$i" \
        -metadata genre="Pop"
done

echo "Generated audio files:"
ls -la -- "${TRACKS[@]}"

echo ""
echo "Running aobus init..."
"$AOBUS" init --root "$OUTPUT_ROOT" || {
    status=$?
    printf 'Aobus initialization failed for %s (exit status %s).\n' "$OUTPUT_ROOT" "$status" >&2
    exit "$status"
}

echo "Running aobus scan..."
"$AOBUS" scan --root "$OUTPUT_ROOT" || {
    status=$?
    printf 'Aobus scan failed for %s (exit status %s).\n' "$OUTPUT_ROOT" "$status" >&2
    exit "$status"
}

echo ""
echo "Done! Test library created at $OUTPUT_DIR"
echo "Generated audio files: ${#TRACKS[@]}"
