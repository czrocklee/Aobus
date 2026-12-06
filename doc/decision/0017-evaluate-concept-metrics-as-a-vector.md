# Decision 0017: evaluate concept metrics as a vector

Aobus evaluates structural concept metrics together as one comparative vector alongside concrete ownership and capability gains rather than giving any single counter an independent veto.

## Context

Reproducible concept metrics — public declarations, dependency edges, named
construction hops, header include weight, and rebuild fan-out — make structural
complexity visible during architectural refactors.
An initial review rule treated every primary metric as an independent pass/fail
veto, but correlated counters can move in opposite directions when splitting a
false abstraction or moving a declaration to its real owner.
In the runtime debloat refactor, application declarations fell by 164,
dependency edges by 228, p95 include weight by 32.5 KB, and p95 rebuild fan-out
by 73 TUs while every named construction chain shortened, even though median
header include weight rose by 564 B and Core median fan-out rose by 2 TUs.

## Decision

Reviewers evaluate the complete concept-metric vector alongside concrete
ownership, capability, and behavioral changes; no individual counter is an
automatic veto.
Every material regression on a comparable build must still be reported,
explained, and removed when caused by avoidable coupling.
A change is accepted only when its architectural improvement clearly outweighs
local metric costs.

## Alternatives considered

- **Keep an independent hard veto per metric:** rejects genuine ownership and boundary improvements whenever one median counter ticks upward and incentivizes optimizing for individual numbers rather than architecture.
- **Drop quantitative concept measurements:** loses objective visibility into header bloat, transitive edges, and rebuild fan-out that prose review misses.
- **Collapse all counters into one weighted score:** hides concrete regressions behind arbitrary weights and substitutes a synthetic scalar for design judgment.

## Consequences

- Architectural reviews require explicit engineering judgment over comparable before-and-after vectors instead of a mechanical threshold check.
- Local regressions remain visible in review tables rather than averaged away, and changes with vague ownership gains or unexplained metric growth are rejected.

## Related documents

- [Concept metrics](../development/concept-metrics.md)
- [Design review](../development/design-review.md)
- [Validation and review](../development/test/validation-and-review.md)
