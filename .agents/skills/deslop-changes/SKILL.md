---
name: deslop-changes
description: Use for deslop, patch cleanup, or finding unnecessary complexity and interface drift after repeated edits to code, tests, or docs. Not for general PR or documentation reviews, lint-only work, or build-failure diagnosis.
---

# Deslop a change

**If we had known the final requirements from day one, what would we never have written?**

Take the requirements from the user's goal or the PR description. Review the
whole patch against its intended base, including relevant unpublished work in
a local review. Limit cleanup to complexity the patch introduced or made
obsolete. A whole dependency chain can outlive its purpose. Removing it may
justify a larger diff.

**What would we lose?**

What does this [abstraction](../../../doc/development/design-review.md#evaluating-abstractions)
let callers ignore? [Where would that responsibility go](../../../doc/development/design-review.md#reviewing-simplification)?
What can change between two [runtime checks](../../../doc/development/test/scope.md#runtime-checks)?
Could a catch or fallback make [a failed operation](../../../doc/system/failure-and-reporting.md#outcome-channels-and-recovery-authority)
look successful to the caller?
Which regression would go undetected [without this test](../../../doc/development/test/scope.md#removal)?
What would become harder to understand, change, or verify?

If the patch drops a guard, test, or documented guarantee, show what still
protects the behavior or which agreed requirement superseded it. Otherwise,
report what callers lose. Rewriting tests and docs to match the implementation
does not establish intent.

## Review or edit

For a review, a bare skill name, or an ambiguous request, report without
editing. There is no deletion quota. “No findings” is a valid result.
For each finding, cite the line or removed hunk, evidence, and smallest safe change.
Consult [write-tests](../write-tests/SKILL.md) or [write-docs](../write-docs/SKILL.md)
for findings about tests or docs, even in a read-only review.

An explicit cleanup request authorizes behavior-preserving edits to the patch.
Leave untracked user work alone. Get agreement before changing behavior or a
public contract. Cleanup alone does not authorize staging, committing, or publishing.

[Validate the revised patch](../../../doc/development/test/validation-and-review.md#validation)
and distinguish what you ran from what you inspected.
