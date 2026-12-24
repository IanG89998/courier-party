# Changelog

## Courier Party, next (protocol 120)
- Fixed: a crash of either game when the other player opened or closed a door that somebody guards, seen in Gomorrah. The
  mod set the door the same way, and the game then told the guard that nobody had used it.
- Fixed: a crash of the host's game, seconds or minutes after the players were far apart in the wasteland. A fault in the
  game itself: when a list of more than 1,024 entries got shorter, it wrote over memory that belonged to something else.
  The list is that of trees waiting for their distant pictures. The guard is in both games and covers all such lists.
- Fixed: a rare crash of the friend's game as dead people come into view. The mod gave a body what the host's holds while
  the game was still putting on its weapon. Now the mod waits with an NPC's or body's things until its model is loaded.
- Fixed: a rare crash of either game while the physics caught up with changes that had to wait, seen once on the host's
  while both players travelled. One thread of the game waited for another that waited for it, until its stack was full.
- Fixed: people in a building only the friend is in could fall through its floor in the host's game, seen in the Tops.
  They were there before the floor was loaded. Now they stay at their height until it is there.
- Fixed: a living NPC near the friend could fall through the ground in the host's game while the host was indoors or in
  another area. The game took them for close to the host, because places far apart can share the same coordinates.
- Fixed: after a save loads, the friend's game could delete something of its own instead of a dropped item. It went on
  using item IDs from before the load, and the game gives those out again. This probably also caused a rare crash later on.
- Fixed: the gates between the parts of the Strip no longer stop working for the friend. When the host used one, it
  moved away in the friend's game. Gates that moved already, also in a save, are put back.
- Fixed: a crash of the friend's game seconds after the host loaded a save in the place where they already stood, mostly
  from the second load there on.
- Fixed: extra enemies that stood frozen in the friend's game. The host's enemies just outside the friend's loaded area
  were copied four times a second, and each copy was still there when the friend walked up.
- Fixed: the extra scorpions the mod left in a save outside Hidden Valley are switched off by themselves once that place
  loads. Some 300 of them in one heap could crash the game there, also without co-op. Nothing else is touched.
- Fixed: in the friend's game a copy of one of the host's people no longer leaves through a door by itself while the
  host's stays. It was lost, and made anew several times a second.
- Fixed: enemies only the friend saw. Where the host's game had nobody, because its random list gave nothing there or the
  body was gone, the friend's own stood there frozen. Now it goes, and the check for differences reports such cases.
- Fixed: companions no longer vanish for the friend when the host travels ahead with them and the friend follows. The
  friend's game had switched them off where they last stood, and left them off.
- New: scenes that move the player for good take everyone. These are the starts and ways out of the DLCs (Lonesome Road
  can be entered alone), Dead Money's fountain and casino, both of Zion's endings, Lonesome Road's missile launch and end,
  and the start of the final battle. Whoever is far off is asked first and then brought there. If
  someone says no, is fighting, down or loading, it doesn't start and says why; you can also call it off.
- New: each player has their own disguise. Faction armour now decides only how NPCs treat the player who wears it, and
  wearing it changes neither the other player's standing nor what is saved. Officers and dogs see through it from
  close by, whoever wears it.
- Fixed: a friend caught picking a pocket gets what the host would. The host's people warn them the first time and
  attack the second time that day, and the party's karma and reputation change once. Only the friend's own game knew.
- Fixed: a friend can plant a live grenade or mine in a pocket. It went off in the friend's own game only, where it
  hurt nobody. Now the host's game plants it, and gives it back when that isn't possible.
- Fixed: an officer or dog who sees through a friend's faction armour and attacks alarms the others who see them.
- Fixed: a bodyguard a friend hires in Freeside guards that friend, until the friend sends them off or leaves Freeside.
  They took the caps and stood still while the host was elsewhere.
- Fixed: hiring Orris in Freeside works for a friend. He leads the host, so he took a friend's caps and waited. Now the
  host is asked and brought there, and he walks with everyone. If the host says no, the friend gets the caps back and
  can hire him again.
- Fixed: a fight against a friend draws in the same people as one against the host. Those who only step back and watch
  when somebody attacks the host used to attack the friend.
- Fixed: a hidden kill costs no reputation when only another player is near. The host's game counted the other players'
  characters as witnesses, so killing an NCR soldier unseen still made the NCR dislike you. A friend's kill now counts
  as seen when somebody noticed the friend, not the host, and those who saw it turn on the friend.
- Fixed: somebody who is talking with another NPC fights back when a friend hits them. They lost health and went on
  talking.
- Co-op balanced: shops keep the game's own stock of guns, armour, weapon mods and other goods. The Gun Runners'
  Vendortron had little more than its special guns. Ammo, food and medicine stay scarce in shops, and boxes hold as
  little as before. A shop shows it when it next gets new stock.
- Fixed: the Powder Gangers of the prison and the Omertas' bosses turn on a friend as a group, as they do on the host.
- A friend who fights the Van Graffs, the Legion at the Fort, the Tops' Chairmen, the troopers in Boulder City, the
  Powder Gangers in Goodsprings or the mercenaries in Jacobstown turns that group on everyone, and moves its quest, as
  the host does.
- Fixed: the host's game could crash on going into a building a friend had been in, and the people around a friend in a
  building could stop. The host going through a few other buildings was enough: the game then threw out the friend's.
- Fixed: a friend's Vault 13 canteen, auto-inject stimpaks and tourniquet work. Only the host's did.
- Fixed: a friend's stealth suit from Old World Blues speaks and gives its stimpaks and Med-X in a fight. Only the
  host's did. The suit and auto-inject stimpaks use up nothing while their wearer is down.
- Fixed: a stimpak or Med-X that the host's suit or auto-inject used was taken from the friend's things as well.
- Fixed: the healing that the story gives after a DLC's start or end, or in a friend's own talk, reaches the friend.
- Fixed: a friend's game could crash, very rarely, on looking at the items around them, because the game still listed
  one it had already removed.
- Fixed: the host's game could crash, very rarely, when a script asked who had stepped into a place, and that person was
  no longer in the game.
- Fixed: a game could crash, very rarely, when an NPC was given a weapon while another part of the game changed it too.
- Fixed: a game could crash when an NPC who sits or lies down was given another animation, because it went on playing
  the one that had just been thrown away.
- Fixed: a rare crash while many things came or went at once, because two parts of the game used the physics' list of
  bodies at the same time.
- Fixed: a game could close, very rarely, on coming near a sentry turret, because its body was put in the physics over
  and over.
- Fixed: a game could crash, rarely, just after a player had travelled, while it cleaned up the NPCs left behind.
- Fixed: bringing a player to you with the teleporter while they talk to someone closes their conversation first. The game
  could crash.
- New: a health bar over each friend, under the name. It is in your HUD's colour and turns red below a quarter; while
  a friend is down, the DOWNED marker shows instead. Friend Health Bars in the mod's settings, under Display, turns it off.
- Fixed: a way out of a DLC that takes everyone could do nothing for someone caught in a jump on its doorstep.
- Fixed: the host's game could crash, in many different places, when the players had been near each other and one of
  them travelled away. An area near a friend was thrown out and loaded again within a moment, and the late clean-up of
  its old objects made the game lose track of the new ones.
- Fixed: a game could crash at its start, very rarely, because the mod changed a function of the game while another
  thread was in its first instructions. The other threads now wait while that is done.
- Fixed: Janet at the Crimson Caravan, Vulpes in Nipton and some fiends in North Vegas wait until every player is far
  enough away before they leave or meet their end. With the host elsewhere it happened at once, in front of the friend.
- Fixed: a talk that follows a friend's answer to a message box opens for them, as with the ranger's radio in Hidden
  Valley. Nobody spoke to them before.
- Fixed: what a friend picks in a message box now happens in the host's game too, in nearly all of the scripts that ask
  something: the ranger's radio in Hidden Valley, the Nellis solar array, captives to free, wounded troopers to treat.
  Only the friend's own game did it. The friend's skills and items count and are used up; the world changes once.
- Fixed: a friend can carry a quest conversation on. The answer a friend picked did its work in the host's game, but
  the friend's game never heard of the script variables it changed, so the same answers came round again. The host's
  game now sends them, the friend's next answers wait for them (a moment, at most 2 seconds), and a line meant to be
  said once isn't said again.
- New: quest items and notes count for everyone in conversations, whoever carries them. A line that needs one is
  offered to either player, and one that takes it takes it from whoever has it, once.
- Topics a quest makes known on the host are known to friends too.
- Fixed: the boat from Cottonwood Cove to the Fort and back takes whoever asked for it, with the companions that follow
  them, and the other player stays where they are. It used to take the host whoever asked, or both.
- Fixed: the host's game could hang when a script passed some hours (as on that boat) while the world waited for
  another player to load.
- Fixed: a friend can do the surgery on Caesar, by hand or with the machine. The quest went on, but in the host's game
  Caesar stayed unconscious, or alive.
- Fixed: in the final battle for Mr. House or Yes Man, a friend who reaches the Securitrons' vault first starts what
  happens there, as the host does.
- Fixed: a friend can cash in casino chips (and anything else a line counts out of your pockets). The host's game
  counted the chips of the friend's stand-in, which has none, so nothing was paid. It now counts the friend's own,
  and an answer picked again before the first one was settled isn't paid twice.
- Fixed: with New Vegas Heap Replacer installed, the check that keeps a loading save from using a character already
  deleted could miss it, because that mod leaves deleted things in memory as they were. It now knows them there too.
- New: "mark this". Either player presses F8 when something looks wrong, and both PCs keep the last 3 minutes (and
  the next 20 seconds) of the log under the same number, in the NVCoop-marks folder of the game. It works in menus,
  conversations, loading screens and while you're down. The one who pressed can add a note in the chat box; it's
  never needed. Nothing leaves the two PCs, and names, chat and addresses are left out. The key and the switch are
  in the mod's settings, under Mark This.
- A mark also keeps what each game thought: where everyone near you was, health, gear, who hurt whom, doors, items,
  quests and memory. The same is kept by itself when the games go out of step, and after a crash or a freeze. It is
  written to the disk as you play, about 3 minutes of it, and takes next to no memory from the game.
- New, and off until you say yes: a mark can keep the picture of your game too. The first main menu asks once. While you
  play co-op a small program beside the mod keeps the last minutes of the game's window as video, without sound, and a
  mark keeps the 3 minutes before it. A red REC shows while it runs. Chat and names on the screen are in the video; it
  stays on your PC. It stops when the drive has less than 10 GB free or the PC can't keep up, and says so; marks keep
  5 GB of video at most. The switch is in the mod's settings, under Mark This.
- The logs say more: how long the host's game stopped running the friend's area and why, what the host's game says
  about an NPC held still, and which NPC is out of step, by name, in both logs.
- The regular check for games out of step now covers quests (stage and objectives), a companion's clothes and weapons,
  characters on another floor, and a weather a script holds in one game only while you stand together. Script
  variables and screen effects are compared for the log only. Values each player's game keeps
  for itself aren't reported: the list of them comes from lonelybean13's TTW co-op plugin (MIT, cranebeaker).
- Fixed: a guard who stops you at a door (the Silver Rush in Freeside) now talks to the friend who used it, and the
  answer lets that friend in. Before, no conversation opened for a friend.
- Fixed: what an answer checks about you (a perk, a tagged skill, your S.P.E.C.I.A.L.) and does to you (items, health,
  a door you're let through) is now about the friend talking, not the host.
- Fixed: now and then a line of a conversation wasn't shown to the other player (from joschi127's fork).
- Fixed: a place a friend walked into first could lose its scene for good: the host's game noted it as done but had
  never played it (the Legate, the fountain in the Sierra Madre, Benny at the Fort, Trudy and Joe Cobb in Goodsprings
  and about 90 more). Those places now wait for the host's player. What a friend finds elsewhere still counts.
- New: about 100 places work for a friend who gets there first, without the host: the battle for Hoover Dam, Benny at the
  Fort and his ambush in the Tops, the messengers on the Strip, the monorail, Nipton, Jacobstown, Red Rock Canyon, Zion,
  Lonesome Road and more. The host's game plays such a place itself, once, by its own story, so the people who should
  come do come, for both. Some places still need the host to walk in, as the Legate's camp and General Oliver.
- Fixed: a game could freeze for good with people or animals swimming nearby, or near a friend, as at Hoover Dam. The
  game keeps swimmers' places in a table that its threads could write past, over a lock its spoken lines need.
- Fixed: the host's game often froze for good when the host travelled to a friend who was far away. Somebody who changed
  cell just as their model finished loading left the old cell locked, in the game's own code and in JIP LN NVSE's.
- Fixed: somebody who walks up to "the player" by script, in a place only a friend is in, now talks to that friend.
  Before, the talk went to the host, far away, and nothing happened (Dr. Kemp in Jacobstown just walked off).
- Fixed: people a friend talks to alone could act on the host, wherever the host was. Colonel Moore's last words saved the
  host's game and asked the host whether to start the final battle; others could take the host's controls, darken their
  screen or move them. That now happens to the friend who is there. The final battle's question isn't asked in a
  friend's game.
- Fixed: a companion or other NPC that died only in a friend's game could fail a quest for both players, as ED-E did
  with "ED-E My Love". The host's game now decides who is hurt and who dies: explosions, other NPCs and scripts that
  only a friend's game has don't hurt them there, and what an NPC's script does at its death waits for the host's word.
- A script on an NPC the host runs moves quests from the host's game only, except when a friend uses that NPC.
- Fixed: a friend who came to the host by a door or fast travel could be missing from the host's screen for about 10
  seconds. The host's game took their character for an NPC the game had moved, and put it back where it had been.
- Fixed: a game could freeze for good when crossing into land it was still loading. The game's own wait for that land
  could go on waiting after it had loaded.
- Fixed: a player's game could crash (`+65C571`) on leaving a talking object, as Dead Money's holograms, in the middle
  of its line.
- Fixed: a player's game could crash (`+661A74`), mostly after a loading screen, when it had loaded the same texture
  file twice and let go of one of the two.
- Fixed: a game could freeze for good on a loading screen, as it let go of textures it no longer needed.
- Fixed: a player's game could crash while moving through the wasteland, as distant land or buildings changed to a
  nearer version just as the old one finished loading (FalloutNV.exe+4AD6B).
- Fixed: a player's game could crash just after an NPC appeared near them, when two parts of it finished loading at
  the same moment.
- Fixed: a friend's game could crash a few seconds after they travelled away from an NPC that the two games had
  rolled differently (FalloutNV.exe+F154A and +4AD3B7). The friend's own one, which a copy of the host's stands in for,
  was switched on again just as its place was unloaded. It now stays off until its place has been loaded, with no copy
  there, for 10 seconds.
- Fixed: a player's game could crash as NPCs looked for a way to walk while things behind were being unloaded
  (FalloutNV.exe+8BF76C, +8BF835). The two now wait for each other.
- Fixed: a player's game could crash as it loaded the land around them, now and then, shortly after a fast travel or
  while walking (FalloutNV.exe+1E11DC). The game prepares the scripts of campfires, cactuses and the like in the
  background with the same script runner the rest of the game is using at that moment. They now get one of their own;
  no script is skipped.
- Fixed: dropped items no longer vanish, jump or drift apart between the two games. An item a friend drops stays
  where it lands. A friend's game now moves only what its player carries, throws, drops or pushes; everything else
  lies where the host's game has it. If both players grab the same item, the host's player keeps it.
- Fixed: items a friend dropped or moved could end up inside the floor, mostly in the host's game.
- New: dead bodies lie the same way in both games, and when one player drags a body the other sees it move. If both
  drag the same body, the host's player keeps it. (From Sufficingpit29's pull request #10 for New Vegas Co-op.)
- Fixed: the Boomers' artillery at Nellis stops for both players once either has settled it with them. Each game took
  the other player for a stranger and went on shelling them, and a player who stood in the area when it was settled was
  shelled for good.
- Fixed: Hidden Valley's dust storm ends for a friend too. It is a weather for the night, and it stayed on in the
  friend's game: the screen got darker and darker after sunrise, as far as Black Mountain, until a fast travel.
- Fixed: a friend sees the screen effects of their own drugs, poison, stealth suit and gas, and of the caves they walk
  into; the host's no longer show on a friend's screen. The Friend of the Night perk works for a friend.
- Fixed: the other player's character no longer ends up on the floor below by stairs. It walked straight at its
  player, so where stairs double back (the Novac motel) it could turn round and go down again. It now walks the way
  its player came, and is put back if it is on another floor all the same. Each fix works in the game of the player
  who has it.
- New: what a friend finds or walks into alone counts for the host's quests: snow globes, dog tags, patrol tapes and
  the places a quest waits for the player to reach. Each thing counts once, whoever found it. The host's game still
  decides. A friend who walks alone into a place the story waits for moves the story on for both players.
- Fixed: when a player goes through a door to somewhere your game doesn't run, their character no longer stays behind
  in the room they left. It is gone until they are back. Works in the game of the player who has it.
- Fixed: a dead body's weapon shows in a friend's game too. It was among the body's things, but wasn't drawn on it.
- Fixed: a friend's game no longer sets an object "destroyed" over and over when its own script decides otherwise, as
  the REPCON headquarters security doors do by each player's Perception.
- Fixed: a door the host's game opens or shuts now does so for a friend whose own game calls the door destroyed, as
  REPCON headquarters' security doors do for a player with low Perception. They stayed shut for the friend.
- Fixed: a friend's game no longer sets the same door again four times a second for as long as they stand near it.
  Doors to another area share only their lock now, and an unlocked door's old lock level no longer counts as a
  difference. (The first part is by LoAlCo.)
- Fixed: signs and other objects a script animates all the time no longer start over again and again in a friend's
  game, and no longer send a message each time. (By joschi127.)
- Fixed: what a friend gives a companion, takes from one or pickpockets now reaches the host's game, so nothing is
  lost or doubled and the companion wears and uses it. A friend's companion box has a "Trade" choice.
- Fixed: a friend no longer gets "Someone else took that first" for a weapon or armour that is there but whose condition
  reads differently in the host's game. The host now takes the nearest one of the same item. (By LoAlCo.)
- Lamps and other lights that can't be picked up are no longer handled as items lying in the world.
- Three places where the game itself could crash are guarded: an animation without a clip while an area loads, a
  removed NPC that others were still walking around, and an NPC without a package. (By Sufficingpit29.)
- When the players are far apart, the host's game keeps the NPCs around a friend going closer to its memory limit. It
  looks at what the game can still allocate, unloads what the game keeps unused before it refuses anything, and runs
  a larger area (5x5 cells) when there is plenty of memory.
- New: when a friend uses a door or the teleporter, the host's game starts on the place behind it at once, so the NPCs
  there are awake sooner.
- Fixed: the first time a player used a door to a place their game hadn't loaded yet, it could count as fast travel,
  which takes the whole group along.
- Fixed: the NCR, the Strip's military police and the Securitrons never attacked a friend, even at war with both players,
  because they took the friend's character for one of the NCR's own. They now treat both players alike.
- Fixed: NPCs that a quest or place switches on together (the NCR troopers at HELIOS One, the powder gangers around the
  prison) could stand twice in a friend's game: the host's, and the friend's own, which could fight without the host
  seeing it. The friend's own is now really switched off. (By LoAlCo.)
- Fixed: the game could crash (`+481535`) as an NPC that leads others was switched on again after those others had been
  unloaded: it still had them in its list of followers.
- Fixed: when a co-op session ends in the middle of a scripted scene, a friend gets back the controls the scene took
  and loses the screen effects it put on.
- Fixed: a friend's save that goes with the host's is no longer loaded by itself when it's older than the host's. The
  friend is told and can pick a save from the load menu. No save is changed or deleted.
- Fixed: the player who pays a doctor is the one who gets the cure, once: health, limbs, radiation and addictions, at
  every doctor. Before, a friend paid and the host was healed.
- Fixed: each player can buy each implant, up to their own Endurance. Before, one player's implant was sold out for both
  and counted against both. Implants already bought stay with the player who has them, and the other can now buy them.
- Changed: where a guard takes your weapons (the Silver Rush, the Tops, the Ultra-Luxe, Gomorrah), each player is
  searched on their own. Only the weapons of the one who goes in are taken, and they get them back when they leave;
  the other keeps theirs. Caesar's Fort still disarms everyone together.
- Fixed: what someone last said to the other player no longer counts as said to you when you talk to them next.
- Fixed: a friend can leave the Ultra-Luxe. Before, the door took the host outside and the friend stayed in.
- Fixed: someone who was talking to a friend and also turned to the host no longer starts again with that friend.
- Fixed: Gomorrah's guard still asks a friend for their weapons if he reached them before the host's game was ready.
- Fixed: McCarran's interrogation room, Hidden Valley and the duel with Benny in the Fort's arena take the gear of the
  player who is there, not of both players wherever they are, and it's that player who gets it back. Benny fights whoever
  offered him the duel; it used to be the host, fetched from anywhere.
- Fixed: a friend sent out of Hidden Valley with the collar gets their controls back when the intercom speaks. A line of
  a friend's that holds the player's controls no longer holds the host's.
- Fixed: NPCs with guns and flamers can hit a friend who is in another area than the host. Their shots looked for what
  they hit where the host was, so a friend alone in an interior could stand in front of them unharmed.
- Fixed: a freeze, and memory damage that could show later as another crash, after the host went indoors and came back
  outdoors somewhere else while a friend was far away. The mod went on using places around the friend that the game had
  already unloaded.
- Fixed: a player's game could crash (`+25FDA`) when something finished loading while the player was between two places.
- Fixed: a player's game could crash (`+44E3AA`) when an NPC's helmet finished loading after the NPC's body was already
  being unloaded, or was gone altogether.
- Fixed: a friend away from the host could stand among people and creatures that didn't move, or miss some the host
  saw. The host's game now also runs the strip of land next to its own area, someone who walked over from a place the
  friend's game hasn't loaded is shown, and someone who is gone for the host is gone for the friend too.
- New: when the host's game isn't running the area you're in (Freeside or the Strip while the host is elsewhere), a
  line on screen says so, and another when it runs again.
- Fixed: a creature the game kept moving to the host was put back over and over; after five times it stays.
- New: the host's game runs Freeside, the Strip, north Freeside, the Old Mormon Fort, Caesar's tent, Gomorrah's courtyard,
  Boulder City and the outdoor worlds of all four story DLCs for a friend who is there without the host, people, fights and
  loot included. SecondOutdoorArea in NVCoop.ini: 3 these (the default), 2 without Caesar's tent, Dead Money, Zion and
  Lonesome Road, 1 only Freeside and the Strip, 0 off.
- A guard against a rare crash of a friend's game, seen once at the end of Zion's story, in the game's list of things near
  water. The cause isn't proven; the guard rules out the likeliest one.
- New: that also goes for Camp McCarran, Westside, North Vegas, the Crimson Caravan and the Sharecropper Farms'
  greenhouses, which are outdoor worlds of their own in the game and were missing from the list.
- Fixed: with a friend alone in another outdoor world (Freeside, Zion and the rest), what an area does a few seconds
  after the friend steps in now happens too, such as the rockslide at Three Marys; and scripts there no longer fade the
  host's screen, move the host, save, or open a menu for them.
- Fixed: in Hoover Dam's power plants, in the battle, some of the soldiers a friend met there alone stood there twice for
  the friend, one of the two frozen or there for a second every ten seconds.
- Fixed: a crash when the host walked into an area with water that the host's game had run for a friend.
- When the game puts up an error box of its own or of Windows, its text is now in the log. Such a box can sit unseen
  behind the game, which then waits for ever at the next loading screen.
- Fixed: the host's game could crash outdoors the moment a friend left or moved on, or the host loaded a save.
  Letting go of the area round the friend could make the game throw away a piece of land the host was still standing
  among. The host's own surroundings are never the ones thrown away now.
- Fixed: rare crashes of the host's game just after loading a save, or while loading one. It read land from the game's
  files each time it looked whether a place was loaded, and could do so while the game itself was loading land ahead of
  the host. Now it only looks, and the land round a friend and the land ahead of the host load in turns.
- New: textures are kept in video memory only, which leaves about 300 MB more for far areas (measured on one PC). Only
  in the mod's borderless window (the default), and only while the graphics card has room. `VideoTextures=0` or `1` in
  NVCoop.ini turns it off or on whatever the screen.
- Fixed: the picture never came back once Windows had taken the graphics device away (after a
  driver restart, for example). That is a fault of the game itself. It now comes back in 2 to 4 seconds. Not tried yet
  after switching out of a real full screen, which failed the same way.
- Fixed: a game could crash as it started, when another of its threads used a piece of the game at the very moment the
  mod changed it. Seen once, in a test build.
- Making room near the memory limit no longer stops the host's game for up to half a second: unused models are
  unloaded a few at a time.
- Fixed: crashes (`+7A126`, `+568646`, `+5866B0`, `+586540`, `+5869E4`) when an NPC's fight belonged to a group of
  fighters that the game had already deleted.
- Fixed: a crash some time after a player's game had switched off an NPC to show the host's version of it, if that NPC
  led others: the game went on looking for them after they were gone.
- Fixed: rare crashes (`+7A126`, `+568646`) when an NPC's fight belonged to a group of fighters that the game had already
  deleted.
- Fixed: a loading screen that never ended, because the game was copying an object's physics while it changed them.
- Fixed: with Areas Around Far Friends on, an NPC near a far friend could die of a fall it never made, when the host
  travelled.
- Fixed: with Areas Around Far Friends on, everyone near a far friend was moved to the host for a moment each time the
  host travelled or went through a door, and bodies there were torn apart and fell through the ground. They now stay
  where they are.
- Fixed: the host's game crashing (`+833887`, or elsewhere) when the host had been near a friend and then travelled far
  away, with Areas Around Far Friends on. Everything in the places both had loaded was added to the scene twice, and
  removed once.
- Fixed: a rare freeze while objects near a player moved or were unloaded, when the game and its physics engine each
  waited for the other.
- Fixed: people high up near a friend who is far from the host could fall to their death, such as the engineers on the
  gun platform at Hoover Dam, because the floor they stand on wasn't loaded yet. They now stay up until it is.
- Fixed: when a friend far from the host went back and forth, the people there could lose the map they walk by.
- The host's log now says when memory is too short to run another outdoor world (such as Freeside) for a friend there.
- Fixed: a friend's game crashing (`+4DDCA`) just after a creature that had died only there was brought back. An NPC whose
  walk has gone missing now stops and starts a new one.
- Fixed: people near a friend on the Strip, in Freeside or indoors could be lifted high into the air in the host's game while
  the host was out in the wasteland, and fall when the host went indoors. The friend saw "out of step with the host".
- Fixed: after a fast travel to a place near the other player, whoever travelled stood still for up to a minute,
  "waiting" for someone who was already there.
- Fixed: the game could crash on a loading screen, when it copied a model whose physics body it was just putting in
  the world (FalloutNV.exe+88F2F9).
- Fixed: Vulpes, with the offer for whoever dealt with Benny, went into the Tops instead of waiting on the Strip when
  the friend left it before the host. Scripts that wait for the player no longer run where only a friend is.
- If a save hangs while it loads, the log now says after 12 seconds where the game stands, and a crash report is written
  after 30. The mod's crash report also works during the first load now; Steam's own took its place before.
- Fixed: a friend saw somebody's neck stretched far across the ground after the host's game had shot the head off.
- Fixed: a player who falls through the floor is put back at the entrance by the game, and the other one stays where they
  are. It was taken for a trip, and moved them too.
- When your own character isn't drawn, and at each mark, the log says what state it is in (the host saw no body or gun of
  their own once; the cause isn't known yet).
- Fixed: people on guard who put their weapon away in the host's game took it out again and again in a friend's.

## Courier Party 1.0 (based on New Vegas Co-op 0.1.13 by Zyrcxies)
- A modified version, not the official New Vegas Co-op, under its own name: see README.md for what changed and the
  credits. Both players need this version (protocol 90); it won't join or host a game on the original.

## 0.1.13
- 0.1.12 players can still join 0.1.13 games, but everyone should update: each fix works only on the games that
  have it.
- Fixed: Co-op balanced now makes Stimpaks and Super Stimpaks weaker in normal play too, not only in Hardcore:
  a Stimpak heals 20 (24 with Fast Metabolism), a Super Stimpak 40 (48). In Hardcore a Stimpak heals 4 a second for
  5 s, so the Medicine skill now adds to it from Medicine 25 instead of only from 50. Medicine still makes them
  stronger, as in the game (Rad-Away is unchanged).
- Fixed: ping icons. The 0.1.12 download left out the pictures for the ping marks; they're in the download again.
- New: if Real Time Menus is set to pause conversations or terminals (as it is when freshly installed), the main
  menu offers to turn that off, since co-op needs the world running there. "Fix it for me" changes the setting;
  "Not now" leaves it.
- Fixed: joining could say a mod file "differs" after you copied your friend's identical file. The mod check
  trusted an old reading of the file when its size and date were unchanged; now it reads it again. When files do
  differ, the message says how (each file's size, or "same size, other contents"), and a different load order
  says the game sorts plugins by their files' dates, not by plugins.txt.
- Fixed: the game's own archives (its .bsa files, the add-ons' too) no longer count as "different version" when a
  tool such as Vanilla BSAs Patcher or FNV BSA Decompressor has rewritten them. They hold only art and sound, so
  they're compared by name now. The game's .esm files still have to match.
- Fixed: NPCs no longer take things out of a box or body a player has open. The game keeps running in menus, so
  in Primm's Bison Steve hotel a convict could swap his gun for Lucky while you looked at the safe.
- Fixed: the host's game could crash just after a game over loaded the last save (or after loading another save made
  in co-op, while playing co-op) when enemies in that save were fighting another player's character. Those fights are now stopped as the
  save loads; the enemies pick a new target right away.
- Fixed: a friend's game could crash as it loaded the host's save after a game over, when NPCs were moving
  around it at that moment. The friend's load now starts a frame later, once the game has finished moving them.
- Fixed: the host's game could crash as it loaded the last save after a game over, the same way. While the host's
  character is dying, co-op now leaves the other players' characters still until the save has loaded.

## 0.1.12
- Everyone needs 0.1.12 to play together.
- New: go your own way. A door (or the Co-op Teleporter) now takes only the player who uses it, so friends can be
  in different buildings, or one inside and one outside. The host's game keeps running where each friend is: the
  NPCs there walk, talk, notice you and fight, and doors, containers and items there work for everyone. Fast travel
  and loading a save still bring the whole group. With the host's switch for areas around far friends off (Co-op
  Settings in the Mod Configuration Menu), doors take the whole group along, as before.
- New: pings (by LoAlCo). Press G to mark a spot, an item or a character for your friends; the mark shows with its
  distance for 15 seconds. Key, sound and icons under Pings in the Mod Configuration Menu.
- New: chat history and party events (by LoAlCo). The chat panel keeps the last 200 lines (Page Up / Page Down
  while chat is open), and shows when someone joins, leaves, goes down or is revived.
- Looting reworked: a body holds the host's loot from the moment it dies, and boxes near the host (or in a building
  the host's game runs for you) hold the same items in every game before anyone opens them. No more items changing
  as you look, and nothing changes under an open loot screen any more, which is what we found behind the Take All
  crashes. Quick-loot mods work too (tested with JAM's loot menu): what they take counts as your take.
- More NPCs shared: up to 64 (was 40), split fairly between the places players are in, so a big fight in one spot
  no longer leaves a friend somewhere else with frozen NPCs.
- Boulder City: Lt. Monroe (and any NPC that walks up to start a conversation) now talks to the closest player
  only, instead of pulling both players into his conversation.
- A friend's game no longer crashes in big fights with many creatures (like a swarm of geckos near Goodsprings).
- Enemies a friend kills now die in the host's game too, even ones the host's game would keep alive: Dead Money's
  ghost people no longer get back up there and keep attacking, unseen.
- Doctors: paying Doc Mitchell (or any doctor) to patch you up now heals you, not the host.
- Drinking from a sink, toilet or fountain no longer makes every player drink.
- Hardcore: joining a game that's further along no longer kills you from days of hunger, thirst and sleep at once.
- An NPC that walks away from a friend now walks out of their sight instead of freezing at the edge of it.
- If the game crashes, the crash report now comes with a copy of the log.

## 0.1.11
- Everyone needs 0.1.11 to play together.
- New: heal an ally. Hold E for two seconds on a hurt, standing friend to give them one of your Stimpaks (or a Super
  Stimpak if that's all you have). Your own Medicine skill and perks decide how much it heals.
- New: party perks. Scrounger, Fortune Finder, Them's Good Eatin' and Certified Tech now count for the whole party:
  one player takes the perk and everyone gets the extra loot. In everyone else's level-up menu that perk shows in
  red, with a note that someone in your party already has it and it doesn't stack.
- New: VATS feels real-time. No aiming zoom, a quicker turn to the target, shots right after you accept, the
  playback stays in your own view, and the kill camera no longer plays outside VATS.
- New: areas around far friends. The host's game now loads the area around a friend who wanders far away, so both
  players see the same NPCs and creatures (one player used to meet ghouls at REPCONN the other couldn't see). On by
  default; a switch under Co-op Settings in the Mod Configuration Menu. NPCs the host's game hasn't loaded yet hold
  still and can't be talked to until it has.
- New: shared world objects. Terminals, switches and other activators a friend uses now work for everyone, Dead
  Money's speakers can be destroyed by any player, and what the host's scripts do to objects shows in every game.
- Casinos' weapon checks, the Fort and Dead Money now work for every player: the gear taken at the door comes back
  to its owner, and only its owner. Walking in and out of the Tops no longer loses anyone's weapons. Honest Hearts'
  reward footlocker gives each player their own reward.
- Quest objectives a friend completes through doors, containers and picked-up items now count for the whole group.
- Other players' characters no longer show an "E) Talk" prompt and no longer speak NPC lines (greetings, idle
  chatter, combat shouts).
- Sneaking: a friend looking at you no longer makes you [DETECTED]; only real NPCs count, like companions.
- Dying from a fall no longer leaves the camera circling forever with no way to open the menu.
- A friend's game no longer crashes in VATS on certain levelled creatures: friends now get the same roll as the
  host, so gecko nests and the like spawn the same creature for everyone.
- Reloading now shows on your friends' screens.
- Looting: grabbing Take All the moment a body's screen opens no longer keeps items out of the host's game, and
  friends' copies of NPCs no longer carry hundreds of free rounds of ammo in their bodies.
- Dead Money: Christine's Auto-Doc no longer locks up the other player's game, and a friend's game no longer
  crashes when the host kills a ghost person (their copy wouldn't stay dead).
- A friend's character's face keeps its skin tone (the head could be a different colour than the hands after
  joining mid-game, loads or doors).
- A crash reading another mod's check of a quest that isn't running is fixed (by LoAlCo; seen with Just Assorted
  Mods' loot menu).
- The nearby conversations log can be moved, resized and right aligned, with a preview while you set it up (by
  LoAlCo), and now sits just above the HP bar by default so it doesn't cover quest messages.
- The Mod Configuration Menu + MCM Extender are now listed as required (the mod tells you at startup if they're
  missing).
- Under the hood: a LogLevel setting in NVCoop.ini, and a big internal cleanup and code review.

## 0.1.10
- Everyone needs 0.1.10 to play together.
- New: a log of nearby conversations on the left of the screen (by LoAlCo). When a friend near you talks to someone,
  you see what they picked and what they were told, in your HUD's colour. Its own page in the Mod Configuration Menu
  (New Vegas Co-op > Conversations): on or off, distance, how many lines, how long they stay, text size, spacing, an
  outline, shadow or dark bar to read it over bright places, dividers and colour.
- The new game's co-op questions and Quick start (with its "finish your character" menu) are only for a new, level 1
  character. A played character ending up in Doc Mitchell's house, as Tale of Two Wastelands' train from the Capital
  Wasteland seems to do, was asked again and could redo their S.P.E.C.I.A.L. and skills.

## 0.1.9
- Everyone needs 0.1.9 to play together.
- Weapons and armour lying on the ground keep their condition and weapon mods for everyone: a worn, modded gun dropped
  by one player came out brand new and without its mods in the others' games (a free repair; duplicated ones were all
  at full condition).
- Two players grabbing the same item at once: the slower one gives back that very item, not another of the same kind
  from their inventory (say, their own gun in place of the worn, modded one they just grabbed).
- Closing the game's window during co-op (instead of using Exit Game) no longer crashes the game as it closes, and a
  crash while the game is closing no longer leaves it hanging for a minute.
- Mr. House now dies in friends' games too when he's killed in the host's (their copy of him stayed alive).
- Looting a body as a friend: it keeps the clothes and armour it wore, at the host's condition. A friend's game
  dressed most NPCs in its own random outfits, so a body's gear changed as it was looted, and a body could take out
  its own gun as it died.
- Fixed NPCs missing from a friend's game while the host could see them: on the Strip, two Securitrons, a traveller
  and four NCR soldiers vanished for a friend who walked past one of the Strip's street scenes (the game's own
  script for the scene ran in the friend's game alone, with the friend's own save's values).
- Fixed from a check of the whole mod against the decompiled game:
  - Joining again without restarting the game: boxes and bodies showed your own loot instead of the host's until
    you took something.
  - After the host loaded an earlier save, friends' games kept switching on or off what the host's had before the
    load (NPCs and objects the host didn't have).
  - Someone who joined a game and then hosted one could show their new friends the old host's face.
  - When a friend skipped a line in a conversation, the NPC kept talking in your game once many NPCs had spoken in a
    session.
  - The game over's kill no longer asks the game to cut off a body part.
  - Crash reports: a crash could bounce between ours and Steam's crash reporter, and a small runtime error could use up
    the crash dump.
  - Mod downloads: a host's file list can't fill a friend's disk any more (checked against free space), and a few
    more Windows device names are refused as file names.
  - A friend not yet let in no longer loads or saves when the host says so.
  - A typo in NVCoop.ini's Mode no longer turns on the testing mode that hosts by IP by itself.

## 0.1.8
- Co-op balanced and friendly fire are now two switches in the Mod Configuration Menu, for all your games, both off
  at first, and changeable any time (the host's count for everyone; friends already in get a change at once). A new
  game asks once, with a note to leave Co-op balanced off if you use mods that change the game's balance. There's no
  "Normal" mode to pick any more, and saves no longer keep a mode of their own: if you played Co-op balanced,
  switch it on once in MCM.
- Mod Organizer 2: a different load order isn't "fixed" by co-op any more (MO2 sets the order itself: the fix could
  leave a game that crashed on start). Match the host's order in MO2 instead; the message says so.
- A different load order now names the first plugin where yours and the host's split.

## 0.1.7
- Loading a save in co-op no longer pops up the Co-op Teleporter's box by itself.

## 0.1.6
- Tale of Two Wastelands 3.4: its Fallout 3 archives (Fallout3 - *.bsa, made by its installer on each PC) no longer count as different between players, and an archive invalidation file (Fallout - Invalidation.bsa, made by mod managers) is no longer compared at all.

## 0.1.5
- Tale of Two Wastelands: players on the same TTW version are no longer told their TTW archives differ (its installer builds them on each PC, never quite the same), and TTW's files are never offered for download (they're made from your own Fallout 3). A different TTW version is still caught, with the right advice.
- Drag downed friends: tap Z next to one to grab them, tap Z again to let go. You walk with your weapon away while dragging, and their bleed-out timer is paused until you let go, so you can pull them to cover and revive them there (hold E, as before).

## 0.1.4
- New license (LICENSE.txt, now in the download too): use and change it freely, no reuploads; a changed version you share must be meaningfully changed, credit the original, and be open source under the same license (code rewritten or ported from ours, by hand or with AI tools, counts as ours; ideas, features and balance values are free to use).
- TTW's and New California's quests are shared like the base game's (the host's game runs them for everyone), with nothing to set: before, they ran separately in each player's game unless listed in HostQuestMods.
- Other starts than Doc Mitchell's house work (TTW's Vault 101, New California, DUST): the quick start question only comes up in Doc's house, co-op set to start from NVCoop.ini no longer waits for New Vegas's tutorial, and a friend's own start can give back the Pip-Boy and fighting it locked (they stayed locked).
- Fixed the Mod Configuration Menu not opening since 0.1.3: our Co-op Address button in the pause menu got in its way (MCM only shows its own button when the pause menu has its usual buttons). Your address for friends joining by IP is now under MCM > New Vegas Co-op > Show My Address.
- Co-op balanced: bigger fights from two players on (they started at three). Each enemy that fights the group brings half an extra one with 2 players (about 50% more enemies), a whole one with 3 (twice as many) and one and a half with 4, with at most 8 extras alive at once. And they all come now: when many enemies started fighting at once, some never did.
- Co-op balanced: ammo is worth twice as much (vendors charge double for it; selling it pays more too), and boxes and vendors hand out half the rounds they did, on top of giving ammo half as often.
- Co-op balanced: fewer skill points a level now really works (7 + half your Intelligence instead of the game's 10 + half: the game ignored the setting it used before), and kills give a quarter less XP as meant (by mistake they could give more).
- A mod's script taking away a perk the host doesn't have (Enhanced Movement does it all the time) is no longer sent to every friend many times a second: a perk a script adds or takes away only goes to friends when it really changes.
- Fixed a friend's game crashing in big fights: an enemy that died on the friend's screen but not the host's is brought back, and one swinging a melee weapon or its fists right away could crash it.
- Fixed a crash in the game itself when the console or a mod's script takes all of a character's items (RemoveAllItems) while they wear one of two identical outfits, as freshly placed Powder Gangers do.
- Fixed a crash choosing how many of an item to take or put in a box (the "how many?" prompt) just as the box's contents were matched to the host's: sharing boxes' contents now waits until the prompt is closed.

## 0.1.3
- Fast travel points unlock for everyone: a place any player discovers can be fast travelled to by the whole group (and it stays in everyone's save).
- A Co-op Teleporter in everyone's Aid items while playing together: use it to go to a friend or bring a friend to you (for when someone gets stuck). It can't be dropped or sold, and it's taken away when co-op ends.
- Friends show on your Pip-Boy map (with their character's name), and as a tick on the compass when they're near.
- Friends sitting in chairs show sitting in your game too (and stand up when they do).
- Friends' characters no longer push you or each other when everyone arrives at the same spot (they stand just beside you instead), and they're hidden during cutscenes so they don't block the view.
- Join by IP address, for port forwarding or a free VPN (Tailscale, ZeroTier, Radmin VPN), all from the main menu: Host Co-op asks who can join (Steam friends, or by IP too), and Join Co-op asks how (a Steam friend's game, or by IP: type the address, shown as stars and remembered for next time). Addresses are never shown on their own or written to the logs (safe for streaming): the host finds theirs in the pause menu's Co-op Address. The host still lets everyone in.
- Works with animation mods that use kNVSE (tested with Enhanced Movement's sprint): your friends see the animations those mods give your character, at your real speed (sprinting included). Everyone needs the same animation mods installed.
- Friends' characters follow their players much more closely: about half the delay (around 300 ms down to 140 ms in our tests), no more flicking between walking and running, and fewer snap-backs.
- Downed players lie on the ground in pain instead of ragdolling (the ragdoll kept glitching). A downed friend gets a red "DOWNED" marker over them with the seconds left before they bleed out, and holding E to revive shows a progress bar under the crosshair.
- If JIP LN NVSE, kNVSE or Real Time Menus is missing (or didn't load), the game now says so on screen and won't start co-op, instead of freezing later (saving or loading from the menu froze without Real Time Menus).
- Everyone needs 0.1.3 to play together.

## 0.1.2
- Boxes and bodies no longer change their items right after a friend opens them (a friend's game first showed its own random loot, or the 500 "show" bullets on a dead enemy, then switched to the host's). They're now matched as soon as the friend aims at them.
- A friend's own reputation changes (killing a townsperson, say) now count for everyone, instead of being undone by the host's a few seconds later. Everyone else also gets the "Infamy gained" / "Fame gained" message.
- Everyone needs 0.1.2 to play together.

## 0.1.1
- Level-ups wait out fights for everyone: the level-up screen no longer pops up for friends while enemies are still attacking them.
- Starting a new game with Join Co-op now waits until Quick Start is completely done (character finished and saved) before joining, instead of pulling you in with the "finish your character" screen still open.
- Friends' characters no longer cower ("hide") when enemies are near.
- If the game freezes for 8+ seconds during co-op, NVCoop.log now records where it got stuck, so freeze reports can be fixed.
- Everyone needs 0.1.1 to play together (0.1.0 and 0.1.1 can't connect).

## 0.1.0
- First release.
