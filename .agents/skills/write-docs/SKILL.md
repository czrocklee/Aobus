---
name: write-docs
description: Write, move, review, or audit Aobus documentation, including docs in mixed code changes and PRs. Use create-skill for AGENTS.md and skills. Skip code-only work and running existing checks.
---

# Write and review Aobus documentation

**What does the reader need to know before acting, and where would they look?**

Use that question to decide [what belongs in the docs](../../../doc/development/documentation.md#admission-and-removal)
and [which page owns it](../../../doc/development/documentation.md#file-boundaries).
Link to the rule instead of maintaining a second copy. Explain [current behavior](../../../doc/development/documentation.md#writing-a-page)
separately from [proposals and decision history](../../../doc/development/documentation.md#proposals-and-decisions).
Judge the sentence, not the keyword: “leave the value unchanged if the key is
absent” describes current behavior, not history.

## What would a reader lose in this change?

Read each in-scope page in full and check both sides of the diff. For every
removed prerequisite, exception, or guarantee, find where it survives or what
justifies its removal. A limitation alone cannot replace the guarantee it
qualifies. If the code disagrees, investigate which is wrong before changing
the contract.

[Verify claims](../../../doc/development/documentation.md#facts-and-evidence)
against live sources, including commands and examples. For a UI instruction,
check both the [label](../../../app/i18n/catalog/root.txt) and where the frontend
puts it. Distinguish inspection from execution or native UI observation.

Review without editing unless fixes are requested. Report consequences for
readers, not style preferences. For a series, check each commit's claims
against its own tree. For an exhaustive audit, track every
in-scope page outside the checkout, including unchanged pages, and report any
unread ones.

Run the [documentation checks](../../../doc/development/documentation.md#validation).
For moves and deletions, also search for old paths. `./ao check docs` misses
inline-code paths, source comments, and Markdown under `lib/`, `test/`,
`bazel/`, and `script/`.
