# FastForward — explicit character preparation

This Playerbots-core fork prepares existing characters or reserves a new
character's first login at level **60, 70 or 80**, with actual PvE talents and
source-verified normal, heroic or pre-raid gear. Level-80 pre-raid targets ICC;
level-60 heroic is explicitly unsupported.

The in-game GM, console and SOAP commands share one durable, idempotent job
engine. Original equipment is preserved with the character save in one
transaction. Ordinary characters no longer receive a global Dalaran homebind.

```text
.ff specs paladin
.ff preview Testpal --level 80 --gear pre-raid --role tank --spec protection
.ff apply Testpal --level 80 --gear pre-raid --role tank --spec protection --request-id testpal-001
.ff reserve TESTACCOUNT --class paladin --level 70 --gear heroic --role heal --spec holy --request-id new-holy-001
.ff status testpal-001 --format json
.ff cancel testpal-001
```

See the [complete preparation guide](../docs/PREPARATION.md) for security,
source profiles, configuration, migration, SOAP examples, preservation and
validation. `ff profiles audit` checks all 248 allowed plans against loaded
server data without modifying characters.

The [acceptance report](../docs/ACCEPTANCE.md) records 248/248 base and enhanced
plans, real save/relog and rollback results, first-login profiles at 60/70/80,
and a live managed-bot Protection/Holy strategy switch. It also records the
explicit stat-cap and manual-playtest limits.

The [fork CI guide](../docs/CI.md) explains the pinned Playerbots companion build
and the separate database/client validation gates.

The legacy `prep`/`prepfor` workflow is retired with a clear migration message.
Its old reservation rows remain intact. Do not reimport the upstream base
character SQL on an existing database; use the additive migrations.

This fork retains upstream FastForward class spell data and author history.
Talent template data comes from the configured mod-playerbots PvE templates.
