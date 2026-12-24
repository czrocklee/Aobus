# Writing and maintaining documentation

Documentation serves reader tasks and non-local contracts, not a prose mirror of the codebase.
The [documentation home](../README.md) is the reading entrance; this page governs authoring, review, and removal.

## Admission and removal

Admit a page or section into `doc/` only when it satisfies all three conditions:

1. **Reader trigger:** a real reader — a user completing a task, a consumer of a command, language, format, or protocol, an engineer changing a cross-object or cross-thread boundary, or a contributor running a repository workflow — needs the answer before acting and cannot get it faster from `--help`, a single header, or `grep`.
2. **Irreducible to local code:** the fact is not self-evident from one declaration, function, widget, schema struct, or script. `doc/` owns external and persisted surfaces, cross-boundary ownership/concurrency/lifetime invariants, contributor workflows, and high-reversal-cost decisions.
3. **Single owner:** each detailed rule has one authoritative home across code and `doc/`. Other pages may route to it in one sentence; never maintain a second condition list, compatibility table, or exception inventory.

Keep the following out of `doc/`:

- **Single-class, widget, or script walkthroughs:** constructor overloads, member defaults, clamp bounds, timer intervals, cell or pixel budgets, internal `script/ao/` modules, Starlark helper plumbing, and individual lint AST branches. Keep local API preconditions on the owning header declaration.
- **Bugfix scar tissue:** branch-level prose added for individual edge cases. Lock the behavior in a unit test, and comment beside the branch only when the [comment rules](coding-style.md#comments) admit it.
- **Standing code and test ledgers:** `Implementation map` and `Test map` lists of `.cpp` and `*Test.cpp` files. `BUILD.bazel`, `grep`, and test names own symbol discovery; name at most an owning directory or entry header when orienting a subsystem.
- **Duplicated mechanical inventories:** UI copy owned by [`root.txt`](../../app/i18n/catalog/root.txt) and [`MessageInventory.def`](../../app/i18n/include/ao/i18n/MessageInventory.def), in-process C++ struct/enum layouts, internal `ConfigStore` writer classes, and mirrors of `BUILD.bazel` or [`guardrails.py`](../../script/ao/portal/guardrails.py), unless an external consumer authors the surface or `./ao check docs` couples to it.
- **Defensive negative disclaimers:** notes in `system/` or `reference/` about what an individual unit test does not prove, or repeating global layer rules in leaf pages. Keep single-test limits in the test file, harness or probe coverage boundaries in `development/`, and layer rules in the [system overview](../system/overview.md).
- **Historical diffs and host-private setup:** transitional phrasing relative to older code (`now`, `still`, `no longer`) outside upgrade/compatibility rules or `decision/`, and personal hosts, accounts, VM paths, or sync scripts (which belong in home skills, PRs, or ignored `doc/plan/`).

Documentation is not an append-only ratchet. Remove pages and sections that fail the admission rule, preserving any genuine external or cross-boundary guarantee in its single owning page.

## File boundaries

Each pillar answers one reader question without duplicating another pillar:

- `user/` explains supported end-user workflows in interface and command-line terms. Never expose C++ types, executor mechanics, unreleased development slices, or full syntax inventories.
- `reference/` defines exact external, user-authored, or persisted surfaces: CLI and TUI commands, query and format grammars, stored schemas and compatibility rules, OS/IPC protocols, and supported media/channel conventions. Exclude in-process-only C++ DTOs and internal writer registries.
- `system/` defines the [code-layer model](../system/overview.md) and cross-object contracts: state authority, boundary protocols, thread/executor affinity, reentrancy, failure recovery, and ordered teardown. Give each contract domain one cohesive page; never split one mechanism into separate architecture, specification, and values files.
- `development/` covers build, platform setup, testing, linting, localization, schema/format maintenance, dependency governance, and coding/naming standards. Do not restate `system/` contracts as prose review checklists or narrate internal tooling implementation.
- `decision/` records why high-reversal-cost choices were made, which alternatives were rejected, and what costs were accepted. Decisions never own current behavior.

Keep project docs machine-independent with generic examples and no home-directory links. When a frontend's support status changes, align the root `README.md`, `development/`, `user/`, `system/frontend/`, and `reference/` in the same change.

Extend an existing page when it answers the same reader question. Split only when a substantial contract has an independent lookup audience; delete material that fails admission rather than merging bloat into a neighboring page. Keep hub `README.md` pages concise (a brief model plus task routing) and collapse single-page `system/` subdirectories into their parent (`reference/` may retain single-page domain directories when disambiguating shared names such as `command.md` or `session-state.md`).

## Facts and evidence

Verify every claim, command, default, schema version, and example against live source, tests, and assets. In user guides, verify interface labels against [`root.txt`](../../app/i18n/catalog/root.txt) and the frontend code that places them. Distinguish source inspection from executed or native UI evidence during review.

When documentation and code disagree, determine whether the code has a bug before editing the contract. Never silently weaken a normative safety or compatibility rule to match broken behavior; report the conflict instead. If the contract stands above a known gap, describe the observable gap beside it under **Known limitation:** with any verified workaround, keeping reproduction logs in the PR or issue. Keep each negative constraint beside the guarantee it qualifies.

During multi-file consolidations, maintain a temporary ledger outside the checkout recording each source contract, its destination or removal reason, and affected inbound links.

## Writing a page

Write in concise English with headings chosen to fit the subject. Never add boilerplate sections (`Code boundary`, `Implementation map`, `Test map`, or `Persistence` sections that merely state nothing is persisted).

- **Active subject, concrete verb:** make the responsible object, thread, or caller the subject (`PlaybackService serializes observer-issued commands`), not abstract noun chains.
- **Controlled normative verbs:** reserve `must`, `must not`, `never`, and `may` for real invariants whose violation breaks correctness, safety, or compatibility. State ordinary facts in plain indicative prose.
- **Current state only:** describe what the system does, not how it changed from a previous design.
- **Structure over prose walls:** present grammars, state transitions, precedence rules, thread affinities, and frontend differences as compact tables, fenced blocks (always with language labels), or ordered steps. Do not re-narrate table rows in surrounding paragraphs.
- **Task-first user steps:** state the outcome, lead with the common action and visible result, branch only platform-specific steps, and keep recovery guidance focused on actions the user can actually take.

Every non-entry page under `doc/` must be reachable from [`doc/README.md`](../README.md) and linked directly from its hub:

- `user/`, `reference/`, and `decision/`: `<pillar>/README.md`.
- `system/`: `system/README.md` for top-level pages, or `system/<subsystem>/README.md` for subsystem pages.
- `development/`: `development/README.md`, [`development/test.md`](test.md), or [`development/linting.md`](linting.md).

If a page ends with `## Related documents`, include only a link list (with optional brief inline annotations or nested link lists) through the end of the file. When moving, merging, or deleting a page, update all inbound links, anchors, and doc-path comments across `doc/`, root docs, `.agents/skills/`, headers/sources, and scripts; never leave redirect stubs behind.

## Proposals and decisions

Ordinary changes require neither a design proposal nor a decision record. Keep local work-in-progress notes in ignored `doc/plan/`; tracked documents must never link into `doc/plan/`. If a tracked proposal is ever introduced for an unimplemented change, mark it visibly non-current at the top, link the live baseline, and retire it into the owning current contracts once implemented.

Create a record under `decision/` only when reversing a choice would be expensive and future maintainers are likely to revisit the rejected alternatives. Keep each record focused on context, the decision, concrete reasons alternatives failed, and accepted consequences — link `system/` and `reference/` for current mechanics instead of copying them, and do not invent historical decisions or widen scope from later code alone. Records may be condensed to strip implementation diaries or duplicated current specs while preserving original decision scope, rejected alternatives, and unimplemented forward constraints; retire obsolete intermediate stepping stones cleanly or record explicit supersession when a later decision replaces part of an earlier mechanism.

Front matter is optional and unneeded on ordinary pages. When present under `doc/`, keys must be flat scalars with unique lowercase `id` values (`a-z0-9` separated by `.` or `-`) and valid `status` tokens.

## Validation

Run both checks from the repository root after formatting changed Markdown with `./ao format <paths>`:

```bash
./ao check docs
./ao check format --docs
```

Both commands discover Markdown under `doc/` (excluding `doc/plan/`), `.agents/skills/`, `tool/`, `core/`, `app/`, `frontend/`, `testing/`, and `asset/`, plus root `README.md`, `AGENTS.md`, and `CONTRIBUTING.md`. The checks skip the top-level `test/`, `bazel/`, and `script/` trees but include Markdown in component test directories. They do not validate inline-code paths or fetch external URLs.

`./ao check docs` validates optional front matter under `doc/`, local file links, heading/HTML anchors, reference-style links, the ban on `doc/plan/` links, reachability from `doc/README.md`, direct hub links, trailing `## Related documents` structure, and the [naming-checker vocabulary coupling](lint/naming-checks.md) against `script/ao/portal/name_audit.py` and `tool/lint/`. Mechanical validation never proves factual accuracy; verify behavior against source and tests.

`./ao check docs` requires each `.agents/skills/<name>/SKILL.md` to be valid UTF-8 with or without a BOM. Its YAML front matter must have unique keys, nonblank strings for `name` and `description`, and a `name` matching the directory. A plain `<<` is a string, not a merge directive.

Use `<verb>-<noun>` directory names and omit client-specific UI files. Aim for a 120–240 character description and check intended requests, near misses and retired routes. Disable automatic invocation only for explicitly invoked skills or those required by `AGENTS.md`. Non-Markdown files change [CI routing](ci.md#ci-routing); follow the applicable [validation requirements](test/validation-and-review.md#validation).
