# Performance review

This guide covers the standalone Release/IPO performance suite (`//test:ao_perf_baseline`,
`//test:ao_tui_bench` and `//test:gtk_bench_test`), sampling controls, structured JSON reports,
and standing review budgets.
`./ao check` compiles manual performance targets to prevent bitrot without executing them; use
[build guide](../build.md) for optimized build modes and [Windows development](../windows.md)
for native Windows prerequisites.

## Running workloads

Run `./ao measure performance` (`ao.bat measure performance` on Windows) from the repository
root on an idle machine, holding CPU state, build mode (`release` with IPO unless diagnosing
another mode; sanitizer configs are rejected), dataset, and sample counts constant across
before/after runs:

```bash
./ao measure performance
./ao measure performance --samples 40 --warmups 2 --output /tmp/aobus-performance.json
./ao measure performance --no-build
./ao measure performance --library-root ~/Music --library-locale en-US
```

By default, `./ao measure performance` builds `//test:ao_perf_baseline`, runs 1 warm-up and 20
measured samples of `PerformanceReview - ordering and completion-alias workloads`, and emits
median (upper-middle on even counts) and nearest-rank p95 timings:

- **`--no-build` and provenance:** `--no-build` reuses the selected tree's (`-p`) previously
  built artifact and marks report revision provenance `unverified`; omit `--no-build` for
  source-attributed acceptance evidence (staged, unstaged, untracked, or submodule edits mark
  the report dirty).
- **Supplemental real-library ordering (`--library-root`):** opens an existing library read-only,
  copies title/artist strings into memory repeated to 50,000 rows without touching audio files or
  emitting user text, and appends a `library-real` row alongside the authoritative synthetic
  matrix.
- **One v2 report per invocation:** each v2 reporting case writes one complete
  `aobus-performance-review/v2` file, so run opt-in filters in `test/perf/baseline/` separately
  with distinct `--output` paths in `/tmp` (never check machine-specific JSON reports into Git):

| Workload / filter                                                                                   | Purpose and environment controls                                                                                                                                                                                                                |
| --------------------------------------------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `'PerformanceReview - graph bursts*'`                                                               | Player graph-observation producer enqueue vs owner drain (`AOBUS_AUDIT_OBSERVATIONS=100\|1000\|10000`).                                                                                                                                         |
| `'CompletionVocabularyBaseline - *'`                                                                | 50k-track snapshot rebuild and synchronous Quick Filter scans on one retained client. `AOBUS_AUDIT_COMPLETION_HISTORY=0\|200000\|1000000` retired dictionary entries.                                                                           |
| `'QuickFilterPreparationBaseline - *'`                                                              | 50k-track Quick Filter preparation: time to query return, first usable suggestions and final results on a fresh service and after a published title edit. New and existing clients reusing the ready index report return time only.             |
| `'PerformanceReview - query expression*'` / `'PerformanceReview - query completion analyzer edits'` | Query normalization/parse/compile scaling (`AOBUS_AUDIT_QUERY_ATOMS=...`) and mid/end-cursor `analyzeQueryCompletion` latency.                                                                                                                  |
| `'PerformanceReview - partitioned projection rebuild and smart-list scan'`                          | Serial vs `ChunkRunner`-partitioned `TrackListProjection` rebuild/re-sort and `SmartListEvaluator` scans from 1,024 to 100,000 synthetic tracks.                                                                                                |
| `'ClassicalMetadataBaseline - *'`                                                                   | 10k/100k cold-metadata (`$work`, `$soloist`) query rebuilds, sorts, and incremental `UpdateRange` delivery (`page-cache=seeded-warm`).                                                                                                          |
| `'PerformanceMetadataBaseline - *'` / `'PerformanceMetadataIncrementalBaseline - *'`                | Recording-date and multi-credit (0/1/8/32) query, projection, and single-row incremental filter updates.                                                                                                                                        |
| `'CreditsBaseline - *,PerformanceAllocation - *'`                                                   | 10k-track credit extraction, projections, edits, type sizes, and untimed process-wide C++ `operator new` call/byte counts (`allocation_metric`).                                                                                                |
| `'AlacDecodeBaseline - *'`                                                                          | ALAC session open, then a full decode from a fresh session and after rewinding it, over music-like 16-bit stereo, 24-bit stereo, and 24-bit 6-channel streams at native output encoding, with untimed `allocation_metric` counts per operation. |
| `'PerformanceReview - first completion alias*'`                                                     | Fresh-process cold ICU transform (`--samples 1 --warmups 0` with `AOBUS_PERF_COLD_ALIAS_INPUT=kana` or `han`).                                                                                                                                  |
| `'PerformanceBaseline - *,PerformanceReview - ordering and completion-alias workloads'`             | Legacy `aobus-performance-baseline/v1` 10k/100k/1M suite written to `AOBUS_PERF_BASELINE_JSON`, paired serially with one v2 writer.                                                                                                             |

In `CompletionVocabularyBaseline`, `cached-lookup` (limit 8) and `cached-lookup-limit-64` scan
an already materialized aggregate. `after-reset-lookup` times the client's first query after each
reset, including the aggregate rebuild but excluding reset publication.
Compare these synchronous lookups separately from `QuickFilterPreparationBaseline`, where the
service builds an index in the background and `first-usable` can precede the final response.
Neither workload measures widget presentation.

For allocation-bound TUI table rendering, view-reload, row-window, and paging-frame micro-benchmarks linked with `mimalloc`, build and run the manual
`//test:ao_tui_bench` binary (`test/tui/TrackTableBenchmark.cpp` and `test/tui/LibraryControllerBenchmark.cpp`) directly.

For GTK per-keystroke completion, list-model item lookups, and filter commits through real gtkmm
widgets, run
`bazel test --config=release --nocache_test_results //test:gtk_bench_test --test_output=all` on
Linux with GTK enabled and read the `BENCH` lines from the log. Without `--config=release` the
timings come from the default fastbuild, and without `--nocache_test_results` a repeated run
prints the cached log of an earlier one. The manual `//test:ao_gtk_bench` binary needs the owned
Xvfb display and private session bus that only this wrapper starts, so do not launch it with
`bazel run`.

The `quick-filter-icu-*` lines report one fresh service per case over 50k tracks with 5k
numbered Han artists. Repeat uncached runs to compare samples. With filter submission disabled,
the benchmark sends one GTK `insert-at-cursor` signal per character in a burst:

- `zhou`: time from the first edit to the literal and final list-model changes. The benchmark
  checks the mapped alias row, continues typing `jielun` without closing the popup and accepts
  the alias. Model changes need not occupy separate frames and do not measure display latency.
- `zhoujielum`: time from the first edit to final readiness. A separate query **after** timing
  verifies a definitive miss; an empty list alone cannot establish it.
- `owner_max_ns`: longest individual edit or acceptance signal, or nonblocking GLib iteration
  that dispatched work while waiting for readiness and the hit's row allocation. This includes
  unrelated GTK work in the same iteration, not idle waits or total worker time.

## Report contract and evidence discipline

The `aobus-performance-review/v2` JSON report records source revision/dirty status, compiler,
build mode, platform, ICU version, warm-up/sample counts, per-row median and p95 durations,
conditional policy/locale fields, optional distinct/snapshot byte metrics, and optional untimed
`allocation_metric` counts (which replace C++ `operator new`/`delete` process-wide and exclude
`malloc`, `realloc`, mmap pages, and external DSOs).

Never drop outlier samples manually, and never encode wall-clock budgets as flaky Catch2
assertions — benchmarks assert deterministic semantic/oracle invariants outside timed regions,
while latency and memory tradeoffs are evaluated in review with headroom for slower CPUs (noting
that a VM on the same host proves native OS/ABI behavior, not weak-CPU headroom, and unbounded
memory growth requires a retention cap regardless of drain speed).

## Locale-aware ordering gate

Under [Decision 0013](../../decision/0013-adopt-icu-collation.md), any ICU upgrade or material
change to sort-key derivation must run the default ordering workload in Release/IPO (`1` warm-up,
`20` samples) on both Linux and native Windows over the 10k/50k ASCII, Latin-diacritic, and
mixed-CJK synthetic matrix (modeling Artist grouping + Title sort, dictionary cache, Unicode
group-identity folding against the ASCII byte baseline, `StringArena` interning, and comparator
sort). Every row must hold on both platforms (or receive an explicit, investigated review
decision):

| Workload                   | Median budget | p95 budget |                Relative or key-byte budget |
| -------------------------- | ------------: | ---------: | -----------------------------------------: |
| 50k full rebuild           |         50 ms |      75 ms |      At most 3.0x the same-run byte median |
| One-row update over 50k    |          5 ms |      10 ms |                       Absolute budget only |
| Completion vocabulary      |          2 ms |       5 ms |                       Absolute budget only |
| Warm collator construction |          1 ms |       2 ms |        One construction per startup locale |
| Unique generated key bytes |           N/A |        N/A | At most 1.5x the matching byte-key fixture |

Arena-backed rows report newly interned `StringArena` bytes, and vocabulary rows deduplicate
equal binary keys before summing.

## Completion-transliteration gate

Any ICU upgrade or material completion-alias change must run the completion-alias workload in
Release/IPO (`1` warm-up, `20` samples) on Linux and native Windows (50,000 ASCII tracks plus
5,155 CJK tracks with 1,619 distinct Han and repeated Kana/mixed values). The snapshot budgets
apply to `snapshot-materialization`: each sample creates, populates, and destroys a fresh completion
service while reusing the policy, so the warm-up cannot prefill the service's alias cache. The separate
`snapshot-reset` measurement includes publishing a library reset and rebuilding the same service
on unchanged data. It measures reuse and has no independent budget. Investigate before accepting
if any threshold is exceeded:

- **50k ASCII snapshot median:** `> 1.10x` the same-run disabled-alias baseline
- **CJK snapshot materialization p95:** `> 100 ms`
- **Synchronous lookup over the cached CJK aggregate p95:** `> 1 ms`
- **Process-cold first transform (`kana` or `han`):** `> 100 ms` (policy construction itself
  must perform zero transform lookups so ASCII-only startup pays no cost)

## Validation

Iterate on measurement portal scripts with [`//test/script:tooling_tests`](test-suite.md#tooling-and-lint-fixtures),
and validate portal or C++ benchmark changes with `./ao check --extend` (`ao.bat check --extend`
on Windows) per [validation and review](validation-and-review.md#validation).
