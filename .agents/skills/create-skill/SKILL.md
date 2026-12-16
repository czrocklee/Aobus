---
name: create-skill
description: Create, review, simplify, or reorganize repository Agent Skills (SKILL.md and references) and AGENTS.md instructions. Use write-docs for product and contributor documentation.
---

# Maintain agent instructions

**What would an agent get wrong in this repository without this instruction?**

Lead with the decision the agent needs to make. A good question can replace a
long checklist. Cut routine advice, not permission boundaries, surprising
failure modes, or explicit user constraints.

## Where does the rule belong?

- `AGENTS.md` supplies defaults that must reach every task. Keep essential
  commands and authorization gates inline. A link is not a loaded instruction.
- A skill supplies judgment specific to a task. Merge skills when both the
  user intent and the evidence of success match. If a skill adds nothing to
  guidance the agent already receives, retire it and update its callers.
- [Project documentation](../../../doc/development/documentation.md#file-boundaries)
  owns product behavior, contributor workflows, and `./ao` contracts. Fix a
  missing contract there. Link the exact section from the skill, keeping a
  warning inline when a plausible command can silently give the wrong result.
- Host names, accounts, VM paths, and sync recipes belong in `~/.agents/skills/`.

## Will the right task find it?

Start `description` with the user's vocabulary and distinguish nearby tasks
that belong elsewhere. Aim for 120–240 characters. Match `name` to the
`<verb>-<noun>` directory. Omit client UI files such as `agents/openai.yaml`.
Use `disable-model-invocation: true` only when explicit invocation or a
mandatory root instruction supplies the route.

During consolidation, track facts, destinations, and inbound links outside the
checkout. Verify claims against live sources and use relative Markdown links
with precise anchors. Run the [documentation checks](../../../doc/development/documentation.md#validation)
and parse the YAML between `---` delimiters separately: `./ao check docs`
skips skill frontmatter. Check representative requests, near misses, and any
retired routes. Non-Markdown files leave the [docs-only CI path](../../../doc/development/ci.md#ci-routing) and need
[tooling validation](../../../doc/development/test/validation-and-review.md#validation).
