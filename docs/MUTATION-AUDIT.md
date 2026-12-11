# Preparation transaction audit

This module requires the accompanying Playerbots-core deferred-mail/reset hooks.
The audit below follows the actual core implementation used by this fork, not
an assumption that `LogoutPlayer(false)` can undo arbitrary core operations.

| API / source | Observed behavior | Preparation treatment |
|---|---|---|
| `Player::GiveLevel`, Player.cpp | Can send a level-reward mail in its own transaction; changes guild roster level in memory. | Mutation-scoped PlayerScript veto blocks only FF level-reward mail. A rejected job refreshes character and guild level caches from the persistent character. |
| `Player::resetTalents`, Player.cpp | Normal path persists at-login flags, saves/removes pets and auto-unequips an offhand. | Uses `resetTalents(true,true)`. Active/temporarily unsummoned pets are rejected. All old combat slots are staged before talent/aura removal. Reset occurs before GiveLevel. |
| `Player::InitTalentForLevel`, Player.cpp | Can call a non-deferred reset when old used points exceed available points. | Explicit deferred reset runs first with empty old gear; GiveLevel then sees zero used points. The resulting exact talent budget is checked before allocation. |
| `Player::LearnTalent` / `learnSpell` / `SetSkill` | Normal class/tier/prerequisite checks and dirty in-memory state. | Every requested rank is checked after allocation. Save occurs in the shared transaction. No PlayerbotFactory randomization. |
| `AchievementMgr::CompletedAchievement`, AchievementMgr.cpp | Learning class/mount spells or raising skills can complete an achievement, claim a realm-first and send reward mail in an independent transaction. | The existing mutation scope vetoes `OnPlayerBeforeAchievementComplete`, before any completion/reward side effect. Existing achievements remain intact; normal gameplay outside that scope is unchanged. |
| `Player::RewardQuest`, PlayerQuest.cpp | Calls its own full SaveToDB and can independently mail rewards; also grants quest items, money and reputation. | Never called by preparation. Class quest adapters teach only explicit LEARN_SPELL reward effects. |
| DK introduction | RewardQuest-based skip previously changed homebind, granted extra items and teleported before saving. | Only starter quest dirty flags and reward-talent credit are set. Capital position joins the shared transaction; teleport is post-commit. No homebind mutation. |
| `Player::UpdateSpecCount`, PlayerUpdates.cpp | Starts an independent action-bar transaction. | No automatic dual-spec unlock; the existing second specialization is preserved. |
| `PlayerbotAI::ResetStrategies`, PlayerbotAI.cpp | Rebuilds combat/non-combat/dead/reaction engines from current talents and configured defaults; replaces manual strategy overrides. | Used only for a real attached managed alt-bot AI, after a successful character transaction ACK. Human/SelfBot/random-bot and failed-commit paths do not call it. No PlayerbotFactory or AI-context/group reset. |
| `MailDraft::SendMailTo`, Mail.cpp | Immediate publication can expose uncommitted mail/items to the receiver cache. A script hook can veto. | Deferred MailDelivery per mail, no publication before verified completion. A null delivery veto aborts the whole operation. |
| `Item::SetEnchantment`, Item.cpp | Changes item fields/state and emits an enchant log; no independent SQL save. | Only newly allocated items are enhanced; complete DBC/socket/meta/source validation precedes mutation. Original enchanted/socketed GUIDs are mailed unchanged. |
| `Player::SetAmmo`, PlayerStorage.cpp | Validates ammo and changes dirty player/ammo bonuses; no SQL save. | Hunter ammo is supplied based on inventory availability, not bank-only ownership. Full bags use the same staged mail transaction. |
| `Player::SaveToDB(transaction,...)`, PlayerStorage.cpp | Appends character/inventory/quests/talents/spells/glyphs/actions/etc.; can independently save an active pet. | Pet guards exclude that path. The typed numeric completion marker is appended to the same transaction. |
| `WorldSession::KickPlayer` / `LogoutPlayer` | Kick alone leads to a saving logout. | Failure uses `LogoutPlayer(false)` before disconnecting. No failed in-memory preparation is autosaved. |

The durable applying lock and exact stored blueprint are verified before the
first character mutation. The world thread commits one bounded job before
returning to normal updates, so normal logout/autosave cannot race an uncommitted
result. The async database worker's successful transaction ACK confirms completion;
the completed marker is part of that same atomic transaction. A later marker read
is diagnostic. A transient read failure must never overwrite a committed job as
failed, discard the committed player state or invite reapplication. Conversely,
a stale completed-marker read cannot override a failed transaction ACK.
The raw completion SQL contains only typed numeric hash/job IDs; caller strings
are always bound through prepared statements.

Crash boundaries are explicit: before the character transaction, only the job is
applying; after a crash the unchanged character can retry. Inside the transaction,
character, items, preservation mail and marker commit or roll back together.
After commit, an absent client or interrupted reply does not cause reapplication:
the same permanent request key returns the completed job.

Trusted third-party script hooks remain part of the integrated core behavior;
the final isolated-server validation must exercise the selected module set,
including mail veto and rejected character-transaction cases. This document does
not claim those runtime checks passed merely because source tracing passed.
