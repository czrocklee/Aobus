---
id: storage.lmdb-operation
---

# LMDB operation specification

## Scope

This specification owns the observable behavior of the core `ao::lmdb` adapter: environment opening, transaction lifetime, named-database access, transaction-scoped reads and writes, iteration, integer-key allocation, commit and abort, and operational failure channels.

It does not define any Aobus library database name, record layout, application mutation, revision event, or runtime task policy.
Concrete music-library keys, records, alignment, and versioning belong to the [library database reference](../../reference/library/storage/database.md); shared failure-channel selection belongs to the [outcome channel specification](../failure/outcome-channel.md); application-level ownership belongs to the [persistence and managed-state](README.md) and [library](../library/structure.md) architectures.

## Code boundary

The [system architecture](../overview.md) places the LMDB adapter in the core-library layer.
Its public API is under `include/ao/lmdb/`, its implementation is under `lib/lmdb/`, and the `ao_lmdb` target depends on the external LMDB library.
The private mutation-failure carrier, library metadata-admission token, and Track-value reservation access are implemented under `lib/lmdb/detail/` and are reachable by `ao_library` only through its private source include path.
A build guard further restricts the admission token to `MusicLibrary` initialization; the reservation access has one production consumer in the library Track encoder.
The `ao_library` core target may otherwise depend on the public `ao_lmdb` surface; the adapter does not depend on library stores, application runtime, UIModel, or frontends.

Runtime, UIModel, and normal frontend public boundaries do not expose LMDB environments, transactions, cursors, database handles, or transaction-scoped byte spans.

## Terminology

- An **environment** owns one native LMDB environment handle.
- **Database-open admission** is the process-wide serialization held from a transaction's first `mdb_dbi_open` call until that native transaction finishes.
- A **read transaction** owns one read snapshot until destruction.
- A **write transaction** owns staged mutations until commit or destruction and also provides read capability.
- An **integer-key database** is an `IntegerKeyDatabase` token whose public reader and writer accept only `std::uint32_t` keys and whose writer owns append allocation.
- A **byte-key database** is a `ByteKeyDatabase` token whose key domain is non-empty byte strings and whose public reader and writer accept byte-span keys.
- A **reader** borrows a transaction and returns byte views into that transaction's snapshot.
- A **writer** borrows an active write transaction and holds one cursor for its database; the native write transaction owns final cursor disposal.
- **End** is the normal cursor state represented by `MDB_NOTFOUND` during iteration.
- An **operational fault** is an LMDB failure other than the normal absence/end cases declared by a particular operation.

## Invariants

- Environments, transactions, iterators, writers, and their native handles follow RAII ownership and are movable but not copyable unless their public type explicitly provides copying.
- `Environment` is move-constructible and move-assignable. It directly owns its native handle and has no shared implementation ownership.
- Callers keep at most one live environment for a database path in a process, as required by LMDB. The adapter deliberately has no canonical-path registry and does not attempt to detect aliases.
- At most one active write transaction in the process performs database-open calls at a time, including transactions for different environments. Ordinary readers use retained DBI tokens and never acquire database-open admission.
- `WriteTransaction` owns a lazily acquired `std::unique_lock<std::mutex>` from its first main or named database open until after native commit or abort finishes. Moving the complete writer transfers admission; replacement first ends the old native transaction before unlocking its old admission.
- A readonly transaction may move between threads when the environment uses `kEnvNoTls` and the caller prevents concurrent access; readers and iterators must be recreated after that move. `MDB_NOTLS` does not relax native writer or mutex thread ownership. Writer moves and terminal operations stay on their owning thread. An active `WriteTransaction` records its creating thread; moving, committing, aborting, opening a database through it, or using a writer or a reader bound to it from another thread fails through `AO_EXPECTS` before native access. Finished writers have no affinity.
- Acquisition order is native environment writer transaction before process-wide database-open admission. An admission holder must not begin or wait for another write transaction, open a DBI through another transaction, or wait for a worker that needs admission before releasing its own admission. The gate is intentionally non-reentrant.
- Direct moves from `WriteTransaction` to `ReadTransaction` are deleted. Public `ReadTransaction` moves still reject either a writer source or writer destination at runtime, including explicit base casts, finished writers and writer-base self-move, before touching native ownership. Borrowing a writer's read base remains valid; only a complete `WriteTransaction` move can transfer its native handle and admission together.
- A configured map size is a capacity and address-space bound rather than a disk reservation: on every supported platform and filesystem, the data file grows with the pages transactions use, never with the map. An unsuccessful transaction can leave the file longer than the committed extent; wherever the volume can hold a hole, only the pages it wrote are allocated.
- Reported high water is the peak page extent the environment has committed, never a live-data measure, and it does not decrease when records are deleted.
- Map capacity changes only at the open boundary, before the environment is handed to a caller. No live environment is resized, because resizing unmaps and remaps the file and would invalidate every pointer a transaction or reader holds.
- The capacity policy applies only to unpinned writable opens and never lowers the map size a database already recorded.
- An exhausted map is its own recoverable code, distinct from a full disk and from an exhausted identifier space, because only the exhausted map may succeed on a repeat with more capacity.
- Environment paths crossing this adapter are UTF-8, matching LMDB's own decoding, and are converted explicitly rather than through a platform's narrow-string default.
- Native environment handles are private to the adapter; public callers compose transactions and databases rather than bypassing their ownership checks.
- A byte span, key view, iterator value, or operation through a reader, iterator, or writer does not outlive the active transaction that supplies its storage or cursor state. Moving or replacing that transaction invalidates its previous readers, iterators and writers for further operations; recreate them on the new owner.
- Both integer-key and byte-key Readers and Writers, and Iterator dereference/increment, require an active owner, the captured native handle, and the captured binding generation; a mismatch fails through `AO_EXPECTS` before native access. Each owner construction and invalidation takes a fresh process-wide generation, so moving a native handle out and back, reusing a native address, or reconstructing an owner in the same storage does not reactivate old bindings. Legitimate self-move preserves current bindings.
- Every borrower still requires its owner to outlive operations on it; guards do not make dangling owner references safe. A reader's error channel and cursor cleanup follow the owning transaction, including a borrowed writer base.
- Generation allocation is thread-safe but does not synchronize concurrent use, movement, or teardown of one transaction. Exhaustion is an invariant failure.
- Destroying a reader or writer after that transaction ends is safe and does not inspect the borrowed transaction object; so is destroying an iterator created from a write transaction.
- An iterator created from a read-only transaction is destroyed before that transaction ends. Ending a read-only transaction, by destruction or move assignment, while one of its iterators remains violates `AO_EXPECTS`. A move carries that obligation to the new owner.
- Explicitly aborting or destroying an uncommitted write transaction aborts all of its staged changes.
- An unexpected failure from a mutating LMDB primitive throws the private `detail::TransactionFailure`. The enclosing library transaction owner must catch it at the root operation boundary, explicitly abort the complete transaction, and only then return or propagate the failure; an inner operation must never swallow it and continue or commit.
- Calling `commit()` consumes the native write transaction whether commit succeeds or fails; the transaction and every writer created from it are terminal afterward.
- A writer operation after its transaction's commit attempt violates `AO_EXPECTS` before touching the cursor.
- A read point miss, write-transaction point miss, delete miss, empty-database maximum, and iterator end are normal values rather than recoverable errors.
- A non-end cursor fault and a non-miss point-read fault are never collapsed into absence.
- Such a fault on an ordinary read snapshot is fatal; the same fault inside a write transaction uses the private transaction-failure carrier so the owner aborts the complete root.
- An exclusive create never overwrites an existing record.
- An update is an upsert: it replaces an existing value or creates the key when absent.
- Integer point operations, append, and maximum-key operations exist only on `IntegerKeyDatabase` readers and writers.
- Non-empty byte-span key operations exist only on `ByteKeyDatabase` readers and writers; a caller cannot select or query a runtime key kind.
- Public integer-key and byte-key create, update, and append operations accept copied input bytes only; mutable reserved storage is reachable only through the source-private Track reservation access.
- Only a successful write commit makes staged bytes visible to a later independent transaction.
- Error text is diagnostic; callers branch on `Error::Code` or the operation's value shape rather than parsing an LMDB message.

## State model

### Environment

An environment is either owned or moved-from.
Successful `Environment::open` produces the owned state with one native handle.
Move construction or assignment transfers that handle and leaves the source moved-from.
Destruction closes the native handle; the same process may then reopen that path.

### Transaction

| State          | Read behavior                                   | Write behavior                                                          | Transition                                                                                                                                                      |
| -------------- | ----------------------------------------------- | ----------------------------------------------------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Active read    | Snapshot reads and iteration are available.     | Not available.                                                          | Destruction aborts/releases the native read transaction.                                                                                                        |
| Active write   | Snapshot reads and staged writes are available. | Create, update, append, delete, clear, commit, and abort are available. | `commit()`, `abort()`, destruction, or move-out makes the transaction terminal. A `detail::TransactionFailure` requires the owner to take the abort transition. |
| Terminal write | No transaction handle remains.                  | Writer use is invalid.                                                  | No transition back to active.                                                                                                                                   |

`ReadTransaction::isActive()` reports whether a native handle remains.
`WriteTransaction::isFinished()` is its inverse and becomes true after successful commit, failed commit, explicit abort, or move-out, so it does not independently prove durable success; callers inspect the `Result` returned by `commit()`.

### Iterator

An iterator is positioned on one record or is end.
Construction seeks the first record; increment seeks the next record; `MDB_NOTFOUND` transitions to end.
Dereference and increment require the positioned state.
An iterator created from a read-only transaction closes its native cursor explicitly, and it must do so before that transaction ends: LMDB 1.0 reads the native transaction while closing a read-only cursor, which the native transaction has already freed once it ends.
The read-only transaction therefore counts its open cursors for the life of the native transaction, across wrapper moves, and requires the count to be zero when it ends.
An iterator or writer created from a write transaction leaves cursor disposal to that native transaction, which tracks all of its cursors and closes them during commit or abort.
Consequently, destroying a write-backed wrapper early may retain its native cursor until the short write transaction ends, but destroying the wrapper after transaction teardown never double-closes a cursor or dereferences a dead transaction wrapper.

### Writer allocation cursor

An integer-key writer captures the database's largest key when the writer is constructed and advances that cached value after each successful append.
`Writer::maxKey()` exposes this cached allocation value and is distinct from `Reader::maxKey()`; cached access still requires the original active transaction binding.
Successful `clear()` resets that cached allocation value to zero, so the same writer's next append allocates key `1`.
`Writer::raiseMaxKey()` raises the cached value to at least a given key without writing a row, so a caller that keeps its own allocation history can make appends continue above keys that no longer exist; the library uses it to keep Track and List ids from being reused.

Explicit `create`, `update`, or `delete` calls do not recompute or advance the cache.
Callers that mix explicit integer-key creation with append in one writer must not assume append observes the newly explicit maximum; constructing a new writer after commit obtains the current database maximum.

## Commands and transitions

### Environment and database opening

`Environment::open` applies a nonzero pinned map size and the maximum-database and maximum-reader options before opening the requested path. It prepares a writable environment's data file and opens the native environment with the supplied flags and mode.
An unpinned writable open then applies the capacity policy. Every writable open, pinned or not, calls `mdb_reader_check` once so LMDB can release reader slots left by exited processes. The adapter does not request this check on read-only opens or when beginning transactions.
If any open step fails, the adapter returns a recoverable `Result` error and closes any partially created native handle.

Three separate figures describe an environment's storage and this specification keeps them apart.
**Map capacity** is how much the environment may grow into before a mutation runs out of room, and it also bounds the address space the mapping reserves.
**File length** is what the data file reports as its size.
**Allocated bytes** is what the filesystem has actually given it.

No platform sizes the data file to the map.
With `MDB_WRITEMAP` disabled, which is what Aobus uses, opening leaves the file's length alone, and the pinned LMDB is built without `MDB_FIXEDSIZE`, so on Windows it creates the mapping's section without a size.
The map size is therefore a capacity and address-space bound only, and the file grows with the pages transactions use.

What extends the file differs by platform.
On POSIX, only LMDB writing a page extends it, so the length follows the highest page written.
On Windows, LMDB commits each page it takes from the end of the map before anything is written to it, and committing a page of the mapped section extends the file, so the length follows the highest page any transaction has allocated, whether or not that page was then written.
That highest page is usually the committed extent, but it can lie beyond it.
LMDB writes a transaction's pages before the metadata that commits them, spills dirty pages to the file during a large transaction, and on Windows extends the file as it allocates, so a transaction that then aborts or fails to commit can leave the file longer than the committed extent, and the file keeps that length after the environment closes.
Later transactions allocate from the committed extent again and reuse that space rather than adding to it.

Allocation follows the pages written, up to the filesystem's rounding to whole clusters, wherever an extension nothing was written to can stay a hole.
On POSIX nothing but a write extends the file, so an aborted transaction that spilled nothing leaves it as it was on every volume.
On Windows every allocated page extends the file, so data-file preparation opens or creates a writable environment's data file and marks it sparse before LMDB maps it.
An extension an aborted transaction leaves then stays a hole, and only its written pages are allocated.
The step is idempotent, so concurrent first openers and every later open of the same environment repeat it safely.
A volume that supports no sparse file at all, such as exFAT, is opened unmarked rather than refused: there the extension an aborted transaction leaves stays allocated until later transactions reuse it.
Any other preparation failure is a recoverable `Result` error, so a genuine permission or device fault is not mistaken for a filesystem limitation.
Marking a file sparse does not release clusters it already allocated, so a data file extended before it was marked keeps that allocation until it is written over.
On POSIX preparation does nothing.

Windows growth has a cost of its own: LMDB's source notes that incremental growth on Windows has a large write-performance impact compared with `MDB_FIXEDSIZE`, which allocates the whole map up front.
Aobus accepts it rather than give every library a data file as large as its map; the cost has not been measured for Aobus's workload.

Opening admits only the three mirrored environment flags, `kEnvNoTls`, `kEnvReadOnly`, and `kEnvNoSync`, and rejects anything else as `InvalidInput`.
This specification assumes the environment directory holds the data file and that the file grows only with the pages transactions use; `MDB_NOSUBDIR` makes the path the data file rather than its directory, and `MDB_WRITEMAP` makes POSIX LMDB set the data file's length to the map size and lets an exhausted volume surface as a mapping fault instead of a returned error.
Both would break the contract silently, so an unrecognized flag is refused rather than trusted.
`kEnvNoSync` changes neither assumption: it only skips the flush that makes a commit durable, which is write-through on Windows and `F_FULLFSYNC` on macOS.
A commit made with it still survives a process crash.
An operating-system crash or power loss can lose the most recent commits or corrupt the environment, because LMDB then keeps its integrity only on a filesystem that preserves write order, which Aobus does not establish.
Only disposable environments, such as test fixtures, use it.

The open function takes a native path rather than an encoded string, because its two consumers need different encodings: data-file preparation works on the native form, and LMDB decodes what it receives as UTF-8.
A caller that converted first would have to choose one and be wrong about the other where the platform's narrow encoding is not UTF-8.

A caller chooses between two ways of sizing an environment.
A nonzero `Options::pinnedMapBytes` requests a capacity before the open, overriding the recorded map size and bypassing both the policy floor and policy growth.
This is useful for tests that need to reach the end of a map at a known capacity.
It is not a guaranteed exact size: LMDB silently raises a request below the space the environment has already consumed, so the effective map is never under the committed extent.
Leaving it zero lets LMDB adopt the size the database itself recorded, which is what allows a database to keep capacity an earlier session gave it, and a fresh database to start at LMDB's own small default.
For an unpinned writable open, `Options::capacity` then decides whether to raise that size.

The capacity policy names a floor and a ceiling.
A default policy names neither and therefore changes nothing.
A ceiling of zero disables the growth rule alone: no step is taken and no headroom is reserved, while a floor above the current map still applies, because a floor is the capacity the caller asked to open with rather than a reaction to how full the database has become.
Otherwise the planned capacity starts at the larger of the current map and the floor, and then doubles while the map is less than twice the recorded high water, stopping at the ceiling.
Doubling costs no disk, because the data file grows with the pages transactions use, never with the map.
The planned capacity is never below the current map, so a database opened once under a larger ceiling keeps its capacity afterwards.
Applying it uses the native map-size call on the just-opened environment, which is safe only here: that call unmaps and remaps the file, and LMDB documents that it does not check for active transactions, so the caller must guarantee there are none.
Construction order is that guarantee rather than any check, because the handle has not yet left the open function and no transaction on the environment can exist.
The new size takes effect for this process immediately but reaches the database only when a later write transaction commits something, so an open alone raises the map without recording it and the next open recomputes from what was recorded.
A read-only open skips the capacity policy, since it could not record a larger size.
Data-file preparation is likewise skipped: creating an absent file, requesting write permission, and marking a file sparse are all mutations, so a read-only open touches the data file not at all.
That is a statement about the data file rather than about the whole environment, since LMDB still maintains the reader table in the lock file except on a read-only filesystem.

Growth reacts to the recorded high water, which a rolled-back mutation does not change.
A mutation that exhausts the map therefore leaves nothing behind for the next open to react to, and a caller that means to repeat that work has to name the capacity it wants through the policy floor rather than expect the database to ask for it.

`Environment::capacity()` reports that capacity alongside how much of it the environment has needed.
`mapBytes` is the configured or inherited map size, `pageBytes` is the database page size, and `highWaterBytes` covers every page up to the highest one the environment has ever committed.
The high water is a peak rather than a measure of live data: deleting records returns their pages to the free list for reuse, and nothing lowers the figure in place, so a capacity decision reads it as the amount the map has had to cover.
The accessor requires only an owned environment and reports no recoverable failure, because the native queries reject nothing else.
The adapter does not canonicalize or register paths; application composition owns LMDB's one-live-environment-per-path process constraint.
Transaction-wide database-open admission serializes the native DBI-open interval across environment paths without entering later reads or writes through retained typed database tokens.

`IntegerKeyDatabase::open` and `ByteKeyDatabase::open` create the named database when missing and otherwise open the existing database with the type's exact native key flags.
Their `openExisting` factories never create and report a missing or incompatible catalog entry as a typed schema-admission result.
Retained typed database tokens can be opened only through an active write transaction; after successful commit, a token can create readers and writers for later transactions without reopening its DBI.
Readonly transactions use those retained tokens; there is no readonly named-database opener in the adapter.
`ByteKeyDatabase::main` opens the main database only when its persistent key flags describe byte keys; a mismatch returns `CorruptData` instead of producing a falsely typed token.
An unexpected write-open failure throws `lmdb::detail::TransactionFailure`; the transaction owner must unwind, which aborts that complete transaction, including named databases created earlier in it.
Both create-capable and existing-only opens inspect the returned database's native flags instead of assuming that requested flags changed an existing database.
A mismatch between the factory's required and actual persistent flags is `CorruptData`, and no typed token with a false key interpretation is returned.

An `IntegerKeyDatabase` uses native `std::uint32_t` keys and integer ordering.
A `ByteKeyDatabase` accepts non-empty byte-span keys and iterates in LMDB byte order.
Converting an integer iterator `KeyView` to `std::uint32_t` requires exactly four key bytes and fails through `AO_INVARIANT` on a size mismatch; byte-key iteration provides no integer conversion.

### Transaction begin and commit

Beginning a read or write transaction returns `Result<Transaction>`.
A successful write commit publishes all staged changes atomically.
Destruction without commit aborts the complete transaction.
Explicit `abort()` consumes the native handle immediately and is idempotent.
Write commit (including failure), explicit write abort, `WriteTransaction` destruction, and `WriteTransaction` move replacement finish the native transaction before releasing database-open admission.
Readonly destruction and replacement end only the native snapshot, with no admission lock.
Opening a database from an inactive transaction or creating a reader/writer from an inactive transaction violates `AO_EXPECTS` before calling LMDB.

### Reads and iteration

| Operation                                | Existing data                                                  | Missing or empty | Other LMDB fault                                                                           |
| ---------------------------------------- | -------------------------------------------------------------- | ---------------- | ------------------------------------------------------------------------------------------ |
| `Reader::get`                            | Transaction-scoped byte span.                                  | `std::nullopt`.  | Fatal on an ordinary read transaction; private transaction failure on a write transaction. |
| `Writer::get`                            | Transaction-scoped byte span.                                  | `std::nullopt`.  | Private transaction failure.                                                               |
| `Reader::maxKey`                         | Largest integer key.                                           | `0`.             | Same channel as `Reader::get`.                                                             |
| `ByteKeyDatabase::Reader::lowerBound`    | First key/value whose key is not less than the target.         | End sentinel.    | Same channel as `Reader::get`.                                                             |
| `IntegerKeyDatabase::Reader::lowerBound` | First key/value whose integer key is not less than the target. | End sentinel.    | Same channel as `Reader::get`.                                                             |
| Iterator construction/increment          | Current key/value view.                                        | End sentinel.    | Same channel as the owning transaction.                                                    |

`ByteKeyDatabase::Reader::lowerBound` requires a nonempty target; an empty target violates `AO_EXPECTS` rather than aliasing `begin()`.
Reader iteration follows database key order and yields borrowed key/value spans.
Integer `Reader::maxKey()` reads the largest key visible in its bound transaction, including staged inserts, deletions, and clears when bound to a writer. It does not use the writer's cached append maximum.
The call uses no separate transaction and closes any temporary cursor it opens before returning normally or during exception unwinding, including when bound to a write transaction.

### Writes

| Operation                                      | Behavior                                                                                                                | Normal non-success                                    | Failure channel                                                |
| ---------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------- | ----------------------------------------------------- | -------------------------------------------------------------- |
| `create(key, data)`                            | Insert without overwrite.                                                                                               | Existing key is `Conflict`.                           | Other LMDB mutation faults throw `detail::TransactionFailure`. |
| `update(key, data)`                            | Upsert the supplied value.                                                                                              | None.                                                 | An LMDB mutation fault throws `detail::TransactionFailure`.    |
| `IntegerKeyDatabase::Writer::append(data)`     | Allocate cached maximum plus one and exclusively create it.                                                             | Exhaustion is `ResourceExhausted`.                    | Other create failure is propagated.                            |
| `IntegerKeyDatabase::Writer::raiseMaxKey(key)` | Raise the cached append maximum to at least `key` without writing.                                                      | None.                                                 | None.                                                          |
| `tryDelete(key)`                               | Remove an existing record.                                                                                              | Missing key returns `false`; deletion returns `true`. | Other faults use `detail::TransactionFailure`.                 |
| `clear()`                                      | Remove all records while retaining the named database; an integer writer also resets its cached append maximum to zero. | Empty clear succeeds.                                 | An LMDB mutation fault throws `detail::TransactionFailure`.    |

The public create, update, and append operations on `IntegerKeyDatabase::Writer` and `ByteKeyDatabase::Writer` accept only copied input bytes.
The source-private `detail::ReservationWriterAccess` is the sole mutable-reservation boundary, and its sole production consumer is library Track encoding.
It accepts a callback that is nothrow-invocable as `void(std::span<std::byte>)`, invokes it exactly once after a successful native reservation, and does not invoke it when reservation fails.
The mutable span is valid only for that synchronous invocation; Track preparation finishes before the call, and canonical post-fill validation completes before the callback returns.

`Conflict` from exclusive create, a delete miss, and append ID exhaustion are predefined no-mutation outcomes and leave the transaction active.
They are `Result` values because no logical mutation has been accepted.

That guarantee is relative to the individual adapter call, not to a higher-level item composed from several calls.
A caller that intends to catch a recoverable item rejection and continue in the same transaction must complete every fallible size, canonicality, and reconstruction check before the item's first mutating call.
After any call has staged part of that item, a later failure must reach the root operation boundary; returning it into code that can keep writing or commit would make a successful prefix observable.
The music-library layer uses preflight for safe item continuation and a terminalizing root boundary for post-effect failure; the adapter exposes no item-savepoint transaction API.

An LMDB failure from a mutating call after the operation has entered the mutation path throws `lmdb::detail::TransactionFailure` carrying the mapped `Error`.
This is private transaction-control flow, not a second public error vocabulary: the nearest library transaction owner catches it exactly, explicitly aborts all staged changes, and only then converts the carried error to the enclosing operation's `Result`.
The marker does not cross into runtime, CLI, or frontend code, and the owning contract forbids continuing or committing the failed root even though the native handle remains active until the owner aborts it.
A caller must not catch it inside the owner scope, continue using the writer, or attempt a later commit.
This defines item neutrality relative to the transaction state when that item began: unrelated mutations already staged by the owner are not part of the item delta, while the library's in-memory candidate revision is persisted only at the later commit boundary.

Append starts at key `1` for an empty integer database because key `0` is reserved by current Aobus consumers as a null identity.
When the cached maximum is `std::numeric_limits<std::uint32_t>::max()`, both the public copied-data append and the private reservation append return `ResourceExhausted` without attempting a write.
Append advances the cached maximum only after exclusive creation succeeds; on failure it propagates the error without advancing the cache.

## Failure and cancellation

The shared result adapter maps native codes as follows on `Result`-returning paths:

| Native result       | `Error::Code`     |
| ------------------- | ----------------- |
| `MDB_SUCCESS`       | Successful value. |
| `MDB_NOTFOUND`      | `NotFound`.       |
| `MDB_KEYEXIST`      | `Conflict`.       |
| `MDB_MAP_FULL`      | `StorageFull`.    |
| `MDB_MAP_RESIZED`   | `InvalidState`.   |
| Any other LMDB code | `IoError`.        |

The adapter prefixes the native LMDB diagnostic with the originating operation and captures the adapter call site that invokes the result-mapping helper.
Integer append exhaustion originates `ResourceExhausted` directly rather than mapping a native LMDB result.

The two capacity codes are separated from `IoError` because their remedies differ from every other storage failure and from each other.
`StorageFull` means the map ran out of room, which reaching this environment's page limit is the only way to produce; the same work may succeed in a process that opens the database with more capacity.
A full volume is not this code: LMDB reports the underlying write failure, which maps to `IoError`, and repeating that work with a larger map would fail again.
An exhausted identifier space is not this code either; it keeps `ResourceExhausted`, which no amount of capacity changes.
`MDB_TXN_FULL` describes a transaction holding too many dirty pages rather than a map that is full, and keeps `IoError`, because a larger map does not admit it.

`InvalidState` from `MDB_MAP_RESIZED` means another process committed past this process's map, so this environment's mapping is stale.
It originates only at transaction begin or renewal, which is where LMDB compares its map against the committed page count, so this adapter always returns it as a recoverable `Result` rather than through a fatal read path.
That is a statement about this adapter and not about every consumer: `MusicLibrary` treats a transaction that fails to begin as fatal, so the code is recoverable where it is produced and terminal where the library layer receives it.
LMDB itself allows a live environment to adopt the new size by calling the native map-size function with zero while no transaction is active in this process.
Aobus does not: no owner can quiesce every reader and cursor across the runtime to make that call safe, so at the product level the only recovery is reopening the environment, which adopts the larger recorded size.

This result mapping applies to operations that return `Result`, including environment opening, transaction begin and commit, and the documented no-mutation outcomes of create, append, and delete.
The database writer's mutation-fault path uses the same code mapping inside `detail::TransactionFailure` instead of returning a `Result`, because the transaction cannot safely continue.
Point reads and cursor construction or advance deliberately use value-or-fail contracts: only their documented miss/end state is normal.
An ordinary read transaction sends every other native failure to `AO_FATAL`; a write transaction throws `detail::TransactionFailure`, including failures from reads needed to decide a mutation.
The write owner catches that carrier exactly, aborts, and only then exposes its mapped `Error`.
Key-shape violations discovered after a typed database token has been admitted are invariants rather than recoverable native errors.

The adapter cannot provide recoverable containment for every storage failure.
LMDB uses a memory-mapped database; external truncation or corruption may surface as `SIGBUS`, which no `Result` boundary can intercept, and the same corruption may also appear as a thrown cursor fault.
Accordingly, a point lookup or cursor must never convert an arbitrary nonzero LMDB result into an empty value.

The music-library admission pass runs inside one uncommitted write transaction.
Consequently, native read faults during admission use the write transaction's private carrier and are translated by `MusicLibrary::open()` into its recoverable typed result, while the same fault after a successful open is fatal.
This is an ownership distinction, not a second Store read API.

Tests prove all three phases through the source-private `detail::ReadFaultInjection` scope rather than corrupting a mapped environment.
The scope arms one non-success code for the next LMDB read adapter call on the same thread and records its consumption.
Leaving the owning thread violates a lifecycle invariant; leaving the scope with an unconsumed injection enters `AO_FATAL` after clearing the test slot because that branch is already known to be unconditionally terminal.
A build guard prevents production roots from including or naming the seam; the normal read path performs only the thread-local empty check and no write when no injection is armed.

All operations are synchronous and expose no cooperative cancellation point.
Application cancellation and task scheduling occur above this core adapter and cannot reinterpret a completed commit.

## Persistence and versioning

The adapter supplies LMDB transactional durability but assigns no Aobus schema, record version, migration, or application revision semantics.
Only successful write commit is a durability boundary.

The exact music-library environment, named databases, keys, records, and version gate belong to the [library database reference](../../reference/library/storage/database.md).
Portable interchange belongs to the library YAML format and is not an LMDB adapter concern.

## Frontend observations

The LMDB adapter has no direct frontend observation or reporting surface.
Core library stores interpret raw bytes and runtime services translate their results into application operations, revisioned events, or reporting decisions.

UIModel and normal frontends consume retained values and snapshots rather than transaction-bound spans.

## Implementation map

- [`Environment.h`](../../../include/ao/lmdb/Environment.h) and [`Environment.cpp`](../../../lib/lmdb/Environment.cpp) own environment options, opening, handle lifetime, and capacity reporting.
- [`EnvironmentDataFile.h`](../../../lib/lmdb/detail/EnvironmentDataFile.h), with
  [`EnvironmentDataFileWindows.cpp`](../../../lib/lmdb/detail/EnvironmentDataFileWindows.cpp) and
  [`EnvironmentDataFilePosix.cpp`](../../../lib/lmdb/detail/EnvironmentDataFilePosix.cpp), owns the pre-open
  data-file preparation that keeps an aborted transaction's extension from becoming disk usage on Windows.
- [`MapCapacityPolicy.h`](../../../lib/lmdb/detail/MapCapacityPolicy.h) and
  [`MapCapacityPolicy.cpp`](../../../lib/lmdb/detail/MapCapacityPolicy.cpp) own the pure grow-only rule that
  turns a reported capacity and a policy into the map size the open boundary installs.
- [`Transaction.h`](../../../include/ao/lmdb/Transaction.h) and [`Transaction.cpp`](../../../lib/lmdb/Transaction.cpp) own read/write begin, writer-owned process-wide database-open admission, abort, commit, terminal state, and process-wide borrower-binding generations.
- [`Database.h`](../../../include/ao/lmdb/Database.h) and [`Database.cpp`](../../../lib/lmdb/Database.cpp) own the integer-key and byte-key tokens, named-database access, readers, iterators, writers, and integer key allocation.
- [`ReservationWriterAccess.h`](../../../lib/lmdb/detail/ReservationWriterAccess.h) owns the source-private zero-copy reservation access used by library Track encoding; public create, update, and append operations accept only copied input bytes.
- [`UnvalidatedDatabase.h`](../../../lib/lmdb/detail/UnvalidatedDatabase.h) owns the source-private, read-only token used to inspect a library metadata version before consuming the same DBI as an integer-key token; the LMDB build guard limits that seam to its implementation and `MusicLibrary` admission.
- [`ResultError.h`](../../../lib/lmdb/detail/ResultError.h) and [`ResultError.cpp`](../../../lib/lmdb/detail/ResultError.cpp) own native-code mapping, diagnostic construction, and caller source-location capture.
- [`ThrowError.h`](../../../lib/lmdb/detail/ThrowError.h) dispatches native read faults to the owning transaction channel and constructs mutation-failure control flow; the private [`TransactionFailure.h`](../../../lib/lmdb/detail/TransactionFailure.h) carries the narrow transaction-control error to an owner boundary.
- [`ReadFaultInjection.h`](../../../lib/lmdb/detail/ReadFaultInjection.h) and
  [`ThrowError.cpp`](../../../lib/lmdb/detail/ThrowError.cpp) own the
  source-private, single-use native-read test seam; [`lib/lmdb/BUILD.bazel`](../../../lib/lmdb/BUILD.bazel)
  guards its production boundary.
- [`DatabaseOpenAdmissionProbe.h`](../../../lib/lmdb/detail/DatabaseOpenAdmissionProbe.h) and
  [`Transaction.cpp`](../../../lib/lmdb/Transaction.cpp) own the source-private
  contention observation used by deterministic gate tests; the LMDB build
  guard prevents production consumers from constructing it.
- [`lib/lmdb/BUILD.bazel`](../../../lib/lmdb/BUILD.bazel) defines the independent `ao_lmdb` target and external dependency.

## Test map

- [`EnvironmentTest.cpp`](../../../test/lmdb/EnvironmentTest.cpp) protects environment opening, errors, private native-handle access, move-only ownership, capacity reporting including the high water's refusal to fall after a clear, and the open boundary's capacity decisions: opening a fresh database at the policy floor, keeping a larger recorded map across a reopen, raising the map once the peak passes half of it, stopping at the ceiling, and leaving a pinned map size alone.
- [`EnvironmentFileGrowthTest.cpp`](../../../test/lmdb/EnvironmentFileGrowthTest.cpp) protects file length and allocation staying proportional to the pages written under a large configured map, across a reopen, and under a map the capacity policy raises over a fresh and an existing file; allocation staying below an aborted transaction's staged size across a reopen, skipped on a volume without sparse files; opening a non-ASCII path; deterministic concurrent preparation and concurrent first opens; refusing flags outside the three mirrored ones; and a read-only open that leaves an absent data file absent.
- [`TransactionTest.cpp`](../../../test/lmdb/TransactionTest.cpp) protects top-level-only construction, read/write lifetime, commit, abort, moves, and bounded deterministic database-open serialization plus commit/abort/destruction/failed-commit release across environments.
- [`DatabaseTest.cpp`](../../../test/lmdb/DatabaseTest.cpp) protects write-transaction-only database admission, create-capable and existing-only exact flag validation for both named-token types, exact byte-key main-database validation, missing existing databases, and failed-open rollback.
- [`ReadOnlyDatabaseTest.cpp`](../../../test/lmdb/ReadOnlyDatabaseTest.cpp) protects ordinary retained-DBI reads, integer ordering, missing/empty records, staged write-backed reads and commit, `MDB_DBS_FULL` from existing-only writer admission with root rollback, Reader/Iterator moves, safe destruction, owner moves, and self-move. [`ReadOnlyDatabaseLifetimeTest.cpp`](../../../test/lmdb/ReadOnlyDatabaseLifetimeTest.cpp) protects both key families across cross-thread readonly `kEnvNoTls` handoff with recreated bindings, fatal stale-reader/iterator use after replacement and ABA round trips (a read-only owner replaced with an iterator still open is rejected by the replacement), permitted complete writer moves, and forbidden public base transfers involving active or finished writers. [`LibraryProbeScenario.cpp`](../../../test/fatal/LibraryProbeScenario.cpp) owns the subprocess implementations.
- [`LmdbTestSupportTest.cpp`](../../../test/lmdb/LmdbTestSupportTest.cpp) protects independently owned native readonly fixture inspection, UTF-8 paths, exact integer flags, missing versus empty values, native key width, error cleanup, and unchanged payload/catalog bytes. The helper opens only after every other environment owner for that path has closed; it never creates a named database or repairs a layout. Lock-file reader coordination is not payload mutation.
- [`DatabaseReaderTest.cpp`](../../../test/lmdb/DatabaseReaderTest.cpp), [`DatabaseByteKeyTest.cpp`](../../../test/lmdb/DatabaseByteKeyTest.cpp), and [`DatabaseMaxKeyTest.cpp`](../../../test/lmdb/DatabaseMaxKeyTest.cpp) protect miss/end values, byte-key and integer-key ordering and lower-bound seeks, compile-time key-operation isolation, integer-key coercion, maximum-key visibility across staged changes, commit, and abort, safe integer-key and byte-key wrapper destruction after write transaction teardown, and open-cursor accounting that follows a moved or move-assigned read-only transaction.
- On Linux, [`DatabaseMaxKeyCursorTest.cpp`](../../../test/linux/lmdb/DatabaseMaxKeyCursorTest.cpp) observes the native cursor close on normal return and after an injected post-open error, while the write transaction is still active.
- [`DatabaseWriterTest.cpp`](../../../test/lmdb/DatabaseWriterTest.cpp) protects compile-time key-operation isolation, the copied-data-only public writer surface, source-private integer reservation encoding and append, clear-and-reappend allocation, raising the cached append maximum, exhaustion, update, delete, write reads, conflicts, mutation-failure exception unwinding and rollback, moves, and use-after-commit faults.
- [`DatabaseWriterLifetimeTest.cpp`](../../../test/lmdb/DatabaseWriterLifetimeTest.cpp) protects both Writer families against same-owner commit/rebind, active replacement, move-out/rebind and move-roundtrip ABA, including stale `clear()` without native cursor-address reuse. It also covers guarded integer cache access, wrapper/owner moves and self-moves, fresh binding and transaction-owned cursor cleanup.
- [`MapCapacityPolicyTest.cpp`](../../../test/lmdb/MapCapacityPolicyTest.cpp) protects the grow-only rule: a default policy leaving the map alone, the floor lifting a smaller map without lowering a larger one, doubling once the peak passes half and repeating until it fits, the ceiling stopping growth without shrinking a map already past it, and saturation near the representable limit.
- [`ResultErrorTest.cpp`](../../../test/lmdb/ResultErrorTest.cpp) protects native-code mapping including the exhausted-map, stale-mapping, full-disk, and full-transaction separation, and caller source-location capture.
- [`MusicLibraryTest.cpp`](../../../test/library/MusicLibraryTest.cpp),
  [`WriteTransactionTest.cpp`](../../../test/library/WriteTransactionTest.cpp),
  and the library fatal subprocess scenarios under
  [`test/fatal/`](../../../test/fatal) use the governed read-fault seam to
  protect admission, writer-root, and post-open ownership respectively.
- [`MetadataStoreTest.cpp`](../../../test/library/MetadataStoreTest.cpp) checks that a read-only adapter open leaves an abandoned reader slot in place and that a writable library open reclaims it without disturbing a live snapshot in another process.
- [`LibraryProbeTest.cpp`](../../../test/library/LibraryProbeTest.cpp) and its library fatal subprocess scenarios protect adapter call-order contracts that require process isolation, including rejection of an empty lower-bound target, of a read-only transaction that ends, by destruction or replacement, with an iterator still open, and of writer, write-backed reader, and commit use off the write transaction's creating thread.

## Related documents

- [System architecture](../overview.md)
- [Persistence and managed-state architecture](README.md)
- [Library architecture](../library/structure.md)
- [Outcome channel specification](../failure/outcome-channel.md)
- [Library database reference](../../reference/library/storage/database.md)
