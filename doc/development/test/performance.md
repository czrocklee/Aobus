---
id: development.test.performance
---

# Performance review

## Scope

This guide owns the contributor workflow for Aobus performance evidence.
It covers the standalone optimized workload, sampling controls, structured report, and cross-platform comparison.

Performance review is evidence for a design decision, not a machine-independent correctness test.
The workload is excluded from the default build and is not executed by `./ao check`; the check gate explicitly compiles it so source and dependency drift cannot leave the review target broken.
Ordinary behavior remains owned by the normal test suites.

## Prerequisites

Run the portal from the repository root.
Linux re-enters the governed Nix environment automatically.
Native Windows uses the managed MSVC and vcpkg environment described in [Windows development](../windows.md).

Use the same machine state, build flavor, dataset, sample count, and revision conditions when comparing two implementations.
Close unrelated load where practical, but do not present one workstation's timings as universal product thresholds.

## Workflow

Run the fixed review workload in the normal Release/IPO build:

```bash
./ao measure performance
```

On native Windows, use the same command vocabulary:

```bat
ao.bat measure performance
```

The default run performs one unmeasured warm-up and twenty measured samples per workload, then reports the median and 95th percentile.
It builds only the manual `//test:ao_perf_baseline` target and selects the `PerformanceReview - ordering and completion-alias workloads` contract.

Useful controls are:

```bash
./ao measure performance --samples 40 --warmups 2
./ao measure performance --output /tmp/aobus-performance.json
./ao measure performance --no-build
./ao measure performance --filter "PerformanceReview - ordering and completion-alias workloads"
```

An ordering review may append a workload from an existing Aobus library:

```bash
./ao measure performance --library-root ~/Music --library-locale en-US
```

This optional workload opens the existing library through Aobus's normal admission path, copies only title and artist text into benchmark-owned memory, and repeats those rows to 50,000 tracks.
It does not open or copy audio files, invoke library mutation commands, or emit source text into the report; the report contains only the fixed `library-real` label and aggregate measurements.
The fixed synthetic datasets remain the authoritative cross-platform comparator, while a real library is supplemental evidence about representative text distribution.

The ordering full-rebuild scenario is projection-shaped rather than a facade-only key loop.
It models Artist grouping followed by Title ordering and applies the same dictionary-cache lookups, identity/order materialization, `StringArena` interning, and comparator sort to the current and candidate policies.
Candidate measurements include any separately derived Unicode group-identity key.
Identity materialization follows production's direct ASCII-fold fast path and uses Unicode default folding only for non-ASCII text.
The completion-vocabulary baseline retains the production raw-byte tie so projection-specific ASCII folding does not inflate it.

The completion-alias review uses the production `CompletionService` snapshot and `TrackFilterCompleter` rather than a facade-only transliteration loop.
It compares an optional-policy-disabled snapshot with the ICU policy over 50,000 ASCII tracks and a 5,155-track CJK-heavy fixture containing 1,619 distinct Han values plus repeated Kana and mixed-script values.
The measured materialization includes the track-store scan, snapshot alias memoization, aggregate merge, and retained alias bytes; fixture construction is outside the timed region.
Cached lookup rows separately cover enough whole-value hits to fill the limit, enough interior-word hits to fill it, no direct hits followed by alias hits, and a complete direct-plus-alias miss.

`--no-build` runs the actual declared benchmark artifact and its declared runfiles
from the selected tree's previous build, with no guessed output location, and
fails when that declared artifact is absent.
The selected configuration must match the requested options; a mismatched tree is rejected before running or removing an existing report.
Its report and terminal summary mark the source revision as `unverified`: the current checkout does not establish which source produced an existing executable.
Rerun without `--no-build` when the review needs source-attributed evidence.
Revision provenance observes content-aware Git status without persisting optional stat-only index refreshes.
It ignores source-discovery Git bindings and pins change visibility rather than inheriting status display defaults.
Command-local `status.showUntrackedFiles=normal` also reaches nested submodule status processes; `--ignore-submodules=none` prevents submodule-ignore settings from hiding changes.
The dirty check consumes only the empty-or-not status answer, so `normal`'s directory-collapsed untracked enumeration is equivalent to `all` for this contract.
Staged, unstaged, and non-ignored untracked changes, including modified or untracked submodule content, mark the checkout dirty under these policies.
Normal Git ignore and index semantics still apply.
`-p` selects one exact build tree in the same way as other portal commands.
The portal validates output destinations, removes the selected reports before launching the workload, and rejects a successful test selection that does not recreate every requested report. Existing output symlinks, special files, directories, and aliases between the v1 and v2 destinations are rejected before removing either report.
Debug and profile runs may help diagnosis; `ao measure performance` rejects sanitizer profiles.
Acceptance evidence uses `release` unless the reviewed question explicitly concerns another supported build mode.

## Report contract

The JSON report records:

- source revision and whether the worktree is dirty after a portal build, or `unverified` for `--no-build`;
- compiler, build mode, platform, and governed ICU version;
- warm-up and measured-sample counts; and
- capability, scenario, dataset, input cardinality, median, and p95 for every measurement;
- policy and locale only when those dimensions affect the measured capability; and
- an optional named byte metric when the workload produces meaningful retained or generated bytes; and
- an optional `allocation_metric` recording the scope, sample count, successful C++ allocation calls, and requested bytes from a separate untimed diagnostic operation.

The current schema identifier is `aobus-performance-review/v2`.
Ordering rows use the optional byte metric for distinct generated keys rather than every attempted generation.
Completion-alias rows omit locale because alias derivation is independent of the presentation locale, and they report snapshot alias bytes only for scenarios that materialize them.

The sampler sorts measured durations, uses the upper middle observation for the
median when the sample count is even, and uses the nearest-rank 95th percentile.
These are sample summaries, not confidence bounds or worst-case latency.

Keep before/after reports outside the repository, normally under `/tmp` on Linux or the local temporary directory on Windows.
Review both absolute latency and the relative delta.
Binary or dependency size may be reported alongside the timings, but it does not override correctness or an observed latency regression.

When a performance result justifies a code or architecture choice, summarize the stable workload and both platform results in the proposal or review record.
Do not check machine-specific raw reports into the repository.

Proposal-specific thresholds remain with that proposal while it is being evaluated.
An accepted long-term upgrade gate belongs in a scoped section of this guide; any separate decision record links here and retains rationale rather than duplicating the threshold table.

## Design-audit workloads

The opt-in audit filters use the same report format and honor `--samples` and
`--warmups`. Each reporting case writes one complete report, so run each filter
separately with its own output path; a second reporting case in one run fails.
Direct executable runs need an existing parent directory and a fresh path.
For example, on Linux:

```bash
AOBUS_AUDIT_OBSERVATIONS=1000 ./ao measure performance --filter 'PerformanceReview - graph bursts*' --samples 40 --warmups 2 --output /tmp/observations.json
AOBUS_AUDIT_COMPLETION_HISTORY=200000 ./ao measure performance --filter 'CompletionVocabularyBaseline - *' --samples 40 --warmups 2 --output /tmp/completion-history.json
AOBUS_AUDIT_QUERY_ATOMS=512 ./ao measure performance --filter 'PerformanceReview - query expression*' --samples 40 --warmups 2 --output /tmp/query-boundary.json
./ao measure performance --filter 'PerformanceReview - query completion analyzer edits' --samples 40 --warmups 2 --output /tmp/query-completion.json
./ao measure performance --filter 'PerformanceReview - partitioned projection rebuild and smart-list scan' --samples 20 --warmups 1 --output /tmp/parallel-pipeline.json
```

On Windows, set the corresponding environment variable before `ao.bat measure performance`
and write reports to the guest's local temporary directory.

- The observation fixture withholds Player's owner executor while a producer
  emits graphs with 32 nodes and 128-byte ordinary node names. It measures
  producer enqueue time and total owner drain time separately, asserts one
  pending delivery and one coalesced quality notification, and checks the final
  graph. Repeat at 100, 1,000, and 10,000 observations. The pending-payload byte
  metric counts one retained graph regardless of burst length and is a lower
  bound; allocator and wrapper overhead need a heap profile. Drain p95 describes complete batches, not
  individual callback latency. This fixture does not directly withhold Engine's
  non-realtime event worker or exercise ordered terminal events. Deterministic
  Player regressions separately withhold that worker, delay outward publication,
  race subscription retirement with delivery, and interleave a playback failure.
- The completion fixture fixes 50,000 live tracks and 93,674 aggregate values,
  while the history variable adds unused append-only dictionary entries.
  Compare zero, 200,000, and 1,000,000 retired values. Cold timing starts after
  invalidation and includes the production snapshot rebuild and aggregate
  materialization; fixture creation and invalidation delivery are outside it.
  Warm-up rebuilds also warm process-wide ICU state, so this is an invalidated
  snapshot measurement, not first-process startup. Other vocabulary rows
  measure subsequent materialization. Cached lookup samples each time one
  request, rather than averaging a batch of requests before computing p95.
  These rows are separate from the ordering-key completion vocabulary gate below.
- The query fixture covers adjacent atoms, binary expressions, parentheses,
  quoted text, and scalar lists. The input parameter counts atoms, nesting
  levels, quoted payload bytes, or list elements according to the shape; the
  report also records actual input bytes. Preparation is outside timing.
  Parsing includes the initial normalization. Admitted inputs additionally time
  renormalization, query and format compilation including temporary-plan
  destruction, serialization, and AST retirement. Rejected inputs omit phases
  that did not execute. Total duration includes timing bookkeeping. Probe both
  sides of structural and byte limits, as well as much larger rejected inputs;
  parser correctness tests remain the authority for expected admission.
- The query completion analyzer measures individual calls to `analyzeQueryCompletion`
  for a typed field operator, a standalone tag, and compound predicates with
  end-of-input and mid-input cursors. Input cardinality is the full input byte
  count. Context assertions and destruction of the returned result are outside
  the timed region; runtime vocabulary lookup and rendering are not measured.
- [`ParallelPipelineBaselineTest.cpp`](../../../test/perf/baseline/ParallelPipelineBaselineTest.cpp)
  compares serial versus `ChunkRunner`-partitioned full projection rebuilds
  (`Albums` and `Songs` presets) and `SmartListEvaluator` membership scans
  (match-all, comparison-heavy, and caseless substring predicates) across
  synthetic datasets from 1,024 to 100,000 tracks, verifying exact sequence
  equivalence outside the timed region.

### Classical metadata baseline

Before changing the cold metadata layout, run the opt-in production-path workload:

```bash
./ao measure performance --filter 'ClassicalMetadataBaseline - *' --samples 20 --warmups 1 --output /tmp/classical-before.json
```

[`ClassicalMetadataBaselineTest.cpp`](../../../test/perf/baseline/ClassicalMetadataBaselineTest.cpp) seeds deterministic 10,000- and 100,000-track libraries in one transaction with a pinned 2 GiB map.
Fixture construction and durable edits are outside the clocks.
Each performance has ten movements; there are 128 work texts, 32 soloist texts, 16 composer texts, and distinct albums per performance.
Every track carries work metadata and one typed credit in each of Conductor, Ensemble, and Soloist.
Each library is measured over its full source and its first tenth (1,000 or 10,000 candidate tracks), without replacing the underlying library.

- Query rebuilds compile and evaluate `$work` and `$soloist` equality and caseless substring predicates through `SmartListSource`/`SmartListEvaluator`, with `$year` equality as the hot-only control.
  Each rebuild creates a fresh batch dictionary cache and checks the exact resulting membership.
- Fresh projections measure Work/Title and Soloist/Title sorts, with Title-only sorting as the hot-only control; projection retirement is outside timing.
  A separate source-reset row measures Work grouping and the fixed pre-format Composer/Work/Year/Album/Movement/DiscNumber/TrackNumber/Title chain.
  Keep this chain unchanged for a like-for-like after comparison rather than silently adding future preset terms to the baseline.
  Fixture-specific arithmetic oracles verify every projected ID in order outside timing; they do not call production comparators or read back sort keys to compute the expectation.
- A single-row Soloist edit is committed outside timing, then an `UpdateRange` is delivered into a Soloist-sorted projection, both directly and through a Work-filtered source.
  The dataset label records the projection row count separately from the candidate count; the filtered projection contains only the matching work's tracks.
  The timing includes synchronous source delivery, any filter re-evaluation, and projection update, not authoring or commit latency.
  Independently derived source membership, known filtered cardinalities, and the complete projection order are checked before updates and after every delivered update, outside timing.
  This includes all unaffected IDs, not only the changed row's endpoint; operation counters verify no full projection or membership-index rebuild replaces the incremental path.
- A byte-only row records the freshly seeded library's database high-water allocation before the update workload, not live payload bytes or projection heap.

The dataset label records `page-cache=seeded-warm`: seeding and warm-ups leave mapped database pages resident.
This is cold-_metadata_ access with fresh derived caches, not a cold OS page-cache or first-process-start measurement.
No global cache drop is performed.
Retain the command, CPU/load conditions, source diff and untracked-source hashes with the raw report, and repeat the same workload after the format change.
The single-entry category fixture remains separate from the cardinality workloads below; their latencies are not interchangeable.

### Performance-information workloads

Run the new feature case separately, with its own report:

```bash
./ao measure performance --config release --filter 'PerformanceMetadataBaseline - *' --samples 20 --warmups 1 --output /tmp/performance-metadata.json
```

[`PerformanceMetadataBaselineTest.cpp`](../../../test/perf/baseline/PerformanceMetadataBaselineTest.cpp) records 56 rows over 10k/100k libraries.
Its mixed fixture cycles absent, year-only, year-month, and full dates, and lists of 0, 1, 8, and 32 members.
Full and first-tenth sources measure date equality/range/existence, member-name equality/substring, and fresh RecordingYear/RecordingDate/Title projections.
Fixture arithmetic checks complete query memberships and projected orders outside timing; date expectations do not use the production parser, formatter, or comparator.
Four equal-sized quarter sources additionally isolate each exact list length with a substring miss and a fresh hot Title projection.
The miss literal is independently absent from the complete name pool, forcing member traversal rather than an unresolved dictionary-equality shortcut.
Quarter-source expectations retain global seed indices, not compressed candidate positions.
Every sample uses fresh derived caches; seeding, validation, durable edits, and projection retirement remain outside timing.

The database-high-water rows describe allocated page extent.
The structural performance-block rows count expected `4 + 12 * memberCount` payloads for present blocks, not measured live payload or heap.
Neither metric proves absence of list materialization: allocation-call-path and projection-memory evidence are separate requirements.
Verify that an allocation profiler records the C++ workload PID, not merely a portal launcher; inherited trace descriptors can be lost across exec/subprocess boundaries.

Run incremental member-filter delivery separately:

```bash
./ao measure performance --config release --filter 'PerformanceMetadataIncrementalBaseline - *' --samples 20 --warmups 1 --output /tmp/performance-incremental.json
```

[`PerformanceMetadataIncrementalBaselineTest.cpp`](../../../test/perf/baseline/PerformanceMetadataIncrementalBaselineTest.cpp) records 16 rows from independent homogeneous 10k/100k libraries with baseline list lengths 0, 1, 8, and 32.
A member-inequality filter initially selects every track, including empty lists.
Changing the first track's leading name to the filter literal removes exactly one row; restoring its template reinserts it.
The length-zero control temporarily gains one credit for the removal state.
Each sample times only one upstream `UpdateRange` delivery through the real filtered source and a hot Title projection; durable edits and counterpart deliveries remain untimed.
Reversed source order distinguishes full source-membership expectations from independently known Title order.
Complete sequences are checked after every delivery, and counters require incremental projection updates without full projection or membership-index rebuilds.
These controls are not the mixed-fixture quarter sources above, and their timings do not measure authoring or commit latency.
A direct profiling run of a built, hashed executable must retain its exact environment and resolver identity.
Keep such instrumented diagnostic runs separate from acceptance timing and distinguish requested allocation bytes, live call-path-attributed bytes, steady retained ownership, RSS, and mapped database pages.

### Credits cardinality and allocation workloads

```bash
./ao measure performance --config release --filter 'CreditsBaseline - *,PerformanceAllocation - *' --samples 20 --warmups 1 --output /tmp/credits.json
```

[`CreditsBaselineTest.cpp`](../../../test/perf/baseline/CreditsBaselineTest.cpp) records 104 rows:
100 sampled operations and four fixed-object size observations. Its 10k-track fixtures cover
empty, single, and many-entry lists, the four performance kinds, duplicates, and nonfirst roles.
Operations exercise physical first-entry extraction, compact rows, member predicates, first-name
projections, fresh/cached completion vocabularies, and scoped replacement, clear, and NoOp.
Typed readback verifies each target's retained segments, unaffected tracks, date/title preservation,
and revision/publication behavior. Size rows use actual `TrackRow`, sort-key, order-entry, and
dictionary-cache entry types; they exclude arena payloads and hash-table buckets.

Each sampled operation also runs one separate untimed allocation observation. The standalone
executable replaces C++ allocation operators, including aligned, sized-delete, and nothrow forms,
and counts successful calls and requested bytes process-wide during that window, including writer
threads. Setup, validation, retirement, and post-reply cleanup are outside the window. Concurrent
unrelated work can contribute; this is not call-path attribution. Native allocators, `malloc`,
`realloc`, mapped pages, and DSOs bypassing these replacements are excluded. Requested bytes do
not measure allocator overhead, retained/peak heap, or RSS. The non-reporting `PerformanceAllocation`
case verifies direct and worker allocation paths and may accompany this one report writer.

Counters are disabled during timing, but allocation dispatch still passes through the replacement
operators. Compare equally instrumented binaries with the same configuration. Historical workload
labels remain stable for comparison; they do not retain removed product APIs or query aliases.

### Process-cold alias diagnostic

The default review's `first-kana-use` and `first-han-use` rows may be warm.
For a first transform in a fresh process, run the cold-alias case alone,
once per input kind, because ICU state persists for the whole process:

```bash
AOBUS_PERF_COLD_ALIAS_INPUT=kana ./ao measure performance --filter 'PerformanceReview - first completion alias*' --samples 1 --warmups 0 --output /tmp/cold-kana.json
AOBUS_PERF_COLD_ALIAS_INPUT=han ./ao measure performance --filter 'PerformanceReview - first completion alias*' --samples 1 --warmups 0 --output /tmp/cold-han.json
```

The result is a one-shot observation, not a percentile or a machine-wide cold-cache measurement.

### v1 baseline cases

`PerformanceBaselineTest.cpp` writes the `aobus-performance-baseline/v1`
payload to `AOBUS_PERF_BASELINE_JSON`. Its fixed workloads ignore `--samples` and
`--warmups`. The portal still requires one v2 report, so pair these cases
with exactly one v2 case and run the workload serially:

```bash
AOBUS_PERF_BASELINE_JSON=/tmp/baseline-v1.json ./ao measure performance --filter 'PerformanceBaseline - *,PerformanceReview - ordering and completion-alias workloads' --output /tmp/baseline-v2.json
```

The separately named `CompletionVocabularyBaseline - *` case is not part of
`PerformanceBaseline - *`; run it with its own filter and output path rather
than adding a second v2 writer to this run. The v1 report is written only when
every selected case passes, and the
portal validates its shape, but not that every expected benchmark ran: check the
benchmark names and the 10k/100k/1M scales before comparing.

The scale fixtures seed a 2 GiB pinned library in one transaction, so
`library_build` includes a single commit. Compare only runs that use the same
fixture method, on the same host, with optimized builds.

### Evidence discipline

A fast workstation establishes an observed result on that workstation only.
Record CPU, compiler, build settings, source identity, competing load, and sample
counts, and run timing workloads serially without concurrent builds or profilers.
For a dirty tree, preserve its diff and hashes of untracked source files outside
the repository alongside the report. Profile allocation separately: whole-process
peak heap can include fixture construction, while allocation-call-path attribution
can include long-lived caches and does not by itself identify temporary bytes.

Before accepting a change, state an interaction budget and retain headroom for
slower hardware. Explicit 3x and 5x latency sensitivity calculations can expose
risk but are hypothetical projections, not measured low-end CPU results.
A VM sharing the workstation CPU adds native-platform evidence, not independent
weak-hardware evidence. Unbounded memory growth requires a
retention decision regardless of how quickly a finite batch drains.

## Locale-aware ordering gate

[Decision 0013](../../decision/0013-adopt-icu-collation.md) adopts the ordering
workload in this guide as the review gate for an ICU upgrade or a material
change to text-key derivation.

Acceptance evidence uses Release/IPO, one unmeasured warm-up, and twenty
measured samples on Linux and native Windows. The authoritative synthetic
matrix contains 10,000 and 50,000 rows for ASCII, Latin-diacritic, and mixed-CJK
text. The optional repeated-library workload is supplemental and must not
replace that matrix.

The full rebuild models Artist grouping followed by Title ordering. It includes
dictionary-cache lookup, locale-independent group identity, article-adjusted
group order, locale order for inline titles, `StringArena` interning and
deduplication, and final comparator sorting. The byte baseline uses the
production caller-owned scratch/arena path. For continuity with the acceptance
review, the ICU measurement also includes the independently required Unicode
identity fold while the byte baseline retains ASCII identity; this deliberately
overstates the cost attributable to collation and must remain the comparison
convention.

Future reviews must satisfy every row on both platforms:

| Workload                   | Median budget | p95 budget |                Relative or key-byte budget |
| -------------------------- | ------------: | ---------: | -----------------------------------------: |
| 50k full rebuild           |         50 ms |      75 ms |      At most 3.0x the same-run byte median |
| One-row update over 50k    |          5 ms |      10 ms |                       Absolute budget only |
| Completion vocabulary      |          2 ms |       5 ms |                       Absolute budget only |
| Warm collator construction |          1 ms |       2 ms |        One construction per startup locale |
| Unique generated key bytes |           N/A |        N/A | At most 1.5x the matching byte-key fixture |

Arena-backed workloads derive the byte metric from new `StringArena` interns;
vocabulary workloads deduplicate equal binary keys before summing them. It must
not be replaced with the sum of every generated key attempt. The timing budgets
are review criteria over the structured report, not Catch2 assertions; a result
outside a budget requires investigation and an explicit review decision rather
than a flaky test threshold.

## Completion-transliteration gate

An ICU upgrade or material alias-derivation change runs the completion-alias
workload on Linux and native Windows with Release/IPO, one warm-up, and twenty
samples. Its synthetic CJK fixture has 5,155 tracks with 1,619 distinct Han
values plus repeated Kana and mixed-script values.

Investigate a 50k ASCII median above 1.10x the same-run disabled policy, a CJK
snapshot p95 above 100 ms, a cached lookup p95 above 1 ms, or a process-cold
transform above 100 ms. These are review budgets, not test assertions. Policy
construction performs no transform lookup, so ASCII-only startup does not pay
the first-use cost.

## Validation

Use the [standalone tooling runner](test-suite.md#tooling-and-lint-fixtures)
while iterating on the portal command. Validate command changes with
`./ao check --extend` on Linux and `ao.bat check --extend` on Windows.
Changes to benchmark C++ or measured production code follow the
[normal completion policy](validation-and-review.md#validation).

Cross-platform claims require the equivalent native Windows run.
The benchmark itself must assert only fixture integrity and observable semantic invariants; elapsed-time regressions remain review decisions rather than flaky Catch2 thresholds.

## Troubleshooting

If the declared artifact is missing after `--no-build`, rerun without that flag so the portal builds the selected target.
If results vary widely, increase the measured sample count and check for unrelated machine load before changing the workload.
Do not remove outliers manually; the report's median and p95 are calculated from the complete measured sample set.

## Implementation map

- [`script/ao/command/measure.py`](../../../script/ao/command/measure.py) owns measurement CLI arguments; [`script/ao/portal/performance_review.py`](../../../script/ao/portal/performance_review.py) owns performance build/run selection, metadata injection, report provenance, and summary output.
- [`test/perf/baseline/`](../../../test/perf/baseline) contains the standalone Catch2 workloads.
- [`test/perf/report/`](../../../test/perf/report) contains shared report support and `PerformanceReportTest.cpp`, whose cases run in the core suite.
- [`test/tui/TrackTableBenchmark.cpp`](../../../test/tui/TrackTableBenchmark.cpp) and [`test/tui/LibraryControllerBenchmark.cpp`](../../../test/tui/LibraryControllerBenchmark.cpp) form the standalone `ao_tui_bench` target: allocation-bound TUI render, view-reload, row-window, and paging-frame micro-benchmarks, including installation while a commit awaits publication, that link mimalloc to mirror the shipping terminal allocator. It stays manual and is built explicitly and run directly, never by the ordinary or sanitizer test suites. Its registrations are part of the same content audit as every other test source.
- [`test/script/test_cli.py`](../../../test/script/test_cli.py) and [`test/script/test_build_env.py`](../../../test/script/test_build_env.py) protect command registration and native-environment classification.

## Related documents

- [Optimized builds](../optimized-builds.md) owns Release/IPO and profiling flavor roles.
- [Test suites](test-suite.md) owns native Bazel selections and the broader `ao check` scope.
- [Validation and review](validation-and-review.md) owns the normal completion gate.
