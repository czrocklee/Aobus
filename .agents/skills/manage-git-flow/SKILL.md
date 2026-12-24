---
name: manage-git-flow
description: Load before Git or PR mutations in Aobus, including creating branches, committing, rewriting history, pushing, or updating pull requests. Skip read-only status, diff, and log inspection.
---

# Manage Aobus Git flow

Preserve unrelated work and the user's chosen history. Use a topic branch
unless asked otherwise. Keep independently useful changes separate; a lower
commit count is not a reason to squash.

## Amend or add a commit?

When authorized to commit, amend your own unpublished commit for a follow-up
with the same intent. On an agent-managed topic branch or PR, permission to
commit **and** publish also covers amending your own published commit for that
purpose, including review fixes. If a commit is authorized but a rewrite isn't,
add a commit.

An explicit amend or squash request covers the specified changes only. Get
explicit approval to fold in unrelated work, rewrite another contributor's
commits, or discard unexpected remote work. Never rewrite the default branch.

Before rewriting published history, record the intended range and the remote
OID you observed. Check which commits the rewrite would displace. A lease
protects against changes **after** that observation, not work already at the tip.
Bind the push to that OID. If the lease fails, inspect the remote change rather
than weakening the lease.

```bash
git push --force-with-lease=<remote-ref>:<observed-remote-oid> <remote> <local-ref>:<remote-ref>
```

## What needs separate approval?

Cleanup alone doesn't authorize staging, committing or publishing.
Destructive `checkout`, `restore`, or `reset` operations require explicit approval.
If a hook blocks or resets an operation, stop and report it. A bypass requires
explicit permission for that operation alone; never disable hooks persistently.
Permission to commit, push, or manage a PR does not extend to merging or
changing repository rules.

## Prepare the review

Follow the [commit conventions](../../../doc/development/commit-message.md) and
[review guidance](../../../CONTRIBUTING.md#prepare-a-review). With `gh pr create --body`
or `--body-file`, apply the [PR template](../../../.github/pull_request_template.md)
by hand. Monitor CI for the current `HEAD`, not a superseded run.
