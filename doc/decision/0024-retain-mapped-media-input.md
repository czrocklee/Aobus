---
id: decision.0024.retain-mapped-media-input
status: accepted
---

# Decision 0024: retain mapped media input and accept the risk of external truncation

## Decision

Keep read-only, in-process file mappings for playback, tag reading, audio fingerprinting, and embedded cover extraction. If an external writer truncates a file that Aobus has mapped, we accept that a later access may terminate the application rather than return `IoError`.

Aobus [never writes to an audio file](0010-never-write-to-audio-files.md): editing a tag in Aobus changes the library database. An external tag editor rewriting the **same file in place** is different from replacing its pathname with another complete file. Where replacement succeeds, an existing mapping still refers to the old file; a later open can see the replacement. Neither a read-only mapping nor an open handle freezes the file's contents.

## Why keep the mapping?

Parsers can inspect small fields and borrow packet or payload ranges without a system call or an extra copy for each range. In one warm Linux Opus comparison, a positional-read prototype made 161 reads for 1,555 bytes during open; median open time rose from 21 to 38 microseconds. This measures one file and one implementation, not sustained decoding or the cost of buffered reads in general. We have no field rate for the truncation fault to weigh against that cost.

- **Buffered positional reads** can report how many bytes arrived, but replacing all mapped readers changes how parsers and codecs borrow input. We do not require exact short-read reporting for concurrent external edits.
- **A signal guard** can abandon a narrowly scoped mapped access. It cannot safely jump out of arbitrary decoder code, and a missing byte in the final partial page need not fault at all.
- **A private copy or filesystem clone** would isolate reads from later edits. A full copy adds startup and storage cost; cheap clones are not available on every volume. We do not require a content snapshot.
- **A helper process** can contain a decoder crash, but a playback-only helper would leave scans and cover reads exposed. Isolating all consumers would add process management and transfer of PCM and metadata. We do not take on that cost for this risk alone.

## Consequences

On Linux and macOS, a writer can shorten an actively mapped file; touching a page that has lost its backing can raise `SIGBUS`. On local NTFS, `SetEndOfFile` refused truncation while the tested mapping was live. That is not a general Windows write lock or a guarantee against other mapped I/O faults. Checking the file size before access cannot prevent a subsequent truncation.

A fault can stop playback or a background scan and require a restart. [LMDB transactions](../system/library/mutation.md) keep a library edit or scan commit atomic: a process exit does not expose half of that transaction. They do not save uncommitted work, keep playback running, or verify that metadata read during an external rewrite was correct.

This decision does not relax format validation or change how readers report ordinary open and parse errors. Revisit it if field reports show recurring failures or if Aobus needs to isolate third-party parser or decoder crashes independently of file truncation.
