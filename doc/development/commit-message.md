# Commit message guidelines

Write commit messages for engineers debugging, reviewing, reverting, or bisecting project history.

## Format

Use Conventional Commits:

```text
type(scope): imperative summary
```

Examples:

```text
docs(dev): consolidate testing guidance under dev docs
fix(runtime): stop playback before replacing the active sink
test(gtk): cover detail field outside-click commits
refactor(library): simplify metadata import flow
```

## Types and scopes

Choose the most specific type that matches the change (for example, a documentation reorganization is `docs`, not `refactor`):

- `feat`: user-visible capability or supported behavior
- `fix`: bug fix or behavior correction
- `docs`: documentation-only change
- `test`: test-only or test-infrastructure change
- `refactor`: behavior-preserving restructuring
- `build`: build graph, dependency, or packaging change
- `ci`: continuous-integration workflow or automation change
- `chore`: repository maintenance outside the categories above

Include a scope whenever it locates the affected boundary, omitting it only for genuinely cross-cutting changes:

- **Product layers and frontends:** `core`, `runtime`, `uimodel`, `audio`, `i18n`, `cli`, `tui`, `gtk`, `winui`, `appkit`
- **Build and tooling:** `ao`, `bazel`, `lint`, `ci`, `tooling`
- **Documentation and agent guidance:** `dev`, `user`, `agents`

## Subject

Write a concise single-line imperative summary (`add`, `fix`, `rename`, `remove`, `document`) without a trailing period, naming the technical result rather than review process (`fix(gtk): keep tag editor focus after validation error`, never `address review comments` or `misc cleanup`).

## Body

Omit the body when the diff and subject already state the motivation clearly. Add a factual body when future readers need:

- why the change is necessary
- which tradeoff, migration, or compatibility path was chosen
- non-obvious validation evidence

Never include AI/tool attribution, generated-by trailers, internal work-in-progress plan notes, or co-author trailers unless a human co-author line was explicitly requested:

```text
refactor(runtime): isolate sink reload cancellation

Move cancellation ownership into the reload coordinator so sink replacement and
shutdown share one stop path. Keep the public runtime contract unchanged while
making timeout handling testable without a GTK main loop.
```

## Review checklist

- Type and scope match the changed boundary.
- Subject is imperative, specific, and readable in `git log --oneline`.
- Body explains non-obvious motivation, tradeoffs, or risks without AI attribution or process narration.
