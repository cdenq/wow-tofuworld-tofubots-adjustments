# mod-tofubots-adjustments

Tofu Worldview module for AzerothCore with mod-playerbots (3.3.5a). It collects the small adjustments to playerbots behavior in one module, one source file per feature, with one conf file.

It replaces three older modules: `mod-tofu-bot-duels`, `mod-tofu-bot-party-exit`, and `mod-tofu-bot-spells`. Their conf key names and defaults are unchanged. Remove the three old module folders from the deploy set before building this one; both sets of scripts in one build would run every feature twice.

## Requirements

- AzerothCore with mod-playerbots in the same build, using the Tofu fork of mod-playerbots (`cdenq/wow-tofuworld-playerbots`, branch `tofu`). The module includes playerbots headers, and the party-exit feature uses `TofuAutonomousAlt.h`, which only the Tofu fork has.
- No core patch. One module SQL file, `data/sql/db-characters/tofubots_adjustments_01_bot_toggles.sql`, creates `acore_characters.tofubots_bot_toggles` (per-character bot toggles); the worldserver's updater applies it at the next start. Its revert, `revert/revert_tofubots_adjustments_01_bot_toggles.sql`, sits outside `data/sql` so the updater never runs it.

## Features

### Bot duels (`src/BotDuels.cpp`, keys `BotDuels.*`)

- Random bots challenge each other to duels near real players, so players see duels happen in the open world. Bots accept and fight duels with mod-playerbots' own `duel` strategy; this feature only sends the challenge (spell 7266).
- Now and then a bot challenges a real player (`BotDuels.ChallengePlayers.Chance`, then a cooldown per player). The player accepts or declines as with any duel.
- Stock mod-playerbots never starts a duel: its `start duel` strategy has no triggers, and the `rpg duel` trigger needs an rpg target that only the old `rpg` strategy chooses, while random bots run `new rpg`.
- Runs only around real players: each real player's own update scans the bots on its map within `BotDuels.Radius` every `BotDuels.IntervalSeconds`, and starts at most one duel per scan, up to `BotDuels.MaxActivePerPlayer` duels around that player.
- Takes part: random bots that are not in a group, at least `MinLevel`, healthy, idle, within `MaxLevelDifference` and `PartnerRadius` of the other side, in line of sight, in the open world where the area allows duels and outside `Playerbots.PvpProhibitedZoneIds` and `AreaIds`. Altbots, addclass bots, SelfBots, and grouped bots never duel through this feature.
- Log prefix: `BotDuels:`.

### Bot party exit (`src/BotPartyExit.cpp`, keys `TofuBotPartyExit.*`)

What a playerbot does after it leaves a group that a real player led. Stock playerbots keeps the real player as the bot's master once the bot has no group, so the bot says goodbye and then keeps following. After `TofuBotPartyExit.DelaySeconds` the bot is handled by type:

| Bot | Result |
|---|---|
| Random bot | Drops its master, resets to random-bot strategies (new rpg, quest, grind), and teleports back to where it stood when it joined the group (skipped when dead, on a flight path, or it joined inside an instance) |
| Class bot (`.playerbots bot addclass`) | Logs out |
| Altbot summoned on demand (`.playerbots bot add`, account, guild, or linked account) | Logs out |
| Enrolled autonomous alt (mod-autonomous-altbots) | Untouched; that module resumes it on its own |

Nothing happens if, by then, the bot is in a group again (re-invited), is in a battleground or arena, is a SelfBot, or never served a real player (bot-only groups). It covers a kick, the bot leaving, and the group disbanding when the leader leaves. A bot that is in the middle of a map change when its delay ends is checked again every 2 seconds, up to 5 times. Every action is logged as `mod-tofu-bot-party-exit: <name> (<type>) left the group: ...`.

### Bot spells (`src/BotSpells.cpp`, keys `TofuBotSpells.*`)

Lets bots cast custom spells. Playerbots looks spells up by name among the spells a bot knows, but many of its strategies only switch a spell on when the bot knows a stock spell ID. This feature adds one combat strategy, `tofu bot spells`, whose lines come from `TofuBotSpells.Rules`: each rule is `spellId trigger>action!priority`, and a rule is added to a bot only if the bot knows that spell ID.

- No playerbots file is edited. On the first world tick the strategy is registered into the ten class strategy registries of mod-playerbots and `+tofu bot spells` is appended to playerbots' `CombatStrategies` and `RandomBotCombatStrategies`, so it survives strategy resets. Because `.playerbots bot reload` and `.playerbots rndbot reload` re-read both lists from playerbots' conf, the entry is put back on the next world tick after a reload.
- Rules and the enable switch are read once at startup.
- A bot's lines are chosen when its combat engine is built (login, group change, talent change, `reset`), so a bot that learns the spell later picks it up at its next reset or login.
- Only existing playerbots trigger and action names can be used; a custom spell with a brand-new name needs a new playerbots action.
- Startup log line when it works: `mod-tofu-bot-spells: registered strategy 'tofu bot spells' with N rule(s) into all class registries of mod-playerbots.`

### Bot mount (`src/BotMount.cpp`, keys `TofuBotsAdjustments.Mount.*`)

Bots mount the moment their master mounts, and fly when the master flies. Stock playerbots mounts a bot from its own AI tick, so bots trail a mounted master for a while.

- Hook: `UnitScript::OnAuraApply`. When a real player gets a mount aura, each bot in the player's group whose master is that player, on the same map and within `TofuBotsAdjustments.Mount.Range` yards, casts a mount from the spells it knows.
- Choice: when the master's mount flies, the fastest flyer the bot can use where it stands (riding skill and the spell's area rules, which include where flying is allowed); otherwise, or when it has none or the flyer cast fails, the fastest ground mount. Speed is read from the mount spell's speed effects. A druid also counts Swift Flight Form (280%) and Flight Form (150%) as flyers where it may fly, and Travel Form as a ground mount when it has no ground mount; a real mount wins a tie with a form.
- Skipped, as in stock playerbots: a bot that is dead, in combat, already mounted, on a flight path, in a vehicle or arena, indoors, casting, in travel or flight form, below `Playerbots.UseGroundMountAtMinLevel`, or without the `mount` strategy; also a bot with the `stay` strategy, a SelfBot, and a bot with no usable mount (stock playerbots still mounts those on its own).
- The master's Random Mount spells (900010, 900011) are ignored; the mount they summon triggers the hook. Bots never pick them either.
- Runs on the master's map thread and only touches bots on the master's map.
- Startup log line: `TofuBotsAdjustments: bot mount enabled (range 100 yards).`

### Bot questing (`src/BotQuesting.cpp`, key `TofuBotsAdjustments.Questing.Enable`)

Questing commands for a player's own bots, whispered by the bot's master. Random bots and selfbots ignore them; autonomous alts obey only while grouped with that player.

- `ride`: the bot walks to your target and clicks it, which seats it in a vehicle or triggers a quest NPC's click (summoned vehicles included). When you target a player (the bot itself, another bot, or anyone) or nothing, each bot takes the nearest non-hostile creature to itself, within 40 yards, that it could get on (a click-to-ride NPC with spell click data, or a vehicle with a free seat, which can be your own vehicle). So whispering `ride` to one targeted bot seats that bot on the vehicle nearest to it, and `ride` in party chat with no target seats every bot on its nearest one. Stock `enter vehicle` works only within 5 yards and only on creatures that are vehicles; stock `leave vehicle` stays the way out.
- `vcast <spell name | 1-6 | spell ID or link>`: the bot casts a spell of the vehicle it sits in, by name, by bar slot, or by spell ID, on your target (ground spells at the target's position). Stock `cast` searches only the bot's own spellbook. `vcast ?` whispers the vehicle's spells as links: `Vehicle spells (<vehicle>): 1 <link> 2 <link> ...`. A bot also whispers that line on its own once when it takes a vehicle seat that can cast (again after it changes vehicle).
- `qitem [item]`: the bot takes your target without attacking it, walks into range and line of sight, stops, and uses the quest item on it. With no item named it picks the quest item that fits the target best: first by data that names the target (the spell's `conditions` rows, source type 17 with the target as condition target 1, or source type 13 for nearby-entry targets, and the spell focus), then by the target being an unfinished objective of the item's own quest, then by the item belonging to a quest in its log; items whose quests are all finished are skipped. With nothing targeted, or a player targeted, the bot looks within 8 yards of you for a creature or object that data or an unfinished objective ties to one of its quest items (the best tie first, then the nearest to you), else uses an item whose spell is limited to an area you stand in where you stand; your other bots that give the same command within 3 seconds use the same target when one of their items fits it. Ground-targeted items land at the target's position; items that target an object use the best-fitting object within 15 yards of the target. Stock `use` checks the item's spell against the bot itself before it reads any target, so unit-targeted quest items fail without a message. A walk that does not finish in 30 seconds is given up. `qitem ?` whispers one line per usable quest item kind in its bags, `Quest item: <link>x<count>`: the items `qitem` picks from.
- `qsync`: the bot accepts every quest in your log that the core says it could take normally (`CanTakeQuest`, `CanAddQuest`; auto-complete quests are left out), through `Player::AddQuest`, which gives the quest's starting item as an NPC accept does. It then raises its kill, object, and exploration counts toward yours, holding back one step where a copy would make the quest complete. It never completes or turns in a quest and creates no quest items.
- Vehicle follow (automatic): a bot driving a vehicle drives the vehicle after you, or after your vehicle (`MoveFollow` on the vehicle). Stock follow moves the bot's body, not the vehicle.
- Vehicle spell mirror (automatic, `AllSpellScript::OnSpellCast`): when you cast a spell from a vehicle you drive, each of your bots in another vehicle with the same spell ID casts it on the same target or position on its next tick. Bots in your own vehicle and bots whose vehicle lacks the spell are skipped.
- No playerbots edit: the strategy `tofu questing`, its triggers, and its actions are registered into the ten class registries at the first world tick (when the key is 1 at start) and `+tofu questing` is appended to `Playerbots.CombatStrategies` and `NonCombatStrategies`.
- Startup log line: `TofuBotsAdjustments: bot questing enabled (ride, vcast, qitem, qsync, vehicle follow, vehicle spell mirror, vehicle spell list).`

### Dailies (`src/BotDailies.cpp`, keys `TofuBotsAdjustments.Dailies.*`)

Daily-quest strategies for a player's own bots of every class. Whisper `dailies` to your altbot (class bots, and autonomous alts while grouped with you, too; never random bots or selfbots) to toggle it. What it runs depends on the class and the talent tree with the most points (playerbots' own `AiFactory::GetPlayerSpecTab`):

- A death knight whose tree has a variant (Frost, Unholy) runs it in place of its stock `frost` or `unholy` strategy, plus `dailies nc` out of combat. Reply `Dailies on (dailies frost).` or `Dailies on (dailies unholy).`
- A healer spec (playerbots' `PlayerbotAI::IsHeal` by spec: Discipline or Holy priest, Restoration druid, Restoration shaman, Holy paladin) runs `passive follow` plus `dailies healer` in both engines (`src/BotDailiesHealer.cpp`). Reply `Dailies on (dailies healer).`
- Every other bot, Blood death knights included, runs `passive follow` in both engines (`src/BotPassiveFollow.cpp`). Reply `Dailies on (dailies follow).`

Whisper `passive follow` to toggle passive follow on its own, for any class (replies `Passive follow on.`, `Passive follow off.`): the bot runs `passive follow` (below) and nothing else changes. Passive follow, dailies, and gathering are exclusive: turning one on turns the others off.

The toggle is stored per character in `acore_characters.tofubots_bot_toggles` (`src/BotToggles.cpp`), so it survives logouts and restarts, and is re-applied every 2 seconds, because playerbots resets a bot's strategies to its talent defaults on login, talent changes, and group changes.

- Death knight variants: `dailies frost`, `dailies unholy`.
- Every variant: Unholy Presence always (the stock DK strategies force Blood Presence, which is why a variant replaces them); Mind Freeze on interruptible casts; at `DefensiveHealthPct` Anti-Magic Shell when an enemy is casting a non-physical spell at the bot or a non-physical damage-over-time effect from an enemy is on it, else Icebound Fortitude; at `DeathPactHealthPct` Raise Dead when no ghoul is up, then Death Pact (Icebound Fortitude when Raise Dead cannot be cast: no corpse and no Corpse Dust); Horn of Winter; a rune spell that cannot be cast for lack of its rune casts Blood Tap first, only in combat and only when Blood Tap covers the shortfall; Deathchill right before Icy Touch, Howling Blast, and Frost Strike (the stock Deathchill action casts Frost Presence first, so the module has its own).
- Grind mode is the stock `grind` non-combat strategy, set by you (`nc +grind`); dailies never adds it. While it is on, out of combat the bot goes for the nearest quest-related creature (kill credit still short, or quest loot for the bot; elites included) within `QuestTargetRange` of you, and in combat a quest target out of melee range gets Death Grip, else Dark Command, else Icy Touch.
- `dailies frost` modes, by the current target: big boss (elite above `BigBossLevel`) Army of the Dead, trinkets, Blood Fury and Berserking, Unbreakable Armor, then the boss rules; boss (elite at or below `BigBossLevel`) Rune Strike, Icy Touch and Plague Strike while a disease is missing or has 3 seconds or less left (with Glyph of Disease and both diseases up, Pestilence refreshes them instead), Pestilence in place of Blood Strike while 2 or more adds in combat stand within Pestilence range of the boss and one of them lacks a disease or has one with 3 seconds or less left (the range is the spell's own radius, so Glyph of Pestilence's extra 5 yards count), Blood Strike, Death Strike, Frost Strike; aoe (no elite target, 3 or more enemies within 8 yards of it) Death and Decay and Howling Blast, then the single-target rules; single target Plague Strike, Blood Strike, Icy Touch, Frost Strike in melee range, and Death Coil or Icy Touch only while already running in (an instant cast does not stop the run).
- `dailies unholy`: the frost rules with Anti-Magic Zone in place of Unbreakable Armor, Death Coil in place of Frost Strike, and no Deathchill or Howling Blast; aoe puts Icy Touch and Plague Strike on the enemy with the most health in the pack (without changing the bot's target), spreads them with Pestilence, then Death and Decay, then the single-target rules on the group's target; on a boss with 2 or more adds near it, diseases and Pestilence come first.
- Offtank (`dailies unholy` only): while you are dead, the first Unholy dailies bot of your group swaps to the stock `tank` and `tank assist` strategies in Frost Presence, says `I'm tanking until <you> is back up.`, and goes back to DPS (`Back to DPS.`) when you are alive again.
- `passive follow`: the bot only tags along for quest credit. Out of combat and outdoors it mounts its fastest flyer usable where it stands, else its fastest ground mount (instant cast; a ground mount is swapped for a flyer once it can fly), and stays mounted while you walk; it waits while it has loot to pick up (stock looting dismounts it), then mounts. Druids use Swift Flight Form, Flight Form, or (with no ground mount) Travel Form the same way. When you take off it takes off too (stock playerbots sets a bot's flight flags only inside a follow move, which never runs while the bot rides close under you), and it lands when you do. It never starts a fight: assist, attack anything, attack enemy player, and the death knight pulls are switched off at all times; out of combat any attack and any spell on another unit that is hostile or in combat (heals and buffs on you while you fight) are switched off. While mounted it does nothing but follow, so a mob that hits it is outrun, not fought. On foot (indoors, dazed, or unable to mount) and attacked, it targets its nearest attacker and its normal class strategies take over; when combat ends it mounts again. Big boss mode: while a big boss (an elite above `BigBossLevel`) fights the bot, you, or a group member nearby, nothing is switched off and its normal class and spec strategies fight (it dismounts as a stock bot does); after the fight it goes back to following. Ordinary bosses (elites at or below `BigBossLevel`) do not change anything.
- `dailies healer`: tags along exactly like `passive follow`, with one exception: when the tank (the group's Main Tank assignment, else the first living group member with a tank spec) is at or below `HealerTankHealthPct` and within `HealerRange` yards of you (or is you), or the bot itself is at or below that percent, it heals that unit (the lower of the two) until it is back to `HealerStopHealthPct`, then follows again and remounts once out of combat. It rides into range if needed, dismounts to cast (never in the air), and leaves any form but Tree of Life. Spells, first usable wins: druid Nature's Swiftness then Healing Touch at 25% or lower, Swiftmend, Rejuvenation and Regrowth when missing, Nourish, Healing Touch; priest Guardian Spirit at 25% or lower, Power Word: Shield (no Weakened Soul), Penance, Renew when missing, Prayer of Mending, Flash Heal, Greater Heal, Heal, Lesser Heal; shaman Nature's Swiftness then Healing Wave at 25% or lower, Riptide, Earth Shield on the tank when missing, Lesser Healing Wave, Healing Wave; paladin Lay on Hands at 15% or lower (no Forbearance), Holy Shock, Holy Light at 35% or lower, Flash of Light, Holy Light. Its stock healer strategies stay but heal only the bot itself (heals on others, group heals, and walking to heal others are switched off). In big boss mode (see `passive follow`) those limits are lifted and its stock healer strategies heal the whole party.
- Group lock: Mind Freeze, Death Grip, and Dark Command are skipped by a dailies bot when another dailies bot of the same group used one of them on that target in the last 1.5 seconds (interrupts) or 3 seconds (pulls).
- No playerbots edit: the death knight strategies, triggers, and actions are registered into the death knight registry, the toggle and `passive follow` into all ten, and `dailies healer` into the druid, paladin, priest, and shaman registries, at the first world tick, when `Enable` is 1 at start, and `+tofu dailies toggle` is appended to `Playerbots.CombatStrategies` and `NonCombatStrategies`.
- Startup log line: `TofuBotsAdjustments: dailies enabled (variants: dailies frost, dailies unholy, dailies healer, dailies follow; big boss above level 78; healers heal the tank at 55% to 80% within 40 yards).`

### Gathering (`src/BotGathering.cpp`, keys `TofuBotsAdjustments.Gathering.*`)

Two strategies for your own paladin bots on gathering trips. Whisper `gathering defensive`, `gathering aggressive`, or `gathering off` (`gathering` alone reports the current one). Replies: `Gathering on (gathering defensive).`, `Gathering on (gathering aggressive).` (plus ` Dailies off.` when dailies was on), `Gathering off.`, `Only paladins can gather.`, `I cannot gather.` (random bots, selfbots). The choice is kept per character in `tofubots_bot_toggles` and re-applied every 2 seconds; gathering and dailies are exclusive.

- Both: out of combat and outdoors the bot mounts at once (instant cast, a flyer where it can fly, `src/BotFollowCommon.cpp`) and stays mounted when you dismount (stock `check mount state` is switched off). It never loots, so the corpses are yours to skin. Crusader Aura while riding (an aura is never cast mounted unless the spell allows it); the stock paladin aura actions are switched off. The fight is its stock spec strategy.
- `gathering defensive`: stays mounted and follows, in combat too (while mounted it neither attacks nor casts). It gets off only when it is knocked off in a fight, or when you are in combat and not mounted (a mount, Flight Form, or Swift Flight Form count as mounted). On foot it attacks the mob on you (else on a group member within 40 yards, else on itself) and tanks: Righteous Fury, stock `tank assist`, Hand of Reckoning on a mob attacking another group member, else Righteous Defense on that member, in Devotion Aura. It never eats or drinks; it mounts again when combat ends.
- `gathering aggressive`: only while the bot has the stock `follow` strategy and not `passive` (otherwise it mounts and follows and does nothing else). Out of combat, at `StartPullHealthPct` health and `StartPullManaPct` mana or more, it looks for skinnable mobs (skinning loot, not herb, mine, or engineering; not elite; at most `MaxLevelAbove` levels above it; not in combat or tapped by someone else) within `SearchRange` yards of itself, rides to the nearest, gets off, and tags it: Exorcism first, then Hand of Reckoning, Avenger's Shield, Holy Shock, Judgement of Light, Wisdom, or Justice (whichever is known, ready, and affordable), else one melee swing. Once that mob is on it, it goes for the next without fighting. It tags from points within `CreatureLeashRadius` (worldserver.conf, the distance a mob may be from its spawn point) minus `LeashMargin` of the spawn point of every mob already on it, so none of them evades. It stops pulling and fights them all together (stock spec rotation, AoE included, in Retribution Aura) when no more mobs pass that test, at `StopPullHealthPct` health, at `MaxPull` mobs, when a mob evades, or when a mob outside its leash is about to run out of its post-pull leash time (11 to 16 seconds in the core). A mob that a tag failed to pull is skipped for 30 seconds. Below the start thresholds it stays on foot, where stock eating and drinking can run.
- No playerbots edit: the strategies, triggers, and actions are registered into the paladin registry and the command into all ten at the first world tick when `Enable` is 1 at start, and `+tofu gathering toggle` is appended to `Playerbots.CombatStrategies` and `NonCombatStrategies`.
- Startup log line: `TofuBotsAdjustments: gathering enabled (paladins; search 40 yards, leash margin 5 yards, at most 6 mobs, stop pulling at 55% health, start at 70% health and 30% mana).`

## Config

Copy `conf/mod_tofubots_adjustments.conf.dist` to `configs/modules/mod_tofubots_adjustments.conf` and set the values you want. Values from the old modules' `.conf` files can be copied over as they are.

### Bot duels

| Key | Default | Meaning |
|---|---|---|
| `BotDuels.Enable` | 0 | Turn the feature on |
| `BotDuels.IntervalSeconds` | 10 | How often the bots around each real player are checked |
| `BotDuels.Radius` | 60 | Yards around a real player in which bots are considered |
| `BotDuels.PartnerRadius` | 10 | Yards between challenger and target, capped at the duel spell's range minus 1 |
| `BotDuels.MinLevel` | 10 | Lowest bot level that duels |
| `BotDuels.MaxLevelDifference` | 3 | Largest level difference between the two sides |
| `BotDuels.MinHealthPct` | 90 | Minimum health percent on both sides |
| `BotDuels.BotCooldownSeconds` | 120 | Seconds before the same bot can duel again |
| `BotDuels.MaxActivePerPlayer` | 2 | No new duel while this many bots near the player are dueling |
| `BotDuels.ChallengePlayers.Chance` | 0 | Percent chance per check that a bot challenges the real player |
| `BotDuels.ChallengePlayers.CooldownSeconds` | 1800 | Seconds before any bot may challenge that player again |
| `BotDuels.Log` | 0 | Log every challenge sent |

### Bot party exit

| Key | Default | Meaning |
|---|---|---|
| `TofuBotPartyExit.Enable` | 0 | Turn the feature on |
| `TofuBotPartyExit.DelaySeconds` | 5 | Wait before acting |
| `TofuBotPartyExit.RandomBots.ReleaseMaster` | 1 | Release random bots |
| `TofuBotPartyExit.RandomBots.TeleportBack` | 1 | Teleport released random bots back to where they joined |
| `TofuBotPartyExit.AddclassBots.Logout` | 1 | Log out class bots |
| `TofuBotPartyExit.AltBots.Logout` | 1 | Log out on-demand altbots |
| `TofuBotPartyExit.VerboseLogging` | 0 | Also log skipped bots and why |

### Bot spells

| Key | Default | Meaning |
|---|---|---|
| `TofuBotSpells.Enable` | 1 | Register the `tofu bot spells` strategy |
| `TofuBotSpells.Rules` | the four Arcane Torrent rules for spells 900000 and 900001 (empty if the key is missing from the conf) | Rules, separated by `;` |

### Bot mount

| Key | Default | Meaning |
|---|---|---|
| `TofuBotsAdjustments.Mount.Enable` | 0 | Turn the feature on |
| `TofuBotsAdjustments.Mount.Range` | 100 | Yards from the master within which bots mount with it |

### Bot questing

| Key | Default | Meaning |
|---|---|---|
| `TofuBotsAdjustments.Questing.Enable` | 0 | Turn the feature on. Registration happens only when it is 1 at server start; `.reload config` to 0 stops it at once |

### Dailies

| Key | Default | Meaning |
|---|---|---|
| `TofuBotsAdjustments.Dailies.Enable` | 0 | Turn the feature on. Registration happens only when it is 1 at server start; `.reload config` to 0 takes every bot off dailies |
| `TofuBotsAdjustments.Dailies.BigBossLevel` | 78 | An elite above this level is a big boss; at or below it, a boss. `passive follow` and `dailies healer` bots fight big bosses with their normal strategies |
| `TofuBotsAdjustments.Dailies.QuestTargetRange` | 40 | Yards from the master within which grind mode looks for quest targets |
| `TofuBotsAdjustments.Dailies.DefensiveHealthPct` | 50 | Health percent for Anti-Magic Shell or Icebound Fortitude |
| `TofuBotsAdjustments.Dailies.DeathPactHealthPct` | 20 | Health percent for Raise Dead and Death Pact |
| `TofuBotsAdjustments.Dailies.HealerTankHealthPct` | 55 | Health percent at or below which a `dailies healer` bot heals the tank (and itself) |
| `TofuBotsAdjustments.Dailies.HealerStopHealthPct` | 80 | Health percent at or above which it stops and follows again |
| `TofuBotsAdjustments.Dailies.HealerRange` | 40 | Yards from you within which it heals the tank |

### Gathering

| Key | Default | Meaning |
|---|---|---|
| `TofuBotsAdjustments.Gathering.Enable` | 0 | Turn the feature on. Registration happens only when it is 1 at server start; `.reload config` to 0 takes every bot off gathering |
| `TofuBotsAdjustments.Gathering.SearchRange` | 40 | Yards around the bot within which aggressive looks for skinnable mobs |
| `TofuBotsAdjustments.Gathering.LeashMargin` | 5 | Yards inside each pulled mob's leash the bot keeps to |
| `TofuBotsAdjustments.Gathering.MaxPull` | 6 | Most mobs pulled before it fights |
| `TofuBotsAdjustments.Gathering.StopPullHealthPct` | 55 | Health percent at or below which it stops pulling |
| `TofuBotsAdjustments.Gathering.StartPullHealthPct` | 70 | Health percent needed to start a pull |
| `TofuBotsAdjustments.Gathering.StartPullManaPct` | 30 | Mana percent needed to start a pull |
| `TofuBotsAdjustments.Gathering.MaxLevelAbove` | 2 | Most levels above the bot a pulled mob may be |

All keys except `TofuBotSpells.*` are re-read on `.reload config`.

## Install

1. Clone into the deploy set as `modules/mod-tofubots-adjustments`. The folder name sets the loader function `Addmod_tofubots_adjustmentsScripts()`.
2. Remove `modules/mod-tofu-bot-duels`, `modules/mod-tofu-bot-party-exit`, and `modules/mod-tofu-bot-spells`.
3. Re-run CMake and build worldserver.
4. Copy the conf as above and start the servers.

## Files

- `src/tofubots_adjustments_loader.cpp`: the loader; calls one `AddSC_` function per feature.
- `src/TofuBotsCommon.h`: helpers shared by the features (real-player test, bot type, own-bot test).
- `src/BotDuels.cpp`, `src/BotPartyExit.cpp`, `src/BotSpells.cpp`, `src/BotMount.cpp`, `src/BotQuesting.cpp`, `src/BotDailies.cpp`, `src/BotGathering.cpp`: one file per feature; `src/BotPassiveFollow.cpp` holds the `passive follow` strategy, `src/BotDailiesHealer.cpp` the `dailies healer` strategy, `src/BotDailiesCommon.h` the big boss test they share with `src/BotDailies.cpp`, `src/BotMountPick.cpp` the mount choice and cast shared by bot mount, `passive follow`, and gathering, `src/BotFollowCommon.cpp` the mount and attacker helpers shared by `passive follow` and gathering, and `src/BotGathering.cpp` the gathering strategies.
- `src/BotToggles.h`, `src/BotToggles.cpp`: per-character bot toggles (dailies, gathering), stored in `tofubots_bot_toggles`; rows of deleted characters go with the character and orphans are purged at startup.
- `data/sql/db-characters/tofubots_adjustments_01_bot_toggles.sql`: the toggle table; `revert/`: its revert.
- `conf/mod_tofubots_adjustments.conf.dist`: every setting, one section per feature.
