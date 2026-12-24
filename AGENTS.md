# Aobus

[Development](doc/development/README.md) · [Testing](doc/development/test.md) · [Product contracts](doc/system/README.md)

## Scope

- Reviews, diagnosis and [coverage measurement](doc/development/test/coverage-workflow.md#generating-and-inspecting-coverage) are read-only unless edits are requested. Preserve the reproducer and build tree during diagnosis.
- Keep [cleanup](doc/development/design-review.md#reviewing-simplification) within the patch and get agreement before changing behavior or public contracts.
- Preserve unrelated edits. Never edit or delete the user's untracked files without explicit permission.
- Run required checks and fix failures within the authorized scope without per-step approval.
- Before Git or PR mutations, load [manage-git-flow](.agents/skills/manage-git-flow/SKILL.md).

## Working agreements

- Write [documentation and agent instructions](doc/development/documentation.md), commit messages and code comments in English.
- Add comments only when the [comment rules](doc/development/coding-style.md#comments) allow them. Fix or remove comments your changes invalidate.
- Keep throwaway files outside the checkout in the system temporary directory.
- Address every review item, including non-blocking ones. Apply valid in-scope improvements or explain why not.

## Verification

- Use [pinned Bazel](doc/development/bazel.md#direct-bazel-without-the-portal) for builds and tests. Run affected targets as you write code and apply review fixes. Default suite: `bazel test //:tests`.
- In [Catch2 filters](doc/development/test/test-suite.md#ordinary-selection-and-focused-filters), escape literal commas as `\,` even inside shell quotes.
- Verify lint fixes with `./ao check lint <paths>` on the scope that reproduced the diagnostic.
- Run `./ao format <changed-paths>` (`ao.bat` on Windows) after editing, before completion checks. Never format files another agent is editing in the same worktree.
- Before a PR becomes ready for review or you deliver a final local commit, complete the [applicable checks](doc/development/test/validation-and-review.md#validation). Run `./ao check --extend` when required or earlier on request.
- Rerun invalidated checks before sign-off. Report remaining failures and validation gaps.
