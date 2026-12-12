# Character preparation (Playerbots core)

This fork provides one preparation engine for in-game GM commands, the server
console and AzerothCore SOAP. It supports existing characters and reservations
for a new character's first login. It does not call PlayerbotFactory.Randomize
on human characters. Playerbots' configured PvE talent template data is reused,
with normal core class, tier, prerequisite and talent-point checks.

`Playerbots.Enabled=1` and the normal Playerbots talent configuration must be
loaded. Autonomous random bots may be disabled separately; disabling the whole
Playerbots module also skips the talent templates required by preparation.

## Commands

```text
.ff specs Testpal
.ff specs paladin
.ff profiles
.ff profiles audit
.ff profiles audit enhanced
.ff preview Testpal --level 80 --gear pre-raid --raid icc --role tank --spec protection
.ff apply Testpal --level 80 --gear pre-raid --raid icc --role tank --spec protection --request-id testpal-icc-001
.ff reserve TESTACCOUNT --class paladin --level 70 --gear heroic --role heal --spec holy --request-id new-holy-001
.ff status testpal-icc-001 --format json
.ff cancel testpal-icc-001
```

`canceljob` is an alias for `cancel`. `preview`, `apply`, `status`, `cancel`,
`specs` and `profiles` require GM security. Account reservations require
administrator security. In-game operators cannot prepare higher/equal-security
other characters; preparing one's own character is allowed. Console/SOAP
mutations require an explicit `--request-id`; an in-game command can generate one.
Account and character names must exist. Options are strict, unique `--name value`
pairs. No silent alias, level or profile fallback is performed.

The legacy `.ff prep`/`.ff prepfor` commands explain their replacement. They no
longer execute the old heuristic item generator. Existing `ff_character_prep`
rows remain untouched for operator inspection; they are not automatically
converted into profiles with an invented role or gear target. No first-login
handler changes unrelated characters' homebinds.

## Profiles and specialization

| Level | Normal | Heroic | Pre-raid target |
|---|---|---|---|
| 60 | Vanilla normal dungeon loot | Rejected | Molten Core, non-raid sources |
| 70 | TBC normal dungeon loot | TBC heroic dungeon loot | Karazhan, non-raid sources |
| 80 | WotLK normal dungeon loot | WotLK heroic dungeon loot | ICC, including configured catch-up sources |

Normal and heroic use distinct source membership, not just different item-level
caps. Creature and chest loot are resolved through reference-loot templates and
the normal/heroic loot-mode masks and creature difficulty templates. Raid maps
are excluded. Pre-raid may also use non-raid quest rewards, profession crafting
and PvE Badge/Emblem vendor gear. Honor, arena and raid-token vendor costs are
excluded. ICC pre-raid can therefore reach configured 245/251/264 catch-up gear;
it is not restricted to an obsolete Naxxramas preparation set.

Optional normal/heroic map allowlists select a content phase per expansion.
An explicit auxiliary class-relic allowlist (version 1 in `FFPreparationPolicy.h`)
can fill a relic slot from proven class-appropriate quest/PvE-emblem sources,
including an earlier expansion, under the same level and item-level ceiling.
These are marked with source bit 32 in the report; the ordinary armor/weapon
pool is not broadened. Holy/Protection librams and cat/bear idols are distinct.
The versioned summoned-boss anchor for Mor Grayhoof proves Idol of Rejuvenation
22398 from LBRS229's native script binding and actual boss loot. Its absent
database spawn row does not exclude that legitimate level-60 Restoration relic;
the anchor contributes only this item to the existing normal-dungeon source.

Candidate items must satisfy race/class, level, armor type, weapon proficiency,
spec/role scoring, uniqueness and profile ceilings. Reputation/profession-gated,
scaling, random-property/suffix, event or map-restricted items are excluded.
Body armor uses the class's armor type; shared cloaks and jewelry retain their
native class/race usability instead of inheriting that body-armor restriction.
Spell effects contribute to caster/healer/tank scoring, including relevant
passive rating auras, offensive enemy-target damage/DoT procs and tank threat
from attack power. Unknown proc-only trinkets remain excluded; healer profiles
do not score offensive procs and self-damage does not count as an offensive
effect. The deterministic plan records every slot/item/source and
talent/rank, with a stable numeric comparison hash. The actual character is
checked by `CanUseItem` and `CanEquipItem` before saving. An incomplete loadout
is rejected explicitly; no lower gear mode is silently substituted. Level-60/70
death knights legitimately have no Vanilla/TBC dungeon sigil source, so that one
slot can be empty.

Roles are `dd`, `tank`, `heal`; use `ff specs` for the actual class/spec matrix.
Druid `cat` and `bear` are separate plans. Holy paladins use Holy, not the old
Protection alias. Wrath DK defaults are Blood tank and Frost/Unholy damage;
alternative DK builds are not guessed from a role label. Talent points are
actually spent in the active specialization only. The existing second spec is
preserved. The planner starts with the configured lower-level PvE build and
continues that specialization to the requested point budget (51/61/71).
Prerequisites follow `Player::LearnTalent`, including its handling of orphaned
DBC `DependsOn` IDs: a missing referenced talent row imposes no requirement,
while a real referenced talent still requires its specified rank.

## Optional gems, enchants and encounter stat goals

`Gems` and `Enchants` default to off. Overrides can target a level/gear mode or a
specific class/spec; see the configuration examples. The package is part of the
immutable version-2 blueprint, including every gem item, enchantment ID, source
rank ceiling and meta/socket-bonus decision. Version-1 jobs remain readable.

Enchant recipes are verified from actual trainer requirements and recipe/formula
item learning data, including crafted armor kits/scopes. The source
catalog recognizes both native CREATE_ITEM and explicit-output CREATE_ITEM_2
recipes, including Wrath's uncommon gem cuts. Random crafting loot without an
explicit item is not treated as source proof. The DBC
SkillLineAbility.MinSkillLineRank is deliberately not treated as a recipe rank
(it is 1 for the ordinary enchanting recipes in the 3.3.5a fixture). Inventory
type, weapon subclass, item minimum/maximum level and enchant-level requirements
are checked. Profession-only self enchants, reputation arcanums/inscriptions and
unsupported item slots are excluded; no profession or reputation is granted.
Native DK runeforges use actual trainer acquisition levels: Fallen Crusader at70,
Stoneskin Gargoyle at72. Level70 tank packages retain a legal sourced enchant;
they do not grant the later runeforge early.

Native Dual Wield674 is trained for its normal warrior/hunter/rogue/DK class
requirements, independently of its additional use by a shaman talent. Fury's
Titan Grip loadout uses two-hand axes, maces or swords. Equipment failures expose
the native result code, weapon subclass and actual dual-wield/Titan Grip state.

The default profession-rank ceilings are 285/300 for level-60 normal/pre-raid,
330/350/375 at level 70 and 400/425/450 at level 80. Non-meta gems use uncommon
normal, rare heroic and rare level-70 or epic level-80 pre-raid families. Gem
items must have proven crafting sources, the configured quality/item level,
valid DBC properties and no profession-only/unique conflict. Socket colors are
preferred; a bounded repair may use a proven prismatic/alternative gem to
activate the role's meta. Meta candidates come from the crafted, level-appropriate
pool and are ranked by role effects. Bounded alternatives are tried against the
loadout's actual native sockets and DBC color/count/relative-color conditions;
the exact active choice is frozen. An inactive meta is rejected. Socket bonuses are added only when all
native socket colors match. No gem slots are invented for Vanilla gear.

Enemy levels default to character level +2 for normal/heroic and +3 for
pre-raid, independently configurable. Base special-attack hit goals are 6%/8%
and spell hit goals 6%/17% at +2/+3; expertise goals are 24/26 points. Defense
goals scale with character level: raid targets are 440/490/540 at 60/70/80,
heroic-80 is 535. Bears have no defense goal and no parry/block preference.
Healers have no hit/expertise goal. Core DBC class/level rating conversion and
unconditional talent hit/expertise bonuses are used; Draenei hit is included.
Conditional procs and external raid buffs are not counted as guaranteed caps.

The bounded stat repair swaps legal alternatives within the same source pool,
preserving armor/weapon specialization and unique restrictions. It avoids an
extreme loss of role-appropriate item value. Optional gems/enchants then contribute
their real static ratings. Preview/status expose target and estimated actual
ratings, enemy level and `statReady`. An unreachable target is a visible
shortfall, never a claim that the character is raid ready. `RequireStatCaps=1`
rejects such a job; the default permits a usable source-correct set with warnings.
This is a deterministic preparation baseline rather than a raid-buff/BiS simulator.

## Reservation management

Apply both additive scripts in `data/sql/db-characters/updates/` in filename order.
Never reimport base SQL into a populated server. The lifecycle migration is
rerunnable and preserves legacy created/updated timestamps, states, blueprints,
characters, mail and item journals. Each legacy row receives one `legacy_snapshot`
event with partial-history metadata. Unknown historical timestamps stay null.
Existing `expired` rows are not revived automatically.

```text
ff list
ff list --state open --limit 20
ff list --account ACCOUNT --kind reservation --format json
ff list --state all --before 123 --class priest
ff status --job-id 12 --format json
ff status --request-id my-key --format json
ff history --job-id 12 --limit 20 --format json
ff delete --job-id 12 --reason "wrong profile"
ff retry --job-id 12 --operation-id retry-12-001
ff restore --job-id 1 --operation-id restore-1-001
```

The default general list includes every accessible account, origin and state,
including completed, cancelled, failed and legacy expired records. It shows IDs,
request IDs, account names and IDs, target profiles/characters, timestamps and
wait/error reasons. Optional filters: account (name or ID), character (name or
GUID), class (name or ID), kind (reservation/apply/unknown) and state (all/open or
an exact state). Default page size 20, maximum 100; descending IDs and exclusive
`--before` cursors provide stable pagination. Summary counts obey the same ACL
and filters, independently of the page cursor. History uses descending event-ID
pages, each containing the timestamp, actor/source, state change and reason.
UTC timestamps use ISO 8601. Deleted names fall back to historical names/IDs.

Status retains existing JSON fields and adds lifecycle timestamps, revision,
attemptCount, used, neverExpires, null expiresAt, action availability and history
completeness. `relocating` already means consumed: its character/items/mail,
used marker and audit event committed in one native character transaction.
Restart recovery resumes travel without granting equipment again. Binding
checks GUID, account, class and original character creation time to prevent GUID
reuse. Unproven legacy bindings require manual inspection.

`delete`, `cancel` and `canceljob` perform logical cancellation and retain the
request ID, row and history. Cancelled requests cannot be consumed. Applying,
relocating and completed jobs cannot be cancelled as unused. Retry requires a
failed job with complete audit, no successful commit and no item journal, plus
its original target identity. Restore requires an unbound, unused legacy expired
reservation with a valid frozen reservation blueprint and an available account/
class slot; it preserves the original createdAt and v1/v2/v3 plan. Restore does
not upgrade old travel packages. No history or reservation is purged automatically.

Console/SOAP retry and restore require an ASCII `--operation-id`; in-game GMs
receive a generated key. Repeated accepted operation IDs return the same job;
reuse with another action/target/reason/actor is rejected. Cancellation accepts
an optional operation ID and repeated cancellation does not add another event.
Legacy positional references still work when unambiguous. A numeric request ID
colliding with another job ID returns `AMBIGUOUS_REFERENCE`; typed selectors
resolve the intended row. New submissions still require console/SOAP request IDs.

Management reads and cancellation remain available with preparation disabled or
its planning catalog unavailable, provided the lifecycle schema is healthy.
Unbound reservations require administrator access; bound jobs retain owner/core
security checks. Console and SOAP are recorded accurately as `console_or_soap`
with unknown actor account; in-game operations record the actual admin account.
DB/audit/slot conflicts cannot produce a successful mutation response. Accepted
state changes, audit revisions and target locks share a transaction.

For rollback to a pre-lifecycle image, set effective
`FastForward.Preparation.Enable=0` **before** starting it. Old binaries would
expire aged reservations and cannot maintain new audit/target locks. Keep the
additive tables and data. A parked realm needs its own migration before enabling
this version. Do not restore a full character DB just to roll back the binary.

## Jobs and preservation

An apply request first builds a complete plan and durably queues it. Offline
characters wait for login. Busy characters wait until alive, out of combat,
outside instances, with no taxi/transport/teleport, trade or open loot. Active
Dungeon Master and Roguelike runs also block preparation while temporarily
outside the map. Bots are excluded by default. Level reductions are rejected;
use a new character for lower-level tests. A reservation matches the exact
account and class on first login only. Reservations never expire; they remain
until consumed or manually cancelled, across restarts and configuration reloads.

`AllowBots=1` permits managed alt bots; autonomous random bots remain excluded
because their factory owns progression. After a successful character commit,
an attached managed bot AI uses Playerbots' native `ResetStrategies()` path to
rebuild all four engines for its new talent spec. The configured strategy
defaults and current instance strategy are reapplied. As with the stock
Playerbots talent-switch/apply command, manual combat/non-combat/dead/reaction
strategy additions and removals are reset; reapply those customizations after
preparation. Master/group ownership and the AI object context are retained, and
no PlayerbotFactory randomization runs. Human characters, SelfBots and failed
or rolled-back operations do not receive this AI reset.

Every queued job stores a versioned immutable blueprint with its exact talent
and gear plan, cap, source-family policy and utility choices. Reload affects new
requests. A reservation freezes talents/policy first and resolves race-dependent
gear at the matching first login. Existing saved plans are revalidated, never
silently rebuilt from changed templates. Dormant reservations and queued backlog
remain in the database. `MaxLoadedJobs=128` bounds the rotating resident worker
window (range 1..10000, invalid values fall back to 128). `MaxQueuedJobs` is a
deprecated fallback alias with these new resident-window semantics; the new key
wins when present. `JobsPerSecond=1` remains the execution rate. Offline and busy
earlier jobs cannot monopolize the worker window. `ReservationMinutes` is retired.

The same request ID and payload returns the existing job after a retry, even
after a worldserver restart. A changed payload with that ID is rejected. Another
active job cannot take ownership of the same target. Request IDs are permanent
audit/idempotence keys: use a new key for an intentional second preparation.
Only queued/reserved jobs can be cancelled. Completion is reported only after
the database worker acknowledges the atomic character-and-marker transaction.
A subsequent marker read is diagnostic; its transient failure cannot turn an
acknowledged commit into a failed operation.

All replaced combat equipment, including an old offhand replaced by a two-hand
weapon, is mailed with its original item GUID. Existing shirt, tabard, bags and
inventory are preserved. Mail is split into at most 12 attachments. Item saves,
mail rows, character/talent saves and the completion marker share one character
database transaction. Deferred `MailDelivery` is published to the online cache
only after verified commit. A mail-hook veto, equip/talent rejection or failed
commit discards the in-memory changes with `LogoutPlayer(false)`; merely kicking
would incorrectly trigger an autosave. The completion SQL contains only typed
`uint64` plan hash and `uint32` job ID, with no caller strings. All job strings
use prepared statements in a module-owned `ModuleDatabasePool`.

Administrative preparation suppresses new achievement completions while it
mutates the character. This prevents a class/mount spell or skill update from
claiming a realm-first or sending an achievement reward in a separate transaction
before the preparation is saved. Existing achievements are preserved. The scope
ends on both success and rollback; ordinary play and other characters retain
normal achievement and level-reward behavior.

`ff_preparation_items` journals each preserved, generated and supplied item GUID
with the responsible job in that same transaction. This separates old originals
from gear supplied by an earlier preparation. Completed JSON status includes the
item journal; the blueprint also records exact socket/enchant IDs. The numeric
journal inserts use the same injection-free transaction exception as the marker.

The command ACK is quick; actual jobs run in the world thread at the configured
bounded rate. A job waits for its async database worker before returning to the world loop,
preventing a logout/autosave race with an uncommitted in-memory character.
Interrupted `applying` rows recover to queued after restart; the atomic marker
ensures an already committed operation cannot be applied twice.
The durable `applying` state and exact frozen blueprint are re-read and verified
before any character mutation; an unavailable job database cannot bypass the lock.

Class spells and armor/weapon skills use the module's class data. Class quest
abilities are taught from LEARN_SPELL reward effects without RewardQuest, which
would independently save the character and grant gold/reputation. Ordinary quest
history and rewards remain unchanged. Riding is opt-in. A second specialization
is preserved rather than automatically unlocked. Dismiss active or temporarily
unsummoned pets first; their stable records are preserved. Hunter ammunition and
Shaman totem tools are supplied (retrieval mail when bags are full).

The explicit DK-introduction skip marks only starter quests rewarded in memory,
recalculates their talent-point credit and saves with the job transaction. It
does not grant quest money, reputation or bonus equipment. A safe faction-capital
position is saved in that transaction; teleport occurs only after commit, and
homebind remains unchanged. Otherwise finish Acherus before preparation.

The core's deferred resetTalents path is required: flags do not persist early,
pet saves are excluded and old gear is staged before talent/aura removal can
auto-unequip it. A mutation-scoped PlayerScript veto suppresses GiveLevel's
independent level-reward mail. These restrictions are essential to rollback.

## Installation and SOAP

Use the Playerbots-compatible core with module database-pool and deferred-mail
support. Additive migrations are under `data/sql/db-characters/updates` and
`data/sql/db-world/updates`. **Do not reimport `base/ff_prep.sql`** on a populated
database: the upstream base file contains a destructive DROP TABLE. Restart
after applying migrations and enabling preparation; the item-source catalog
loads once after core world data is ready. Restart after changing loot sources.
The normal configuration reload refreshes limits/source-family switches.

Use existing SOAP authentication and network policy. Core SOAP authentication
requires administrator security and routes `executeCommand` to the same
`Console::Yes` command engine. The module does not claim that a caller-provided
issuer is authenticated; console/SOAP jobs record their trusted entry point.

```xml
<soap:Envelope xmlns:soap="http://schemas.xmlsoap.org/soap/envelope/"
               xmlns:ns1="urn:AC">
  <soap:Body>
    <ns1:executeCommand>
      <command>ff apply Testpal --level 80 --gear pre-raid --raid icc --role tank --spec protection --request-id web-testpal-001 --format json</command>
    </ns1:executeCommand>
  </soap:Body>
</soap:Envelope>
```

Send SOAP 1.1 with the core's HTTP Basic credentials. The command has no leading
dot. Treat `queued` as an acknowledgement, then poll `ff status` with the same
key. A successful SOAP transport alone does not mean character preparation
completed. Keep SOAP inside the existing trusted network; the module creates no
new endpoint, account or listener.

## Validation

See [ACCEPTANCE.md](ACCEPTANCE.md) for the measured full profile audits, real
save/relog and transaction-rollback results, stat-cap counts and validation
boundaries.

`FFPreparationPolicy.*` covers strict parsing, all supported level boundaries,
invalid Vanilla heroic, distinct loot source modes, class/role/spec mismatch,
Holy alias, Druid and DK profiles, idempotent payload identity and cancellation.
It also tests relic specialization, durable/corrupt blueprint handling and the
commit-ACK precedence over a failed diagnostic read or stale completed marker.
`ff profiles audit` checks all 248 allowed class/spec/level/gear plans against
the actual loaded world database and DBC data without changing any character.
`ff profiles audit enhanced` additionally forces both optional packages on for
that read-only audit and reports stat-cap shortfalls separately from invalid plans.
The policy tests run through the core's existing GoogleTest target; the audits
run against the live isolated server's loaded database/DBC data. Keep regression
coverage for offline login, retry/conflict, original item GUIDs, full inventory/mail
behavior, inactive-specialization preservation and transaction failure. The
acceptance report lists the cases actually exercised. Production deployment is
a separate coordinated step; this implementation does not modify a live stack.

Talent data attribution: configured `Playerbots.PremadeSpec*` from
[mod-playerbots](https://github.com/mod-playerbots/mod-playerbots), GPL-2.0-or-later.
This fork retains upstream FastForward class spell data and author history.

## Frozen travel package (blueprint v3)

Optional `Preparation.Mounts` requires `Preparation.Riding`. `Preparation.TaxiNodes = "profile"`
adds native faction-valid normal flight nodes through the target expansion, including the Blood Elf/Draenei
starting islands at60. A normal node must touch a priced native route; the free Rut'theran route and
class-restricted Moonglade druid routes are explicit exceptions. Spell-only and orphaned quest endpoints,
transport, enemy-faction and instance routes are excluded. Neutral Ebon
Watch/Death's Rise/Shadow Vault remain ordinary nodes; Acherus is death-knight-only. Known nodes are preserved.
Learning a route does not complete flight-master quests, change reputation or bypass phasing.

`Preparation.Relocation = "level-capital"` sends level60 to Stormwind/Orgrimmar, level70 to Shattrath,
and level80 to Dalaran. Homebind is preserved. Mounts are learned spells: a racial/class fast ground mount
and normal faction flight at60, fast faction flight at70/80. Riding includes Cold Weather Flying at80.
Rare raid, achievement and event reward mounts are not part of this package.

Preview/status JSON includes exact mount spells, taxi node IDs, destination and `relocationPending`.
Travel policy is frozen at submission. Account reservations bind race-dependent details on their matching
first login, using the reserved policy rather than current settings. Existing v1/v2 jobs keep their legacy behavior.

The character transaction saves the travel spells, taxi mask, destination and a durable `relocating` marker
together with gear/mail. Relocation recovery never reapplies gear. Teleport rejection disconnects without
saving the old location; the saved destination is used on reconnect. Completion is acknowledged after arrival.
