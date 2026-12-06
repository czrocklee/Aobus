# Decision 0024: retain mapped media input and accept the risk of external truncation

Aobus keeps read-only in-process file mappings for playback, tag parsing, audio fingerprinting, and cover extraction, accepting that external in-place truncation of an open media file may terminate the process.

## Context

Container parsers and decoders inspect small headers and borrow contiguous packet or image byte slices directly from read-only memory mappings without per-range system calls or intermediate buffer copies.
Although Aobus [never writes to audio files](0010-never-write-to-audio-files.md), an external tag editor truncating a mapped file **in place** on POSIX filesystems (unlike atomic temp-file rename replacement, which leaves existing mappings backed by the old inode) can unback mapped pages and raise `SIGBUS` on access.

## Decision

Retain in-process read-only memory mappings across playback decoding, metadata scanning, audio fingerprinting, and embedded cover-art extraction.
Accept that concurrent external in-place truncation or unrecoverable kernel page-in faults on a mapped media file may abort the process rather than returning a typed `IoError`.

## Alternatives considered

- **Switch all media readers to buffered positional reads:** adds syscall and copy overhead on small header seeks and forces parsers and codecs to copy rather than borrow contiguous byte ranges for a fault with no observed field rate.
- **Wrap mapped accesses in `SIGBUS` or structured-exception guards:** cannot safely jump out of arbitrary C++ or third-party decoder stack frames, and truncated bytes inside a partial trailing page can silently read as zeros without faulting.
- **Copy or clone files before mapping:** full copies add latency and disk churn on large lossless files, while cheap copy-on-write reflinks are unavailable on common volumes such as exFAT.
- **Isolate media readers in helper processes:** a playback-only helper still leaves library scans and cover extraction exposed, while isolating every media consumer adds cross-process lifecycle, metadata, and PCM transport complexity disproportionate to this risk.

## Consequences

- Concurrent external in-place truncation on Linux or macOS (or kernel mapped-I/O failure on any OS; local NTFS refuses `SetEndOfFile` truncation while a mapping is open, though that is not a general write lock) can terminate playback or an active scan and require restarting Aobus.
- Atomic LMDB write transactions ([Decision 0008](0008-close-library-admission-and-trust-live-storage.md)) prevent half-committed database mutations on crash, though uncommitted scan progress and active playback stop.
- Ordinary missing, unreadable, or malformed media files still fail cleanly through typed `Result` errors; revisit this choice if field crashes recur or third-party codec sandboxing becomes an independent goal.

## Related documents

- [Media reading](../system/media-reading.md)
- [Decoding and PCM](../system/playback/decoding-and-pcm.md)
- [Cover art delivery](../system/cover-art-delivery.md)
- [Scan and identity](../system/library/scan-and-identity.md)
- [Decision 0008: close library admission and trust live storage](0008-close-library-admission-and-trust-live-storage.md)
- [Decision 0010: never write to an audio file](0010-never-write-to-audio-files.md)
