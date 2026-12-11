# FastForward acceptance results

Validation used an isolated local Playerbots test server with the matching
3.3.5a world database, DBC and server map data. Runtime results below refer to
the integrated image 10/11 scenarios and image-16 post-fix audits, as identified below. SOAP,
GM-chat and native world-socket automation exercised authenticated sessions;
these results are separate from pure policy tests and source inspection.
The dependency revisions for fork CI are recorded
in [ci/sources.lock.json](../ci/sources.lock.json).

The later signed-loot-reference correction was included in integrated build 16:
11,664 executed cases across 122 suites, with 6,185 passes and 5,479 upstream
data-dependent skips, plus one disabled upstream case not run. All 142 focused
candidate cases passed, including all 36 FastForward policy cases. Both live
profile-matrix audits after that correction also passed 248/248 in the native console.

No Monster production deployment was performed during this validation.

## Profile matrix

Both read-only audits completed the full matrix of 31 specializations, with eight
supported level/gear combinations per specialization on image 10 and again on
image 16 after the signed-reference correction. The latest native-console results
are below; both commands reported that no characters changed. Level 60 heroic
remains explicitly unsupported.

| Audit | Complete valid plans | Plans with a reported stat-cap shortfall |
| --- | ---: | ---: |
| Base: gems and enchants disabled | 248/248 | 114 |
| Enhanced: gems and enchants forced on | 248/248 | 109 |

These are complete source/DBC equipment and talent plans. They are **not a claim
that every plan meets every encounter stat cap**. `RequireStatCaps` defaults to 0;
the plan/status output reports the actual hit, expertise and defense shortfalls.
Enabling that option rejects a plan whose permitted source pool cannot meet its
targets. The normal/heroic/pre-raid source restrictions and item ceilings were
retained throughout the fixes.

The audit commands do not change characters:

```text
ff profiles audit
ff profiles audit enhanced
```

## Observed runtime behavior

Scenarios used image 10 unless identified as image 11.

| Scenario | Observed result |
| --- | --- |
| GM-chat Warrior Fury, level 80 ICC preparation | Completed with 71 talent points and 20 item-journal records. The native protocol connection remained open. |
| Normal-account Paladin queued while offline | The durable job applied after a native login and completed as Protection at level 80. |
| Paladin Protection to Holy at level 80 | Active talent/gear role changed, with 71 points allocated. Native logout, login and save-all preserved the exact saved item GUIDs and talent rows. |
| Same request ID and payload retried | Returned the existing job without a second preparation. |
| Numeric-leading request key `1-second` | Resolved the intended request, independently of numeric job ID 1. |
| Gemmed and enchanted preparation | All 31 expected gem/enchantment IDs matched the saved database values; the selected meta aura 55380 was active in the native session. |
| Character transaction rejected by a deliberate mail-ID collision | The async commit reported failure and the job failed. Pre/post character progression, item GUIDs/enchantments, talent rows and mailbox contents matched exactly. No partial preparation or preservation mail escaped the rollback. The temporary collision fixture was removed. |
| Earlier native equipment-validation failure | The rejected Warrior loadout disconnected without saving; level, item journal and mailbox remained unchanged. This failure exposed the missing native Dual Wield training and was corrected before the successful Warrior case above. |
| New Death Knight first-login reservation | Matched the new Frost character and completed at 80 with 71 points and 29 journal records. With `SkipDeathKnightIntro=1`, 33 starter quests were rewarded in the saved state. A native far-teleport acknowledgement confirmed arrival in Stormwind, map 0. |
| Managed Paladin Protection to Holy to Protection, image 11 | Both jobs completed during one continuous bot login. The live combat engine changed from `prot`, `tank assist`, `tank face` to `holy`, `healer dps`, `save mana`, then back to the Protection strategies. No bot removal or relog was needed. |
| New Hunter first-login preparation, image 11 | Completed the level-60 normal Marksmanship profile with 51 allocated talent points and 16 equipped plan items. |
| New Shaman first-login preparation, image 11 | Completed the level-70 heroic Restoration profile with 61 allocated talent points and 17 equipped plan items. |

The collision test exercised a real failed character/item/mail transaction,
including the post-failure disconnect path. It supplements the successful-save
and relog tests; it is not merely a simulated boolean failure.

On image 11, 21 additional owned level-1 characters had preparation queued while
offline; all 21 jobs completed after native managed-bot login. The resulting
live group roster contained the master and 24 managed bots, all online at level
80, with mixed roles across Hunter, Shaman, Druid, Rogue, Warlock, Warrior,
Paladin, Priest and Mage. This confirms multi-character queue processing and
the observed group roster, rather than a 25-player encounter or load test.

## Automated and source checks

All 36 FastForward policy tests passed through the existing GoogleTest setup.
The suite covers strict requests and retry identity, class/spec selection,
complete frozen-blueprint fields, commit acknowledgement precedence, scoped
automatic-reward suppression, map allow/deny rules, native talent prerequisites,
explicit crafting outputs, weapon capabilities and managed-bot strategy refresh
only after an acknowledged commit. Targeted mutation controls
confirmed that dropping spec identity or rating fields, or allowing automatic
rewards during mutation, is detected by the strengthened assertions. Removing
the strategy refresh's commit-acknowledgement gate is also detected.

The subsequent signed-reference correction reads loot references as `int32`
and normalizes their magnitude after widening to `int64`. The native
`-34377`/`34377` reference therefore selects the same reference-cache key,
rather than reinterpreting the placeholder Item5 as direct loot; zero retains
direct-item meaning. `SignedLootReferenceMagnitudePreservesReferenceRoutingAndHandlesIntegerMinimum`
also checks the full signed-integer boundaries. Its UndefinedBehaviorSanitizer
run passed; private negative controls detected both the old negative-to-zero
fallback and unsafe 32-bit negation of the minimum value. Integrated build 16
also passed this test and the complete 36-case FastForward suite. Its two native
profile audits independently repeated the earlier 248/248 results, with the same
114 base and 109 enhanced stat-cap shortfalls.

Read-only database verification confirmed the original signed row
`Entry31311 / Item5 / Reference-34377` remained present. Startup loaded 16,560
source-catalog items, 392 crafted gems and 309 enchantment keys. The earlier
`Incorrect value '-34377'` diagnostic was absent from the complete native world
log, including startup, both audits and native shutdown; no data correction was
used to conceal the signed-reference read defect.

The changed runtime C++ translation units passed syntax checks. The changed
source, policy and test files passed the core C++ codestyle checker. Both additive
SQL migrations' earlier core SQL codestyle checks and Git whitespace checks passed.

The fork CI XML verifier accepted genuine successful results and rejected
`status=notrun/result=suppressed`, duplicated test entries and missing test
entries. It requires exact name multiplicities, actual execution/completion,
and absence of skipped/failure/error nodes. This validates the verifier; it does
not claim a hosted GitHub build ran before publication.

The companion core's targeted mail-veto tests also passed 9/9 on revision
`986256d142a1a8f6a3fd99b6693a58471ba541f1`. The transaction tracing and scope
boundaries are documented in [MUTATION-AUDIT.md](MUTATION-AUDIT.md).

The maintainer's private validation artifacts include the SOAP audit responses,
native session results, database comparisons, GoogleTest XML and negative
controls under `core/.git/testagent/three-modules-20261211` and this module's
`.git/testagent/implementation-20261211`. This report contains the results rather
than a copy of those session logs.

## Acceptance boundaries

The matrix validates the tested legal class/race combinations, not every
possible race or pre-existing character state. The runtime scenarios above are
the cases actually observed; the source contract must not be presented as
additional unexecuted runtime tests.

A managed-bot check on image 10 exposed a stale combat strategy after a saved
spec change. The post-commit native strategy refresh passed both its policy
regression and the continuous-login Paladin recheck on image 11. The native
`ResetStrategies()` operation rebuilds all four engines from the new talents
and configured defaults; it discards manual strategy additions/removals as the
stock talent-switch path does. The bot's master, group and AI object context
remain intact. This check confirms the observed strategy selection; it does
not substitute for a full encounter playthrough for every class/spec.

Native protocol and persistence checks do not replace a manual 3.3.5a HD-client
visual and combat playthrough. That client check remains with the server owner.
Production image publication/deployment and hosted CI execution have separate
results; this report does not mark either complete.
