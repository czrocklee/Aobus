#!/usr/bin/env python3
"""Generate test audio files with metadata for Aobus testing."""

import os
import shutil
import subprocess
import sys


def main() -> None:
    output_dir = sys.argv[1] if len(sys.argv) > 1 else "./test_music_lib"
    ffmpeg = shutil.which("ffmpeg")
    if ffmpeg is None:
        raise SystemExit("ffmpeg is required but was not found on PATH.")

    os.makedirs(output_dir, exist_ok=True)
    output_dir = os.path.realpath(output_dir, strict=True)
    codecs = {".flac": "flac", ".m4a": "aac", ".mp3": "libmp3lame"}

    tracks = [
        ("song_1.flac", "Test Song 1", "Test Artist", "Test Album 1", "2021", "1", "Symphony No. 5"),
        ("song_2.flac", "Test Song 2", "Test Artist", "Test Album 2", "2022", "2", "The Four Seasons"),
        ("song_3.m4a", "M4A Song 3", "M4A Artist", "M4A Album", "2020", "3", "Moonlight Sonata"),
        ("song_4.m4a", "M4A Song 4", "M4A Artist", "M4A Album", "2020", "4", None),
        ("song_5.mp3", "MP3 Song 5", "MP3 Artist", "MP3 Album", "2019", "5", "Toccata and Fugue"),
    ]

    for filename, title, artist, album, year, track, work in tracks:
        path = os.path.join(output_dir, filename)
        codec = codecs[os.path.splitext(filename)[1]]
        command = [
            ffmpeg,
            "-hide_banner",
            "-loglevel",
            "error",
            "-nostdin",
            "-xerror",
            "-y",
            "-f",
            "lavfi",
            "-i",
            f"sine=frequency={440 + 50 * int(track)}:duration=2",
            "-c:a",
            codec,
            "-metadata",
            f"title={title}",
            "-metadata",
            f"artist={artist}",
            "-metadata",
            f"album={album}",
            "-metadata",
            f"date={year}",
            "-metadata",
            f"track={track}",
        ]
        if work is not None:
            command.extend(["-metadata", f"grouping={work}"])
        try:
            subprocess.run([*command, path], check=True)
        except subprocess.CalledProcessError as exc:
            raise SystemExit(f"ffmpeg failed to encode {path} (exit status {exc.returncode}).") from exc
        except OSError as exc:
            raise SystemExit(f"Could not run ffmpeg to encode {path}: {exc}") from exc
        print(f"Created: {filename}")

    print(f"\nTest audio files created in: {output_dir}")
    print(f"Total files: {len(tracks)}")
    print("To index these files, run the following commands from that folder:")
    print("  aobus -C . init")
    print("  aobus -C . scan")


if __name__ == "__main__":
    main()
