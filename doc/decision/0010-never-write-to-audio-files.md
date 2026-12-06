# Decision 0010: never write to an audio file

Aobus opens audio files strictly for reading and stores all curated metadata, tags, List membership, and saved order in its library database.

## Context

Aobus has always separated read-only media files from database-owned curation,
but externalizing cover art turned that boundary into a load-bearing invariant.
Replacing stored cover-image blobs with compact descriptors and re-extracting
embedded pictures on demand from referencing audio files is sound only if Aobus
never rewrites scanned media behind its own manifest and digest references.

## Decision

Aobus never modifies an audio file: it never writes or normalizes tags, embeds
or replaces pictures, rewrites containers, or alters file modification times.
Curated metadata lives solely in the library database.
Where file-owned facts — technical audio properties and embedded pictures —
diverge from the database, the media file wins on the next scan.

## Alternatives considered

- **Write curated metadata back to file tags:** turns library browsing into mutating user media, makes scan change detection ambiguous, and requires container writers for every supported format.
- **Embed or replace cover art inside audio files:** inverts authority over file-owned content and rewrites entire media containers to change an image.
- **Keep full cover blobs inside the database and YAML exports:** consumed 77 MiB on the measured reference collection and bloated transfer documents with base64 payloads already stored inside the audio files.

## Consequences

- Uncached cover reads open a referencing media file, and an embedded cover remains displayable only while a referencing file or memory/disk cache entry retains that digest.
- `Changed` and `Moved` scan items refresh cover descriptors from current file contents, while external retagging converges at the next scan rather than being prevented.
- Container-write corruption and partial-write failure modes never arise in Aobus; any future user-supplied cover feature would require a separate content store and decision.

## Related documents

- [Media reading](../system/media-reading.md)
- [Cover art delivery](../system/cover-art-delivery.md)
- [Scan and identity](../system/library/scan-and-identity.md)
- [Audio file reference](../reference/media/audio-file.md)
