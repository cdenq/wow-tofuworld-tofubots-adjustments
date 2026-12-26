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

### Bot controller (`src/BotController.cpp`, keys `TofuBotsAdjustments.Controller.*`)

One behavior model for a player's own bots (`src/BotModel.h`, commands in `src/BotCommandTable.h`): a bot is in Default, Specialized (one task), Combat, or Dead. Its stance decides what the world may start, its master's commands what he starts, and whatever ends goes back to Default. Per kind of bot: 0 off, 1 log only, 2 live. It rests in battlegrounds and arenas, and in a vehicle the stock tactics decide.

Live:

- Outside Combat nothing that starts a fight runs, whatever stock strategy asks for it. In Combat the stock class strategies fight; a target they do not pick themselves the controller attacks. No fight is started in the air, or more than 100 yards from the master on Follow.
- Seven stances, the same on every job and against creatures, players, and random bots alike. Passive: nothing starts a fight. Pacifist: no fighting, still heals, cures, and buffs. Reactive: fights once the bot itself or its pet attacks, or is hit or cast on. Defensive: the same for anyone in the group within 30 yards of the bot; being chased is not enough. Aggressive: also every hostile target near. Belligerent: also neutral ones, but no neutral faction guards. Driven: also creatures needed for an unfinished quest of the bot or its master, hostile or not. Near is 40 yards from the master on Follow and 30 yards from the bot on Guard and Stay. Once in a fight a bot also takes adds that have not hit anyone yet. `set stance <name>` sets any of them. The controller keeps the stance through stock strategy resets.
- A fight or the bot's death ends a task; it does not start again by itself, and the bot goes back to Default: one on Follow comes to its master, from any distance. `stop` ends any task. Every task cut short is told to the master with its cause (`Fishing interrupted, attacked.`, `..., died.`, `..., attack order.`, `Rounding up interrupted, movement command.`, or `Stopped fishing.` for a job a command ended). Rests and loot runs the bot begins by itself stay silent.
- Reception (playerbots fork, `TofuReception.h`; TofuBot's Reception On and Reception Off): after `reception off` the bot takes nothing from its master, settings and `stop` included, until `reception on`. It hears no command, does not react to what he does (quests, vendors, flights, emotes, vehicle spells), and the windows cannot change it. What it is doing goes on, its stance still decides when it fights, also more than 100 yards from him on Follow, and Follow and Stay hold. Uninviting and logging out still work. Kept in memory: every login starts on.
- Stock eating and drinking is off, except for a Hardcore alt below its rest threshold.
- Server.log: `TofuBotsAdjustments: controller: <bot>: Default -> Combat: was attacked, <enemy> [Defensive, Follow].`

### Rest Up (`src/BotRest.cpp`, no keys)

`eat` or `drink` (TofuBot's Rest Up): the bot sits down until health and mana are both full. The automatic behavior `rest` sends the same order silently when the bot is out of combat, in Default, not on Passive, within 30 yards of its master on Follow, and at 50% health or mana or less. Only for bots the controller runs live.

An undead bot cannibalizes instead whenever the spell is ready and a humanoid or undead corpse lies within 15 yards. It walks there, but never breaks Stay or Guard for it. By a bot the spell restores 17.5% of its health and mana a second; a player's own stays at the stock 7% health every 2 s.

### Shadowmeld (`src/BotShadowmeld.cpp`, no keys)

An own Night Elf bot that is under attack at 25% health or less, and is no tank, drops everything and casts Shadowmeld. It stands still until it is back above 50% or 10 s are over. The core gives its threat back when the spell ends.

### Jobs (`src/BotJobs.cpp`, no keys)

One job per bot, saved as the toggle `job`: Normal, Dailies, or Gathering. `job <normal|dailies|gathering>` sets it, `job` says it, and `dailies` and `gathering <on|off>` set the same thing. A job registers what it changes (`TofuBots::Jobs::Hooks`), and this file applies it every 2 seconds. A job never changes what a stance attacks. Toggles from before the jobs are converted at the first look.

### Quest resets for online bots (`src/BotResets.cpp`, no keys)

- The core clears today's dailies, the weeklies, and the monthlies in memory only for game clients, so bots that were online at the reset kept their old lists. When the core moves a reset time forward, this clears the same list on every online bot, random bots included.
- Log line at each reset: `TofuBotsAdjustments: daily quest reset: cleared on N online bot(s).` (also `weekly`, `monthly`).

### Role (`src/BotRoles.cpp`, no keys)

Every own bot has a role setting, saved as the toggle `role`: Auto (the default) follows its talents; Tank, Healer, Melee DPS, or Ranged DPS swaps its combat rotation. Talents and gear are never changed. `src/BotRoleTable.h` lists the rotations of each class and role; a role its class has none for is refused.

- `role <auto|tank|healer|melee|ranged>` (whisper, or party chat for every own bot) sets it, and `role` says it.
- `role all` in party or raid chat (TofuBot's Check Group Roles): one of the master's bots counts the group's tanks, healers, melee DPS, and ranged DPS, names them, and says who is offline.
- The job wins over the role where it brings its own rotation (a Frost or Unholy death knight on Dailies); the role starts when the job is Normal again.
- A new invited class bot starts on Auto.

### Strategy Editor (`src/BotEditor.cpp`, no keys)

- `.tofuedit state`, `.tofuedit set <job|role> <word> <scope>`, and `.tofuedit reset <scope>`, on the addon command channel; the scope is a bot's name, or `class<class ID>` for the player's own bots of that class. The answer is the job and role of every own bot in the group (format at the top of the file).
- Reset sets the job to Normal, the role to Auto, the stance to Defensive, and the movement to Follow, and deletes the strategy changes playerbots saved for the bot.

### Spellbook (`src/BotSpellbook.cpp`, no keys)

- `.tofuspell list <name>` sends one own bot's spellbook to TofuBot's Cast Spells window: highest ranks, cooldowns, and profession skill, without recipes, mounts, companions, and languages (format at the top of the file).
- `selfcast <spell ID>` (whisper) casts a spell that needs no target: on the bot itself, or on the ground at its feet. It is a normal cast with every stock check, and the bot says why when it cannot. The bot finishes the cast before it follows, fights, or mounts, tries a broken one again (three times in all), and says `Cast <spell>` once it went off.

### Hearthstone (`src/BotHearthstone.cpp`, no keys)

- When a player sets his hearthstone, his own bots in his party or raid that are online get the same home, wherever they stand. Bots the innkeeper is hostile to are left out.
- Report: `Hearthstone set to <place>: all <n> bots.`
- `sync hearthstone` (TofuBot's Sync Hearthstone): the bot sets its home to its master's current one at any time, from anywhere, unless that town belongs to the other faction.

### Automatic behaviors (`src/BotAutoBehaviors.cpp`, no keys)

What a player's own bots do by themselves can be turned off per bot: the guild bank deposit, sell and restock, the hearthstone sync, class spells, talent points, putting on better gear, and Rest Up. Everything is on by default, and off stops only what happens by itself; the commands still work. Only what is off is stored (`auto off <key>` in `tofubots_bot_toggles`). The features ask `TofuAutonomousAlt::IsAutoBehaviorOn` in the playerbots fork, whose check is set here.

- `riding` (off until turned on): when you open a riding trainer, or learn a rank there, your bots learn what it teaches up to your riding skill, with their own gold and where they stand. No mounts.
- `loot`: in Default, out of combat, not on Passive, within 30 yards of its master on Follow, a bot the controller runs live loots corpses and objects that hold an item its quests need.
- `equip`: which gear a bot puts on by itself when it is better: soulbound (the default; bound gear and gear that never binds), traded (also what was handed to it in a trade), or anything. `roll`: how it votes on group loot: upgrades (the default; Need on an upgrade, else Pass), greedy (Need, else Greed), or unneeding (always Pass). The fork asks through `TofuGearRules.h`.
- TofuBot's Manage Auto-Behaviors window: `.tofuauto state [name]` and `.tofuauto set <bank|vendor|hearth|spells|talents|rest|riding|loot> <on|off> [name]`, `.tofuauto set equip <off|soulbound|traded|anything> [name]`, and `.tofuauto set roll <upgrades|greedy|unneeding> [name]`, for the named bot or every own bot in the group; the answers are hidden addon whispers with the prefix `TofuAuto`.
- Report: `Turned off automatic Sell and Restock: all <n> bots.`

### Bot inventory (`src/BotInventory.cpp`, no keys)

- The server side of TofuBot's Manage Inventory window: one own bot's worn gear, and every bag of its bags and bank with its slots. `place` puts an item in one bag or one slot: stacks merge, other items swap places. `.tofubag open <bot>`, `.tofubag close`, and `.tofubag item <equip|takeoff|use|move|place|mark|destroy> <bot> <item GUID> [argument]`; the answers are hidden addon whispers (format at the top of the file). While the window is open, a changed state is sent within a second. Marking for sale works on every own bot; destroying and putting on what binds only on characters of the player's own or a linked account.
- Equip puts the item on whether or not it is an upgrade, unbound bind on equip gear included. Moving between bags and bank works anywhere. Containers are opened and emptied (`src/BotContainers.cpp`, shared with fishing).
- Sell marks: a marked stack is sold at the bot's next Sell and Restock, whatever its usage, and is never deposited in the guild bank. Stored in `tofubots_bot_toggles` as `sell <item GUID>`; marks of items that are gone are deleted at startup.

### Errands (`src/BotErrands.cpp`, no keys)

- `sell and restock`: the bot walks to the nearest vendor that repairs (any vendor when its gear is whole), sells its junk, repairs, and buys ammo and class reagents, then goes on to the nearest vendor that sells what it still lacks, four vendors at most. `Sold and restocked (sold 5 items for 3g, repaired for 1g, and bought [Saronite Razorheads] for 2g).`
- `deposit guild bank`: the bot walks to the nearest guild vault and deposits its items and gold. `Deposited in the guild bank (12 items and 30g).`
- What is sold, bought, and deposited follows mod-autonomous-altbots' rules. Both are profession-style jobs (Profession tools and jobs, below) and search within `Tools.SearchRange` yards on the bot's map.

### Guild bank work (`src/BotGuildWork.cpp`, no keys)

- One order each, for one bot or all of them: `disenchant` (green, blue, and epic weapons and armor), `prospect` and `mill` (in fives), `combine leather` (leather scraps into whole leather, never into heavier leather), `combine motes` (motes, crystallized elements, lesser essences, and small dream shards), `pick locks`, and `open containers` (clams, crates, and unlocked boxes; never the Landro and Coinwhistle boxes).
- The bot walks to the nearest guild vault, takes a share out of the tabs in `Professions.GuildBankTabs`, works on it, puts the results back, and repeats until nothing is left that its skill allows. A share is what falls to each bot doing the same work, ten casts at most; gear, lockboxes, and containers go one at a time, and two bots never take the same item. Loot that binds on pickup stays with the bot.
- `Disenchanted (12).`, `Nothing to disenchant in guild bank tabs 1 and 2.`, `Left what is above its skill.`, `Has no Enchanting.`, `Stopped disenchanting (guild bank tabs 1 and 2 take nothing more: full, or its rank may not deposit there).` It is one of the jobs below; when it is ended early, what the bot still holds goes back. Every take from the bank counts toward the bot's daily withdrawals.
- `src/BotSpots.h`, `src/BotSpots.cpp`: where the guild vaults and mailboxes stand.

### Mail (`src/BotMail.cpp`, no keys)

- `check mail`: works from anywhere and takes nothing. One report for all bots: `Mail to pick up: 5 letters: Cents (4), Sense (1).`, `Cash on delivery: 2 letters, 35g: Cents (1, 30g), Sense (1, 5g).`, `Nothing to pick up: Dietroll.` Letters with only text do not count.
- `collect mail`: the bot walks to the nearest mailbox and takes every item and all gold, but never pays cash on delivery. `Collected mail (6 items, 12g).` What does not fit stays there.
- Letters are kept. Only a mailbox with 100 letters or more, which takes no mail from players soon after, loses its oldest letters without item, gold, or cash on delivery until it is below 100.

### Invite lists (`src/BotInvite.cpp`, key `TofuBotsAdjustments.Invite.StorageAccounts`)

- The server side of TofuBot's Invite Altbots and Invite ClassBot windows: `.tofuinvite list | state | add <name> | remove <name> | class <a|h> <class ID> <t|h|m|r>`, sent by the addon and answered with hidden addon whispers (prefix `TofuInvite`).
- The list holds every character of every player account, with item level, the role of both specs, and zone. Left out: random and class bots, dead Hardcore characters, characters whose challenge state differs from his, and GM accounts unless he is a GM.
- `Invite.StorageAccounts` names accounts whose characters only store items: their role is Other, whatever their talents. Read for each list, so `.reload config` is enough.
- `add` logs a character in and brings it into the group; `remove` takes it out and logs it out. Results go to the Playerbots channel, one line per result.
- `class` invites a free class bot, sets it to the player's level, gives it a premade spec of that role, and gears it at a random gear tier with the odds of the random bots.

### Stopping profession work (`src/BotTools.cpp`)

- `stop` ends any task, calls off an ordered attack, and does what the stock `reset` does: the bot drops its target, cast, and movement, and decides anew. `stop profession` ends any job. `stop training` ends only training (`train <profession>`, `fish train`, `train riding`). `stop action` ends the rest (`fish`, `harvest`, `buy tools`, `revive party`) and, out of combat, a cast in progress such as a craft; both end `qitem`, `selfcast`, Re-Buff, and `reclaim` too. `reset` and `reset botAI` end every job and task as well. In combat, `fish`, `harvest`, `train`, `buy tools`, riding and mount shopping, and errands are refused.

### Group flights (`src/BotFlights.cpp`, keys `TofuBotsAdjustments.Flights.*`)

- When a player learns a flight path, every own bot of his that is online learns it too, on any map. When he talks to a flight master, they learn that stop even if he knew it. `qnpc` with a flight master targeted sends the bots there to learn it.
- With his instant flight off, his own bots fly with him. Before takeoff the server checks that every bot can board (same map, within `Range`, alive, out of combat, every stop learned) and works out each fare with that bot's own reputation discount. A bot pays what it can and he pays the rest. When someone cannot board or he cannot cover the rest, nobody flies, no gold moves, he is told why, and the flight master's menu opens again.
- Takeoff: he goes first, then each bot `DelayMinMs` to `DelayMaxMs` after the one before it. Gold moves only once he is in the air.
- With instant flight on he goes alone. Stock playerbots' `taxi` action does nothing for own bots while the feature is on.
- `RememberToggle` saves the instant flight switch per character (`character_settings`, source `mod-tofubots-flights`); the core forgets it at logout.

### Riding (`src/BotRiding.cpp`, keys `TofuBotsAdjustments.Mount.*`)

Bots match how their master moves: on foot, in water, in Travel Form or Ghost Wolf, on a ground mount, on a flyer that stands, and flying. One table decides (`src/BotRideTable.h`), and one file carries it out: mounts, forms, take-off, landing, and flying over a master on the ground. Other features ask it and never mount, dismount, or set flight flags themselves.

- Who: every bot whose master is a real player on its map and in its group (a druid bot with druid forms on: any master), not in a battleground or arena, not a SelfBot. Checked twice a second per bot on the bot's map thread. In combat, or with a living target close by, stock playerbots decides.
- Mounts come from the spells the bot knows: the fastest of its kind by the spell's speed effects, riding skill, and the spell's area rules. A druid's flight form comes before its flying mounts. A flyer is taken only where the bot can take off.
- Not now: casting, loot in reach, indoors, an errand that needs the bot on foot, `stay`, no `mount` strategy, or below `Playerbots.UseGroundMountAtMinLevel`.
- `set mount <auto|ground|flying|form|foot>` (TofuBot's Mount slot), saved per bot. Auto, the default, is the table. The others are kept whatever the master does, also on Stay: Ground (ground mount, else a flying mount on the ground, else the travel form), Flying (flying mount, else as Ground), Form (Travel Form or Ghost Wolf, else on foot), and Foot. The bot gets off to loot, eat, drink, heal, cure, work, and fight, but not only to refresh buffs; Ground, Form, and Foot stay down beside a flying master. While a profession job or errand runs, the setting is Auto.
- `tests/ride_table_test.cpp` prints and checks every cell of the table for every kind of bot, with no server: `g++ -std=c++20 -Isrc tests/ride_table_test.cpp -o /tmp/ride_table_test && /tmp/ride_table_test`.
- Startup log line: `TofuBotsAdjustments: riding enabled (check every 500 ms, log 0).`

### Bot questing (`src/BotQuesting.cpp`, key `TofuBotsAdjustments.Questing.Enable`)

Questing commands for a player's own bots, whispered by the bot's master. Random bots and selfbots ignore them; autonomous alts obey only while grouped with that player.

- `ride`: the bot walks to your target and clicks it, which seats it in a vehicle or triggers a quest NPC's click (summoned vehicles included). When you target a player (the bot itself, another bot, or anyone) or nothing, each bot takes the nearest non-hostile creature to itself, within 40 yards, that it could get on (a click-to-ride NPC with spell click data, or a vehicle with a free seat, which can be your own vehicle). So whispering `ride` to one targeted bot seats that bot on the vehicle nearest to it, and `ride` in party chat with no target seats every bot on its nearest one. Stock `enter vehicle` works only within 5 yards and only on creatures that are vehicles; stock `leave vehicle` stays the way out. Mounts that need a lance (the Argent Tournament stabled mounts and the Trial of the Champion mounts) make the bot equip a lance from its bags (Argent Lance, Alliance Lance, or Horde Lance) as soon as it gets the command; it says `I need a lance to ride <mount>, and I have none (...)` when it has none. If it does not end up on the mount, or once it leaves it, it puts its own main hand and off hand back on and says `Put weapons back on (<weapons>).`; stock equip upgrades leave the lance alone until then. `ride` in party or raid chat gives one report for all your bots (`src/BotRideReport.cpp`), posted when every bot got on or failed (33 seconds at most): `Got on <vehicle>: x/y bots: ...`, one line per reason for the rest, `Equipped a lance: ...`, and the vehicle spell list below. A whispered `ride` is answered by that bot alone.
- `vcast <spell name | 1-6 | spell ID or link>`: the bot casts a spell of the vehicle it sits in, by name, by bar slot, or by spell ID, on your target (ground spells at the target's position). Stock `cast` searches only the bot's own spellbook. `vcast ?` whispered to a bot is answered with its vehicle's spells as links: `Vehicle spells (<vehicle>): 1 <link> 2 <link> ...` (TofuBot's window reads it). In party or raid chat all your bots share one report, one block per kind of vehicle and seat: `<Vehicle>, <driver, gunner, or passenger> spells n/m: <bots>.`, then `1. <link>` to `6. <link>`, `n/a` for an empty slot; `Vehicle spells: no bots in a vehicle.` when none is. The same block comes once when bots take a seat that can cast.
- `qitem [item]`: the bot takes your target without attacking it, walks into range and line of sight, stops, gets off its mount, and uses the quest item on it. It finishes the cast before it follows, fights, or mounts; a cast that something breaks is tried again, three times in all, and any later command of yours (Follow, Stay, Guard, `stop`, an attack order, another task) ends it. `Used <item> on <target>.` comes once the item was really used. With no item named it picks the quest item that fits the target best: first by data that names the target (the spell's `conditions` rows, source type 17 with the target as condition target 1, or source type 13 for nearby-entry targets, the spell focus, and a creature whose SmartAI answers the spell), then by the target being an unfinished objective of the item's own quest, then by the item belonging to a quest in its log; items whose quests are all finished are skipped. With nothing targeted, or a player targeted, the bot looks within 8 yards of you for a creature or object that data or an unfinished objective ties to one of its quest items (the best tie first, then the nearest to you; a creature whose script answered the item in the last minute comes last), else uses an item whose spell is limited to an area you stand in where you stand; your other bots that give the same command within 3 seconds use the same target when one of their items fits it. Ground-targeted items land at the target's position; items that target an object use the best-fitting object within 15 yards of the target. Stock `use` checks the item's spell against the bot itself before it reads any target, so unit-targeted quest items fail without a message. A walk that does not finish in 30 seconds is given up. `qitem ?` whispers one line per usable quest item kind in its bags, `Quest item: <link>x<count>`: the items `qitem` picks from.
- `qsync` (TofuBot's Sync Quests; needs the quest tally): whispered, that bot; in party or raid chat, every bot of yours that hears it gets each quest of your log it lacks and can take now (class, race, level, skill, reputation, chain, exclusive group, dailies done, and conditions as the core checks them), with your progress and quest items (not cloth, bars, and other trade goods). Item-started, giver-only, timed (with the time you have left), and escort quests are given too; no giver script runs. A listed class or faction copy, or a quest with the same title and zone, counts as the same quest. With a full log the bot first moves a quest you do not have to its quest shelf (mod-tofu-quest-shelf), else the new quest goes there. One report: `Synced quests: x/y bots match your quest log: ...`, what each got, then what the rest still lack and the step that gets them there, then the quests bots have that you do not.
- `qhard` (TofuBot's Wipe Quests), `qhard all`: the bot, or every bot of yours in your group, abandons every quest in its log and on its quest shelf and gets nothing back. `Wiped quests: x/y bots: ...`, then `Quests abandoned: <bot> (<n>), ...`.
- `qnpc`: target a quest giver; the bot walks to it, turns in every quest it has complete there, then accepts there the quests you have in your log or have turned in (any quest it can take when you are not on its map), through the same packets a player's client sends, so the giver's scripts run. For a quest of that giver with listed class and faction copies that the bot cannot have for its class or race (for example the death knight copy of an Argent Tournament champion daily, which another NPC gives), it turns in or accepts its own copy on the spot, as if that copy's quest giver stood next to it, and names it `(my death knight version)`. Each bot says what it did (`At <giver>: turned in ...; accepted ...`); with the quest tally on, a summary counts the bots that got it done within 45 seconds. The errand goes in front of the bot's movement and does not replace it: follow cannot call the bot back on the way, and goes on when it is done. A bot on Stay does it only when it stands next to the NPC, one on Guard only within its 10 yards. Summon, Follow, Stay, or Guard from you ends it. Quests the NPC offers that you do not have are named and left (`Not in your log, left <quest>`).
- Vehicle follow (automatic): a bot driving a vehicle drives the vehicle after you, or after your vehicle (`MoveFollow` on the vehicle). Stock follow moves the bot's body, not the vehicle.
- Vehicle spell mirror (automatic, `ServerScript::CanPacketReceive`): when you press a spell of a vehicle you drive, each of your bots in another vehicle with the same spell ID casts it on the same target or position, on its own range, line of sight, and cooldowns, even when your own cast fails. A press stays open for 3 seconds and gives at most one cast per bot; pressing again renews it. Bots do not move to get in range. Bots in your own vehicle and bots whose vehicle lacks the spell are skipped. Vehicle follow pauses while a charge runs.
- No playerbots edit: the strategy `tofu questing`, its triggers, and its actions are registered into the ten class registries at the first world tick (when the key is 1 at start) and `+tofu questing` is appended to `Playerbots.CombatStrategies` and `NonCombatStrategies`.
- Startup log line: `TofuBotsAdjustments: bot questing enabled (ride with lances, vcast, qitem, qsync quest sync, qhard quest wipe, qnpc, vehicle follow, vehicle spell mirror, vehicle spell list).`

### Playerbots channel (`src/BotChannel.cpp`, keys `TofuBotsAdjustments.Channel.*`)

A player's own bots report to him in a chat channel (`Playerbots` by default) instead of whispering. The playerbots fork (Tofu Worldview) offers every message a bot would whisper to its master, and its grouped error lines, to `TofuBotChannel`'s handlers, which this feature sets; lines are sent to their master alone, so another player in the channel sees only his own bots. With `WhisperReplies = 1` a bot answering a whisper command of the last 2 seconds still whispers, because TofuBot reads those answers. The master is put in the channel within about a second of having one of his own bots in his group (at least 5 seconds after login, after the client's own rejoin); his client's join and leave packets for the channel are watched, so after `/leave` the bots whisper again until his next login.

- Containers your bots open (Champion's Purse and the like) give one line, 4 seconds after the last one is opened: `Opened <item>: <bots>.`, or `Opened items: <bot> (<items>), <bot> (<items>).` when they opened different things.
- The client shows a channel only in a chat tab that has it ticked; the TofuSetup addon makes a "Bots" tab for it.
- Startup log line: `TofuBotsAdjustments: Playerbots channel enabled (channel 'Playerbots', whisper replies 1).`

### Quest tally (`src/BotQuestTally.cpp`, keys `TofuBotsAdjustments.QuestTally.*`)

When you accept, turn in, or abandon a quest while grouped, a round starts for the bots mod-autonomous-altbots multibox acts on for you (your own bots in your party or raid). Each bot that does the same says so; then one summary line (`Accepted <quest>: 17/20.`, `Turned in ...`, `Abandoned ...`) and a `Failed:` line with the names of the rest. Bots whose class or race can never take the quest are left out of the count, unless the quest has listed class and faction copies (mod-autonomous-altbots `Multibox.Counterparts` and `Multibox.QuestVersions`, read through the playerbots fork's `TofuQuestVersions`): then the bot's own copy counts in its place, and the summary adds `<n> did it with their own version.` The tally only reports: accepts (shares, then multibox's `AcceptFallback`), turn-ins, and abandons are done by mod-autonomous-altbots multibox. `qsync` and `qnpc` report here too.

- Startup log line: `TofuBotsAdjustments: quest tally enabled (mirror accept 1, wait 5 s).`

### Dailies (`src/BotDailies.cpp`, keys `TofuBotsAdjustments.Dailies.*`)

Daily-quest strategies for a player's own bots of every class. Whisper `dailies` to your altbot (class bots, and autonomous alts while grouped with you, too; never random bots or selfbots) to toggle it. What it runs depends on the class and the talent tree with the most points (playerbots' own `AiFactory::GetPlayerSpecTab`):

- A death knight whose tree has a variant (Frost, Unholy) runs it in place of its stock `frost` or `unholy` strategy, plus `dailies nc` out of combat. Reply `Dailies on (dailies frost).` or `Dailies on (dailies unholy).`
- Every other bot (healer specs and Blood death knights included) keeps its stock class and spec strategies and gets `dailies assist` in both engines. Reply `Dailies on (dailies assist).`


It is a job (above), stored per character in `acore_characters.tofubots_bot_toggles` (`src/BotToggles.cpp`), so it survives logouts and restarts, and is re-applied every 2 seconds, because playerbots resets a bot's strategies to its talent defaults on login, talent changes, and group changes.

- Death knight variants: `dailies frost`, `dailies unholy`.
- Every variant: Unholy Presence always (the stock DK strategies force Blood Presence, which is why a variant replaces them); Mind Freeze on interruptible casts; at `DefensiveHealthPct` Anti-Magic Shell when an enemy is casting a non-physical spell at the bot or a non-physical damage-over-time effect from an enemy is on it, else Icebound Fortitude; at `DeathPactHealthPct` Raise Dead when no ghoul is up, then Death Pact (Icebound Fortitude when Raise Dead cannot be cast: no corpse and no Corpse Dust); Horn of Winter; a rune spell that cannot be cast for lack of its rune casts Blood Tap first, only in combat and only when Blood Tap covers the shortfall; Deathchill right before Icy Touch, Howling Blast, and Frost Strike (the stock Deathchill action casts Frost Presence first, so the module has its own).
- What a dailies bot attacks is up to its stance; Driven goes for quest mobs. A target its stance picked itself, out of melee range, gets Death Grip, else Dark Command, else Icy Touch (death knight variants) or one ranged opener (`dailies assist`).
- Big boss: an elite, rare elite, boss, or rare of at least `BigBossLevel` with more than `BigBossMinHealth` maximum health (it also counts as an elite for every elite rule).
- Every death knight variant casts Horn of Winter on cooldown in combat (for its runic power) and never Bone Shield (stock playerbots' `nc` strategy keeps trying it).
- `dailies frost` modes, by the current target: big boss Army of the Dead first, then, once it is on cooldown, trinkets, the bot's own racial (Blood Fury or Berserking, whichever it knows), and Unbreakable Armor, then the boss rules; elite pack (an elite target with 3 or more elites within 8 yards of it, the target included) Death and Decay, then Howling Blast; boss (any other elite) Rune Strike, Icy Touch and Plague Strike while a disease is missing or has 3 seconds or less left (with Glyph of Disease and both diseases up, Pestilence refreshes them instead), Pestilence in place of Blood Strike while 2 or more adds in combat stand within Pestilence range of the boss and one of them lacks a disease or has one with 3 seconds or less left (the range is the spell's own radius, so Glyph of Pestilence's extra 5 yards count), Blood Strike, Death Strike, Frost Strike; aoe (no elite target, 3 or more enemies within 8 yards of it) Howling Blast, then Death and Decay while it cools down, then the single-target rules; single target Plague Strike, Blood Strike, Icy Touch, Frost Strike in melee range, and Death Coil or Icy Touch only while already running in (an instant cast does not stop the run). Deathchill goes only right before Howling Blast.
- `dailies unholy`: the frost rules with Anti-Magic Zone in place of Unbreakable Armor (once the bot is in melee range of a big boss, after Army of the Dead; Empower Rune Weapon first when no Unholy or Death rune is ready), no elite pack mode, Death Coil in place of Frost Strike, and no Deathchill or Howling Blast; aoe puts Icy Touch and Plague Strike on the enemy with the most health in the pack (without changing the bot's target), spreads them with Pestilence, then Death and Decay, then the single-target rules on the group's target; on a boss with 2 or more adds near it, diseases and Pestilence come first.
- Offtank (`dailies unholy` only): while you are dead, the first Unholy dailies bot of your group swaps to the stock `tank` and `tank assist` strategies in Frost Presence, says `I'm tanking until <you> is back up.`, and goes back to DPS (`Back to DPS.`) when you are alive again. While it tanks (`dailies offtank` on top of the stock tank strategy): Stoneform right at the takeover (within 10 seconds, when it knows Stoneform), Horn of Winter on cooldown, Icy Touch and Plague Strike kept on its target (recast at 3 seconds or less), Pestilence onto adds lacking them, and Death Strike as its main strike while both diseases are up and the runes are ready.
- `dailies assist`: the stock class and spec strategies run unchanged: the bot assists your target, attacks, heals the whole group at the stock thresholds (healer specs), and mounts and dismounts with you as stock playerbots and bot mount make it. It adds two things. Once per target its stance picked itself, out of melee range within 30 yards and in line of sight, it casts the first spell of its class list that it knows, has ready, and has in range: warrior Heroic Throw, then its ranged weapon (Shoot Bow, Shoot Gun, Shoot Crossbow, or Throw); paladin Avenger's Shield, Exorcism, Holy Shock, Hand of Reckoning, Judgement of Light, Wisdom, or Justice; hunter Arcane Shot, Serpent Sting; rogue its ranged weapon; priest Shadow Word: Pain, Mind Blast, Smite; death knight (Blood) Death Grip, Dark Command, Icy Touch; shaman Flame Shock, Earth Shock, Lightning Bolt; mage Frostbolt, Fireball, Fire Blast; warlock Shadow Bolt, Corruption, Immolate; druid Faerie Fire (Feral), Moonfire, Wrath, Faerie Fire. It stops for a spell with a cast time; taunts and grips share the group pull lock. And it takes off and lands with you. Class rules on top: warriors keep Commanding Shout up (Battle Shout is switched off, so their shouts do not fight) and, on a big boss in melee range, keep Sunder Armor at 5 stacks (recast at 6 seconds or less); Balance druids (by the tree with the most points) keep Mark or Gift of the Wild on the group (stock picks Gift in a group when the bot carries Wild Spineleaf) and Thorns on every tank within 30 yards (whoever playerbots counts as a tank, and a death knight bot on `dailies unholy` or tanking for its dead master); rogues never stealth (Stealth is switched off and dropped if it is up).
- Group lock: Mind Freeze, Death Grip, Dark Command, and the Hand of Reckoning, Death Grip, and Dark Command openers are skipped by a dailies bot when another dailies bot of the same group used one of them on that target in the last 1.5 seconds (interrupts) or 3 seconds (pulls).
- No playerbots edit: the death knight strategies, triggers, and actions are registered into the death knight registry, and the toggle and `dailies assist` (with the opener) into all ten, at the first world tick, when `Enable` is 1 at start, and `+tofu dailies toggle` is appended to `Playerbots.CombatStrategies` and `NonCombatStrategies`.
- Startup log line: `TofuBotsAdjustments: dailies enabled (variants: dailies frost, dailies unholy, dailies assist; big boss level 78 or higher with more than 300000 health).`

### Gathering (`src/BotGathering.cpp`, keys `TofuBotsAdjustments.Gathering.*`)

A job for your own paladin bots, and an order for any of your bots. `gathering on` and `gathering off` set the job (`gathering` alone reports; replies `Gathering on.`, `Gathering off.`, `Only paladins can gather.`, `I cannot gather.`). `round up` (TofuBot's Round Up) sends a bot of any class to pull mobs: `Rounding up.` or `Cannot round up, <why>.`

- Both: out of combat and outdoors the bot mounts at once (instant cast, a flyer where it can fly, `src/BotFollowCommon.cpp`) and stays mounted when you dismount (stock `check mount state` is switched off). It never loots, so the corpses are yours to skin. Crusader Aura while riding (an aura is never cast mounted unless the spell allows it); the stock paladin aura actions are switched off. The fight is its stock spec strategy.
- Gathering: stays mounted and follows through the group's fights (while mounted it neither attacks nor casts). It gets off when it is knocked off in a fight, when you are in combat and not mounted (a mount, Flight Form, or Swift Flight Form count as mounted), or for a target its stance picked itself. On foot it tanks: Righteous Fury, stock `tank assist`, Hand of Reckoning on a mob attacking another group member, else Righteous Defense on that member, in Devotion Aura; it mounts again when combat ends.
- Round Up: only on Follow, not on Passive or Pacifist, for bots the controller runs live. Out of combat, above `StartPullHealthPct` health and `StartPullManaPct` mana (below them it rests), it looks for mobs that are not elite, at most `MaxLevelAbove` levels above it, not in combat, of no faction with a reputation, within `SearchRange` yards of itself and 80 yards of you, and that no other bot is after; the nearest goes first, on the Gathering job skinnable ones before all others. It rides there, gets off, and tags the mob with the first ready spell of its class list, else one melee swing. Once that mob is on it, it goes for the next without fighting, from points within `CreatureLeashRadius` (worldserver.conf) minus `LeashMargin` of the spawn point of every mob on it. It stops pulling at `MaxPull` mobs, at `StopPullHealthPct` health, or when nothing more can be pulled, and fights them all together. Round after round, until Stop, a movement command, another order, a quiet stance, or its death. An attack does not end it.
- No playerbots edit: everything is registered into all ten class registries at the first world tick when `Enable` is 1 at start, and `+tofu gathering toggle` is appended to `Playerbots.CombatStrategies` and `NonCombatStrategies`.
- Startup log line: `TofuBotsAdjustments: gathering (paladins) and round up (every class) enabled (search 40 yards, leash margin 5 yards, at most 6 mobs, stop pulling at 55% health, start at 70% health and 30% mana).`

### Stuck trades (`src/BotTrades.cpp`, keys `TofuBotsAdjustments.Trades.*`)

For every player and bot. The core leaves a trade half open when the other side never answers the request (the window opens only on that answer), and when it tells a client "trade canceled" for an item that cannot be traded while keeping the trade on the server; until a logout or a flight path every later trade of that character then fails without an answer and the client says "You are already trading". With `Enable = 1`: a new trade request from a character that still holds a trade cancels the old one first, then the new trade starts; a request whose window has not opened after `OpenTimeoutSeconds` is cancelled ("Trade canceled" for both); a trade a client was told is cancelled but the server still holds is cancelled within a second. No playerbots edit (packet hooks on `CMSG_INITIATE_TRADE` and `SMSG_TRADE_STATUS`; cancels run on the world thread with the core's `Player::TradeCancel`).

- Startup log line: `TofuBotsAdjustments: stuck trade fix enabled (unanswered trade requests cancelled after 10 s, log 0).`

### Battlefield (`src/BotBattlefield.cpp`, keys `TofuBotsAdjustments.Battlefield.*`)

While the Wintergrasp battle runs, every character that enters the zone gets a war invite that only the client's Accept button answers; playerbots never answers it, so the core teleports bots out about 20 seconds later. With `Enable = 1`, every second a player's own bots (altbots, class bots, autonomous alts grouped with him) that hold an invite accept it once their master is in the battle, with the core's own `Battlefield::PlayerAcceptInviteToWar`, and join the first Wintergrasp raid of their side with room. Random bots are not changed. No playerbots edit.

With `PullBots = 1` (default), a player who joins the battle from outside the zone (the Dalaran battlemaster queue) gets his own bots pulled in once, at his join: each own bot in his party is invited with `Battlefield::InvitePlayerToWar` and accepted at once, and the core's `BattlefieldWG::OnPlayerJoinWar` teleports it to his side's start point, where he landed. Skipped, and not tried again until he leaves and rejoins the battle: bots dead, on a flight path, in a dungeon, raid, battleground, or arena, below `Wintergrasp.PlayerMinLvl`, already invited or in the battle, or when the side is full.

- Startup log line: `TofuBotsAdjustments: battlefield invites enabled (own bots accept the Wintergrasp war invite once their master is in the battle; pull bots 1; log 0).`; with `Log = 1`, `TofuBotsAdjustments: <bot> accepted the war invite of battlefield 1 with <master>.`, `TofuBotsAdjustments: <bot> joined the battle of battlefield 1 with <master> from zone <id>.`, or `TofuBotsAdjustments: <bot> was not pulled into battlefield 1 with <master> (<reason>).`

### Fishing (`src/BotFishing.cpp`, key `TofuBotsAdjustments.Fishing.Enable`)

Whisper or party chat from the bot's master (own bots only). A profession job (Profession tools and jobs, below).

- `fish train` (TofuBot's Fish): fishes and trains Fishing in one loop that checks, in order: it knows Fishing and Auto-Fishing (mod-autofish); it has a fishing pole (else a tool trip); below 450, the next rank at the nearest fishing trainer within `TrainRange` (short of gold, first the nearest guild vault, else it asks you and keeps fishing); it opens unlocked containers such as junk boxes and clams, and with fewer than 2 free bag slots it sells junk and deposits at the nearest vendor and guild vault within `TrainRange`, then fishes on (part of fishing, so the automatic behavior switches do not stop it; it never uses its own bank); when that frees nothing it fishes until its bags are completely full, tries once more, and only then stops; it fishes where it stands, at its last spot, or at the nearest shore within `WaterRange`. At 450 it says `Fishing is at 450, fishing on.` and goes on as `fish`. Anything it cannot do ends it with the reason.
- `fish`: the same loop without the ranks.
- `stop fishing` or `stop profession`: ends it and puts the weapons back; then, with a vendor or guild bank within `ServiceRange`, the bot sells its junk and deposits its items there, each only while that automatic behavior is on for it. A movement command ends it without that trip.
- While it fishes its put-away weapons are never sold or deposited. Attacked itself, it puts its weapons on, defends, and goes on fishing after the fight.
- Logging the bot out or restarting the server ends it; its weapons go back on at the next login.

### Profession tools and jobs (`src/BotTools.cpp`, keys `TofuBotsAdjustments.Tools.*`)

Every profession job (`train <profession>`, `fish`, `harvest`, `buy tools`, `train riding`, `buy mount`) runs over the bot's stance and movement mode: it moves by itself, does not follow, and stays out of fights except to defend itself; the master's attack commands still run. When it ends, the stance and movement mode go on, and a bot on Stay or Guard walks back to its spot. One job runs at a time: a new one ends the others.

- `stop profession`: ends whatever job runs: `Stopped <what>.`, or `Not busy with a profession.` Follow, Stay, or Guard from you ends it too; a summon does not.
- Tools: before it trains or fishes, the bot gets the tools of that profession from its bags, its own bank (taken directly), the guild bank (every tab its rank may take from, at the nearest vault), or a vendor within `SearchRange` yards on its map (gold it lacks from the guild bank); with none of them it stops and says why.
- `buy tools` (TofuBot's Purchase Gathering Tools): the same for a Skinning Knife, Mining Pick, and Fishing Pole, each only when the bot has the skill: `Got tools (...)`, `Could not get a tool, <reason> (<item>)`, `Has every gathering tool it needs.`, `No gathering skill, so no tool to get.`
- The jobs and `stop profession` need no key; `Tools.Enable` turns only `buy tools` on.

### Riding and mounts on command (`src/BotRideShop.cpp`, keys `TofuBotsAdjustments.RideShop.*`)

Whisper or party chat from the bot's master (own bots only). `train riding`: the bot learns the riding ranks up to its master's riding skill, and Cold Weather Flying when he has it, at the nearest riding trainers on its map, then does what `buy mount` does. `buy mount`: the bot checks that it knows a mount for its riding skill (75: ground 60%; 150: ground 100%; 225: ground 100% and flying 150%; 300: ground 100% and flying 280%; a druid's flight form counts as its flyer), then buys and learns the cheapest vendor mount of each kind it lacks. Both walk there, pay with the bot's own gold, do what the gold covers, and say what is left out and why.

- Startup log lines: `TofuBotsAdjustments: ride shop found <n> riding trainer spawn(s) and <m> mount vendor spawn(s).`, `TofuBotsAdjustments: ride shop enabled (train riding, which also buys mounts, and buy mount; trainers and vendors within 1500 yards on the bot's map).`

### Profession training (`src/BotProfessions.cpp`, keys `TofuBotsAdjustments.Professions.*`)

Whisper or party chat `train <profession>` from the bot's master (own bots only): `alchemy`, `blacksmithing`, `enchanting`, `engineering`, `inscription`, `jewelcrafting`, `leatherworking`, `tailoring`, `cooking`, or `first aid`; `train stop` stops it. The bot must be in its master's guild and at the guild hub (mod-autonomous-altbots' `AutonomousAltBots.Hub.*` point and radius). It levels the profession to its target, the skill its profession bonus needs: Alchemy 435 (the Northrend flasks Mixology boosts), Blacksmithing 400, Enchanting 400, Engineering 410, Inscription 400, Jewelcrafting 375 (dailies), Leatherworking 400, Tailoring 420, Cooking 350 (dailies), First Aid 400 (past 350 the only trainer bandage is Frostweave Bandage, so it stops where that turns gray if that is below 400).

- Plan: from its bags and guild bank tabs `GuildBankTabs`, at each skill the recipe with the lowest gold cost per expected skill point (bags and tabs free, ties to fewer casts, then to the recipe whose scarcest reagent is most plentiful there; hub vendor items at their price; intermediates as recipes; dust, essences, shards, gems, and pigments by disenchanting, prospecting, or milling tab items, from the loot tables' expected yields). Skill gain follows the live `SkillGain.Crafting` and the four `SkillChance` bands (as Tofu core patch 0002 applies them). It trains only the ranks and recipes the plan uses, from hub trainers first; only when no trainer or known recipe can raise the skill at all does it learn a recipe from a recipe item (pattern, plan, manual, formula, design) in its bags or those tabs that its skill and level allow, picking the one that stays useful longest, and then crafts it (it never buys recipes from vendors; when nothing helps but a recipe it cannot learn yet, or none at all, it names a recipe item it could learn now, for example `Recipe: Nightfin Soup`, and waits for it), and after the target the profession's bonus recipes.
- Run, a hands-off loop to the target: it walks to a guild vault and takes the planned items and the gold the plan costs beyond what it carries, then to the hub vendors, trainers, and crafting stations, and crafts; Enchanting enchants its own equipped gear (overwriting enchants). After each plan it puts back into the tabs what it crafted, what is left of what it withdrew, and the unused gold it withdrew (it keeps its own gold and its tools), then plans again.
- Missing materials: when nothing can be made from its bags, the tabs, and the hub vendors, it names what to bring for the next stretch, picking the recipe that needs the fewest missing items per skill point (for example `I need 12 [Copper Bar] (or 24 [Copper Ore]) and 6 [Rough Stone] to go on with Jewelcrafting from 15 to 50 ([Delicate Copper Wire]). Put them in guild bank tab 1 or 2 or trade them to me, and I will go on.`), then walks to the nearest guild vault of the hub and waits there. Short of gold (its own plus the guild bank's): `I need <gold> more for <profession> training and supplies ... Trade it to me and I will go on.`, then waits. A wait ends when its bags or gold change (a trade) or every 30 seconds (it reads the tabs again); each line is said once.
- It stops only on `train stop`, `stop profession`, a movement command from its master, another profession job, a tool it cannot get, a rank its level cannot train, no hub trainer for the next rank, three plans in a row that raised nothing, or the target. Leaving the hub pauses it until it is back; logging the bot out or a server restart ends it, and guild bank items it still holds stay in its bags (toggle `profession training` in `acore_characters.tofubots_bot_toggles`).
- Lines: `Training <profession> to <target>: ...` at the start, a plan summary (`Training <profession> from <n> to <m>: about <n> crafts, <gold> for training and supplies ...`) at the start and after each wait, the asks above, what it put back after each plan, and at the end `<profession> <start> to <end>. Done training.` or `... Stopped training: <reason>.` Every line it says and each step (withdrawals, purchases, recipes learned, plans made again) also go to Server.log as `TofuBotsAdjustments: train <bot>: <text>`.

### Harvest (`src/BotHarvest.cpp`, keys `TofuBotsAdjustments.Harvest.*`)

Whisper or party chat `harvest`, `harvest herbs`, `harvest ore`, or `harvest skins` (TofuBot's Gather, Pick, Mine, and Skin) from the bot's master (own bots only). The bot gathers every herb, ore node, and skinnable corpse, or only the one kind, within `Range` yards that it has the skill and the tool for (stock playerbots' loot rules), nearest first, with stock playerbots' loot actions, says `Gathering (<n>).` or `Nothing to gather nearby.`, and `Done gathering.` at the end (`Mining (<n>).`, `No ore nearby that it can mine.`, and `Done mining.`, and so on).

### Skills (`src/BotSkills.cpp`, no keys)

`skills` in party or raid chat from the bots' master (own bots only): one report for all of them, a line per skill with every bot that has it, the highest first: `Alchemy: Cents (435/450, Elixir Master), Sense (210/225).` Primary professions by name, then Cooking, First Aid, Fishing, Riding (`Riding (yours is 300): ...`), and Lockpicking; skills nobody has get no line. The numbers are the pure skill (no racial or item bonus) and the cap of the trained rank. Specializations: Elixir, Potion, and Transmutation Master; Armorsmith, Weaponsmith, and Master Axesmith, Hammersmith, and Swordsmith; Gnomish and Goblin Engineer; Dragonscale, Elemental, and Tribal Leatherworking; Mooncloth, Shadoweave, and Spellfire Tailoring.

Whispered to one bot, that bot answers with two lines, `Primary: ...` and `Secondary: ...`.

- Startup log line: `TofuBotsAdjustments: skills command enabled (one line per skill with every bot that has it, rank caps, specializations).`

### Warrior stances (`src/BotWarriorStance.cpp`, no keys)

Every warrior bot, random bots included, keeps the stance of its rotation: Battle Stance for Arms, Berserker Stance for Fury, Defensive Stance for Protection (a role chosen by the player counts). A bot that has not learned that stance takes Battle Stance, and one that has not learned that either takes none. Out of combat it is a buff like any other: checked every 2 s, not while mounted, in a vehicle, sitting, resting, or casting, and not on Passive. In combat stock playerbots casts the stance, and this feature only the Battle Stance fallback.

- Startup log line: `TofuBotsAdjustments: warrior stances enabled (every warrior bot: the stance of its rotation, else Battle Stance, else none).`

### Strategy sync (`src/BotStrategySync.cpp`, no keys)

At an altbot's or class bot's login, playerbots applies the `co` and `nc` lists it saved at the bot's last strategy change (`PlayerbotRepository::Load`), which drops any Tofu strategy added since (the fork leaves the saved stance and movement strategies out, so a player's bots always log in on Defensive and Follow). Every 5 s each bot that is not a random bot gets back every `+tofu ...` strategy of `Playerbots.CombatStrategies` and `NonCombatStrategies` it lacks, so new commands (such as `skills`) work on every bot. Log: `TofuBotsAdjustments: put strategy '<name>' back on <bot> (<engine> engine; its saved strategy list did not have it).`

### Pacifist and Passive stances (`src/BotPassive.cpp`, key `TofuBotsAdjustments.Passive.Enable`)

The stances of a player's own bots are described under the controller, above. With this key the module adds:

- `pacifist` (new strategy, both engines): never fights, not even when hit (no attacks, no spells on enemies, no area spells or attacking totems and traps around itself; a bot still swinging when it applies stops); still heals, cures, buffs, eats, drinks, loots, and takes every command.
- `passive` (the stock name, so random bots keep stock passive): does nothing but take commands, follow or stay, and mount; no spells (heals, cures, and buffs included), no eating or drinking.

The master's commands run over the stance: on an attack command the stance rests, pets included, until the order ends (Orders, below), then it returns without a word. Summon, `mark`, and `tag` always run. The stock `follow` whisper removes `passive` (stock behavior); TofuBot's Follow button does not.

Follow in a fight (`follow`, or `nc` with `+follow`) calls a bot on Defensive or Aggressive back: when it fights more than 10 yards from you it drops the fight and runs to you, pets included, casting nothing. Once it is within 10 yards, or after 15 s, its stance decides again, so it fights on when your group is still attacked. An attack command, Stay, Guard, Pacifist, or Passive ends the way back. Strategy `tofu recall`, both engines. A line with an `@...` prefix calls no one back.

### Orders (`src/BotOrders.cpp`, no keys)

The master's one-off commands, for his own bots, on top of the stance and the movement mode, which go on when a command is done.

- Attack (`attack`, `pull`, `pull rti`, also with `@tank` and the like): on every stance the bot fights, heals, and cures as its class does until the target is dead or gone, the bot is more than 100 yards from you, or you say Follow, Pacifist, or Passive. If it loses the target before that, it attacks it again. Stay and Guard keep their limits.
- `summon`: always teleports the bot to you, in combat too (it stays in combat and goes on fighting). It does not repair (`sell and restock` does). What the bot was doing goes on where it lands. A bot steering a vehicle brings it, unless a player sits in it or it is rooted; a bot in a seat that does not steer (a passenger, a gunner on a scripted flight, a fixed turret) is left alone and says so. Dead bots and ghosts come without being revived (the core itself revives a ghost that enters the instance its body lies in). Only an entry the core refuses, a battleground it is not in, or your flight path stops it: `Could not come, <why>.`
- Dead bots do nothing by themselves outside battlegrounds: no automatic release, no run to the corpse, no graveyard teleport. Resurrections cast on them, soulstones, and Reincarnation work. They release on `release` and when you release. A ghost on Follow follows you (playerbots fork, `FollowAction::CanDeadFollow`).
- `add all loot` (TofuBot's Loot Nearby): the bot loots, one after the other, every corpse, chest, and object its quests need within 40 yards, in every loot method, and takes all it may; objects a quest wants clicked too. No herbs, ore, fishing pools, or skins. Every bot takes its own copies (quest items, items for everyone) from the same corpse; for the rest one bot goes to each target, and the others wait until it is done. `Looted: <bot> (<n>).`, `Nothing to loot nearby.`
- `reclaim` (TofuBot's Revive at Corpse): one look, then the order is over. A ghost at its body revives when its death timer is done; else it says how long the timer still runs, `Timer not done: <bot> (<n> s).`, and does not revive when it ends. A ghost farther away runs to its body first while you are alive; while you are dead it keeps following you (`Too far from its body: <bot> (<n> yd).`). It releases nobody: `Spirit not released: <bot>.`, or, when no dead bot has released, `Nobody can revive at a corpse yet, press Release Spirit first: <bots>.` One report: `Revived at their bodies: x/y bots: ...` and one line per reason (also `Could not reach its body`, `Body is on another map, summon it there first`). A movement command ends the run.
- Startup log line: `TofuBotsAdjustments: orders for own bots enabled (...)`.

### Reviving the dead (`src/BotRevive.cpp`, key `TofuBotsAdjustments.Revive.Automatic`)

- `revive party` (TofuBot's Revive via Spell or Item), whisper or party chat: each bot revives the dead of its group within 30 yards of itself until nobody is left. First whoever can revive with a spell, then with an item, then everyone else; players before bots in each.
- It uses its class spell and drinks when it is short of mana. Without a spell it can cast it uses an item (Goblin Jumper Cables, the XL ones, or the Gnomish Army Knife). One bot per body. It breaks a cast off when the body no longer needs it. Dead bots that heard the order with the group help once they are revived.
- One report at the end: `Revived: <name> (by <bot>), ...`, offers not accepted yet, bodies left and why, and why a bot had to stop (`Cannot revive any more, item on cooldown: <bot> (28 min).`).
- The 30 s timer of a PvP death does not hold it back. Every dead bot grouped with a real player, random bots included, takes a resurrection at once, whoever casts it, outside battlegrounds and arenas. A player gets the offer and can accept when his timer is done.
- With `Revive.Automatic = 0` own bots revive nobody by themselves out of combat. Rebirth in combat, soulstones, and Reincarnation stay.

### Movement modes (`src/BotStances.cpp`, key `TofuBotsAdjustments.Stances.Enable`)

- Follow (stock `follow`) plus a reach check: every 2 s a following bot more than 15 yards from its master asks the path finder for a walkable path; with its master on another map, or no path twice in a row, it stops and whispers once `I can't reach you from here, so I'm staying put. Summon me or come back.`, and follows again by itself once a path exists. Skipped on taxis, transports, and vehicles, while the master flies, or while the bot can fly.
- Guard (new strategy `hold ground`, both engines; off while the bot also has `follow`): the bot holds the spot where it stood when you gave the command (below). Within 10 yards of it the bot moves as stock lets it (steps up to melee, backs off to cast or shoot, dodges, walks to heal); it never flees, never reaches or charges a target farther than 10 yards plus that reach from the spot, and walks back to the spot (out of combat after standing still for 1.5 s, in combat when it is more than 13 yards off).
- On Guard, out of combat and idle on its spot, a bot stands with its weapon drawn in the ready stance (looks only).
- Stay (the stock name `stay`): none of the bot's own movement (no dodging, backing off, reaching, going behind, formation moves, or walking to loot) and no Charge, Intercept, Intervene, Feral Charge, Shadowstep, Blink, or Disengage; it attacks what is in reach or range and turns to face its target. Knocked off its spot, it walks back to it (stock `move to position`). Summon, commands, and the Tofu fishing, training, and errand trips still move it.
- The spot of Guard and Stay: where the bot stood when you gave the command (TofuBot's buttons, `stay`, or `nc`/`co` with `+stay` or `+hold ground`, in a whisper, party, or raid chat). It lasts through fights; giving the command again takes a new one, and a summon or another teleport moves it to where the bot lands. It is kept in memory: after a login the bot holds where it stands. A bot that stands still more than `Playerbots.ReactDistance` yards away takes a new spot there. While either mode is on, a core follow left over from the formation is ended, so the bot does not trail you.

After a stance or movement command (TofuBot's buttons, `follow`, `stay`, or `nc` with one of them) your bots report what they are on now in one line: `Stay: all 19 bots.` A bot that is not on it after 10 s says `Did not switch to Stay.` A line with an `@...` prefix gets no report.

Random bots and selfbots keep stock follow and stay.

### Mark and tag (`src/BotMarkTag.cpp`, no keys)

Party chat `mark` (TofuBot's Group Mark button) puts Hunter's Mark on your current target, the only player spell that marks a mob without pulling it. One hunter among your own bots in the group does it: the best mark (highest rank, then most Improved Hunter's Mark points, then the Glyph of Hunter's Mark, then one already in range, then the nearest). It walks into range unless it is on Stay, casts even when the mob is already marked (a better mark replaces a weaker one), and says `Hunter's Mark on <target>.`. When no one can, one line: `No hunter in your group can mark <target>.`, `No hunter in your group knows Hunter's Mark.`, or `No hunter in your group can mark <target> right now (...).` (every hunter with it is out of range on Stay or out of mana). Works in every stance.

Party chat `tag` (TofuBot's Group Tag button) pulls your current target with a spell that does no damage; nothing happens when anyone in your group is already fighting it. One bot does it, in this order: a tank's own taunt (Taunt in Defensive Stance, Growl in bear form, Dark Command); the debuffs (Faerie Fire, Faerie Fire (Feral) in Cat Form, Curse of Weakness, Curse of Tongues, Curse of the Elements, Curse of Exhaustion, Concussive Shot, Scorpid Sting, Slow); other taunts (Distracting Shot, Taunt, Dark Command, Growl); Death Grip last. Within a step a bot already in range goes first. Left out because they deal damage or are not tags: Hand of Reckoning, Faerie Fire (Feral) in Bear Form, Chains of Ice, Judgements, crowd control, interrupts, dispels, and melee-only spells. Right after the cast the tagger stops attacking (auto attack and Auto Shot off, no target); then its stance decides what it does. It says `Tagged <target> with <spell>.`; when no one can: `No one in your group can tag <target> without damaging it.` or `No one in your group can tag <target> right now (...).` (out of range on Stay, wrong form or stance, on cooldown, or out of power).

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

### Bot questing

| Key | Default | Meaning |
|---|---|---|
| `TofuBotsAdjustments.Questing.Enable` | 0 | Turn the feature on. Registration happens only when it is 1 at server start; `.reload config` to 0 stops it at once |

### Playerbots channel

| Key | Default | Meaning |
|---|---|---|
| `TofuBotsAdjustments.Channel.Enable` | 0 | Bots report in the channel instead of whispering |
| `TofuBotsAdjustments.Channel.Name` | Playerbots | The channel's name |
| `TofuBotsAdjustments.Channel.WhisperReplies` | 1 | Answers to whisper commands stay whispers (TofuBot reads them) |

### Quest tally

| Key | Default | Meaning |
|---|---|---|
| `TofuBotsAdjustments.QuestTally.Enable` | 0 | Quest rounds, `qsync`, `qhard`, and `qnpc` summaries |
| `TofuBotsAdjustments.QuestTally.WaitSeconds` | 5 | Seconds a round waits before it names the bots that did not follow |

### Dailies

| Key | Default | Meaning |
|---|---|---|
| `TofuBotsAdjustments.Controller.AltBots`, `.ClassBots`, `.AutonomousAlts` | 0 | The behavior controller per kind of bot: 0 off, 1 log only, 2 live (reloads) |
| `TofuBotsAdjustments.Invite.StorageAccounts` | "" | Accounts whose characters have the role Other in Invite Altbots, separated by commas (reloads) |
| `TofuBotsAdjustments.Dailies.Enable` | 0 | Turn the feature on. Registration happens only when it is 1 at server start; `.reload config` to 0 takes every bot off dailies |
| `TofuBotsAdjustments.Dailies.BigBossLevel` | 78 | A big boss is an elite, rare elite, boss, or rare of at least this level with more than `BigBossMinHealth` maximum health; any other elite is a boss. |
| `TofuBotsAdjustments.Dailies.BigBossMinHealth` | 300000 | Maximum health a big boss has more than (as the server reports it, after scaling) |
| `TofuBotsAdjustments.Dailies.DefensiveHealthPct` | 50 | Health percent for Anti-Magic Shell or Icebound Fortitude |
| `TofuBotsAdjustments.Dailies.DeathPactHealthPct` | 20 | Health percent for Raise Dead and Death Pact |

### Gathering

| Key | Default | Meaning |
|---|---|---|
| `TofuBotsAdjustments.Gathering.Enable` | 0 | Turn the feature on. Registration happens only when it is 1 at server start; `.reload config` to 0 takes every bot off gathering |
| `TofuBotsAdjustments.Gathering.SearchRange` | 40 | Yards around the bot within which aggressive looks for skinnable mobs |
| `TofuBotsAdjustments.Gathering.LeashMargin` | 5 | Yards inside each pulled mob's leash the bot keeps to |
| `TofuBotsAdjustments.Gathering.MaxPull` | 6 | Most mobs pulled before it fights |
| `TofuBotsAdjustments.Gathering.StopPullHealthPct` | 55 | Health percent at or below which it stops pulling |
| `TofuBotsAdjustments.Gathering.StartPullHealthPct` | 50 | A pull starts above this health percent |
| `TofuBotsAdjustments.Gathering.StartPullManaPct` | 50 | A pull starts above this mana percent |
| `TofuBotsAdjustments.Gathering.MaxLevelAbove` | 2 | Most levels above the bot a pulled mob may be |

### Stuck trades

| Key | Default | Meaning |
|---|---|---|
| `TofuBotsAdjustments.Trades.Enable` | 0 | Clear stuck trades |
| `TofuBotsAdjustments.Trades.OpenTimeoutSeconds` | 10 | Seconds before an unanswered trade request is cancelled (3 to 300) |
| `TofuBotsAdjustments.Trades.Log` | 0 | Log each cancelled trade |

### Battlefield

| Key | Default | Meaning |
|---|---|---|
| `TofuBotsAdjustments.Battlefield.Enable` | 0 | Own bots accept the Wintergrasp war invite once their master is in the battle |
| `TofuBotsAdjustments.Battlefield.PullBots` | 1 | A player's own bots join the battle with him once when he joins it, wherever they are in the open world |
| `TofuBotsAdjustments.Battlefield.Log` | 0 | Log each war invite a bot accepts, and each bot pulled or skipped |

### Fishing

| Key | Default | Meaning |
|---|---|---|
| `TofuBotsAdjustments.Fishing.Enable` | 0 | The `fish` and `stop fishing` commands (read at startup to register) |
| `TofuBotsAdjustments.Fishing.ServiceRange` | 50 | Yards to a vendor and a guild bank the bot visits after fishing (0 = off) |
| `TofuBotsAdjustments.Fishing.TrainRange` | 1500 | Yards to the guild vault and vendor for `fish` and `fish train`, and the fishing trainer for `fish train`, on the bot's map |
| `TofuBotsAdjustments.Fishing.WaterRange` | 100 | Yards around the bot to look for fishable water for `fish` and `fish train` (20 to 300) |

### Buy tools

| Key | Default | Meaning |
|---|---|---|
| `TofuBotsAdjustments.Tools.Enable` | 0 | The `buy tools` command (read at startup to register) |
| `TofuBotsAdjustments.Tools.SearchRange` | 1500 | Yards from the bot to the farthest vendor it walks to (at least 50) |

### Riding and mounts

| Key | Default | Meaning |
|---|---|---|
| `TofuBotsAdjustments.RideShop.Enable` | 0 | The `train riding` and `buy mount` commands (read at startup to register) |
| `TofuBotsAdjustments.RideShop.SearchRange` | 1500 | Yards to the farthest riding trainer or mount vendor on the bot's map |

### Profession training, harvest, stances, and movement

| Key | Default | Meaning |
|---|---|---|
| `TofuBotsAdjustments.Professions.Enable` | 0 | The `train` command (read at startup to register) |
| `TofuBotsAdjustments.Professions.GuildBankTabs` | "1,2" | Guild bank tabs it takes from and puts back into |
| `TofuBotsAdjustments.Harvest.Enable` | 0 | The `harvest` command (read at startup to register) |
| `TofuBotsAdjustments.Harvest.Range` | 40 | Yards around the bot (5 to 100) |
| `TofuBotsAdjustments.Passive.Enable` | 0 | Pacifist and Passive stances (startup only) |
| `TofuBotsAdjustments.Revive.Automatic` | 1 | 1: own bots also revive by themselves out of combat (stock); 0: only on `revive party` |
| `TofuBotsAdjustments.Stances.Enable` | 0 | Follow reach check, Guard, and Stay (startup only) |

All keys except `TofuBotSpells.*`, `Passive.Enable`, and `Stances.Enable` are re-read on `.reload config`.

## Install

1. Clone into the deploy set as `modules/mod-tofubots-adjustments`. The folder name sets the loader function `Addmod_tofubots_adjustmentsScripts()`.
2. Remove `modules/mod-tofu-bot-duels`, `modules/mod-tofu-bot-party-exit`, and `modules/mod-tofu-bot-spells`.
3. Re-run CMake and build worldserver.
4. Copy the conf as above and start the servers.

## Files

- `src/tofubots_adjustments_loader.cpp`: the loader; calls one `AddSC_` function per feature.
- `src/TofuBotsCommon.h`: helpers shared by the features (real-player test, bot type, own-bot test).
- `src/BotDuels.cpp`, `src/BotPartyExit.cpp`, `src/BotSpells.cpp`, `src/BotRiding.cpp`, `src/BotQuesting.cpp`, `src/BotDailies.cpp`, `src/BotGathering.cpp`: one file per feature; `src/BotMountPick.cpp` holds the mount choice and cast, `src/BotFollowCommon.cpp` the mount and attacker helpers for gathering, and `src/BotGathering.cpp` the gathering strategies.
- `src/BotRideReport.h`, `src/BotRideReport.cpp`: the one report of a `ride` command, and the vehicle spell list.
- `src/BotOrderedCast.h`, `src/BotOrderedCast.cpp`: a cast the master ordered (`qitem`, `selfcast`), which nothing the bot does by itself may break.
- `src/BotOrders.h`, `src/BotOrders.cpp`: attack, summon, release, and `reclaim`.
- `src/BotRevive.cpp`: `revive party`; `src/BotLoot.h`, `src/BotLoot.cpp`: Loot Nearby.
- `src/BotAutoBehaviors.h`, `src/BotAutoBehaviors.cpp`: the automatic behaviors and `.tofuauto`; `src/BotErrands.cpp`: `sell and restock` and `deposit guild bank`.
- `src/BotGuildWork.cpp`: work on what lies in the guild bank; `src/BotSpots.h`, `src/BotSpots.cpp`: guild vaults and mailboxes.
- `src/BotMail.cpp`: `check mail` and `collect mail`.
- `src/BotInventory.cpp`: `.tofubag` and the sell marks; `src/BotContainers.h`, `src/BotContainers.cpp`: opening containers and using items.
- `src/BotChannel.h`, `src/BotChannel.cpp`: the Playerbots channel; `src/BotQuestTally.h`, `src/BotQuestTally.cpp`: quest rounds, `qsync`, `qhard`, and `qnpc` rounds.
- `src/BotTrades.cpp`: stuck trades.
- `src/BotWarriorStance.cpp`: the stance of warrior bots; `src/BotShadowmeld.cpp`: Shadowmeld as an escape.
- `src/BotJobs.h`, `src/BotJobs.cpp`: jobs; `src/BotRoles.h`, `src/BotRoles.cpp`, `src/BotRoleTable.h`: roles, off-tanks, and off-healers (`role all` marks them, and the fork's formations place them); `src/BotEditor.cpp`: `.tofuedit`; `src/BotSpellbook.cpp`: `.tofuspell` and `selfcast`. Tests outside the server: `tests/`.
- `src/BotResets.cpp`: daily, weekly, and monthly quest resets for online bots.
- `src/BotBattlefield.cpp`: own bots accept the Wintergrasp war invite, and join the battle with their master when he joins from outside the zone.
- `src/BotFishing.cpp`: `fish`, `fish train`, and `stop fishing`; `src/BotTools.h`, `src/BotTools.cpp`: what every profession job shares, tools, `buy tools`, and `stop profession`. `src/BotRideShop.cpp`: `train riding` and `buy mount`. `src/BotSkills.cpp`: `skills`.
- `src/BotProfessions.cpp`: `train <profession>`; `src/BotHarvest.cpp`: `harvest`; `src/BotPassive.cpp`: the Pacifist and Passive stances; `src/BotStances.cpp`: the Follow reach check, Guard, and Stay (`src/BotStances.h`: what they allow an errand); `src/BotMarkTag.cpp`: `mark` and `tag`.
- `src/BotToggles.h`, `src/BotToggles.cpp`: per-character bot toggles (dailies, gathering, and the weapons a fishing bot put away), stored in `tofubots_bot_toggles`; rows of deleted characters go with the character and orphans are purged at startup.
- `data/sql/db-characters/tofubots_adjustments_01_bot_toggles.sql`: the toggle table; `revert/`: its revert.
- `conf/mod_tofubots_adjustments.conf.dist`: every setting, one section per feature.
