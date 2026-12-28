# MM Online remaining work

The [roadmap](MULTIPLAYER_ROADMAP.md) records implementation and local test results. Start with the playtests below.

## Ranch, NPC and remote player playtests

- [x] **Milk Road boulder** — Two clients confirmed that the powder keg opens the path to Romani Ranch for both immediately.
- [x] **Daytime Epona practice** — A nearby Deku or a missing confirmation blocks practice. A distant Zora stays behind. Two human riders finished together with ten points each.
- [x] **Romani’s retry dialogue** — As with Pierre, both players participate, nearby players see the conversation and only the initiator answers. The guest started practice. Both returned, the host saw the dialogue and only the guest controlled the prompt.
- [x] **Balloon targets** — Share movement and count each pop once. Both players can shoot. Credits balloons stay scripted.
- [x] **Ranch invaders** — Both clients saw a guest hit an alien and saw it enter its respawn wait. The shared clock and individual spawn times control each path.
- [x] **Cucco Shack** — A guest’s Bremen march recruited chicks on both clients. Share the trail, order and growth.
- [ ] **NPC cutscenes** — Retest Pierre, the mayor and Romani under latency. Verify nearby players see the dialogue, only the initiator controls it and everyone can move after it ends. Try stopping and retrying practice.
- [ ] **Ranch events** — Try a mask change just before entry, a late join during the invasion and a full night of defense. Collect all ten chicks, watch them grow, stop marching and check Grog’s reward.
- [x] **Twinmold’s Lair** — Sword swings work for both players. Both clients swung swords in the input test, including a guest whose B slot was empty despite an equipped sword.
- [ ] **Mask rendering** — Compare the Bremen march height and the Bunny Hood’s ears on both screens while moving and stopping. The puppet now uses the sender’s root movement flags and ear rotation.
- [x] **Remote movement effects** — Both clients left footprints in sand and received the other player's water entry effects. A separate test with Zora Link confirmed that his bubbles reached the observer. The clients also share ripple, dust and snow cues.
- [ ] **Visual check** — Compare both screens during fast Zora swimming and when stepping onto sand, dirt and snow. Check that effects follow each player and stop when they stop.
- [ ] **Lobby** — Open new files on two or more machines over the internet, start from the host and compare when the opening cutscene begins. Try the mouse buttons with Mouse Look on. See [the notes](../server/README.md#the-lobby).
- [ ] **Great Bay Temple** — Play it with two or more players. Turn the valves in the water wheel room while somebody else is there, ride the wheel platforms and elevators together, and use the seesaws from both ends. The hidden games cover one valve, one elevator, one seesaw and the shaft; nobody has ridden the wheel behind the frozen waterfall yet.
- [ ] **Cremia's ride** — Ride with two or more players and shoot the bandits with real arrows; the tests only make the hit itself. Look at the other riders on the cart, also with three or more, and let one player read Cremia's explanation much longer than the others.

The [sync exceptions](../server/README.md#sync-exceptions) describe which interactions have their own rules.

## Known issues

- [x] **Cremia's ride** — The second player to finish never left the Gorman track, and of two who arrived together one stood at the start while the other rode. All riders now share one cart, the bandits, the pots and the result, and leave together. `--case ride` plays a won ride, a lost one, one where the game that runs the chase freezes, and one with the Circus Leader's Mask. See [the notes](../server/README.md#cremias-ride).

- [x] **Gibdo bean trade** — The player making the trade finishes the disappearance locally. The door switch removes the other copies. A trading Gibdo only sends its pose, because its actions froze the others. In a chase, a grab or a fight, the game of the player it goes after runs it and the others follow, with or without the Gibdo Mask. Players nearby see the conversation. The tests make the whole trade with button presses as host, as guest and as both at once.

- [x] **Lost progress** — A flag, item, trade or egg was lost when the connection dropped before the server had it, or while it was down. The server now confirms each change and the game sends the rest again. See [the notes](../server/README.md#changes-that-the-room-must-get).
- [x] **Duplicate uploads** — Each game uploaded its player update once for every other player in the scene. It now sends one, and the server gives it to the others.

- [x] **Double enemies and dogs** — The scene places its actors again at every dawn and dusk, but not at the same moment for everybody. A guest then had both the copy from the room master and its own. The game now knows an enemy by its place in the actor list of the scene and removes the copy.
- [x] **Fairies, Skulltulas and tokens** — The Clock Town fairy and the fairies in bubbles stayed for the others after somebody took them. Some gold Skulltulas stayed alive for the others, and the token was only there for the player who killed it. Now it appears for everybody and goes when somebody picks it up.

## Windows and Steam playtest

Use the same game build on both PCs. Leave the automated test settings off.

- [ ] On Windows with real Steam, host a game, join through the friends list, disconnect, rejoin and close the host game. Check for the socket lock warnings and invalid pipe errors reported during shutdown.
- [ ] Cut one player's network, open a chest and collect an item, then restore it. Check that both players have the item once and that the chest stays open.
- [ ] Play with three or more people in one scene. Everybody should see everybody else move.
- [ ] Watch remote players, NPCs, dogs and enemies on a high-latency connection. The local tests confirmed packet delivery. Visual smoothness still needs a playtest.
- [ ] Compare both players' `game.log` and `relay.log` with the host's `server.log` in the matching `logs/MMOnline-*/` folders. Record the time and scene of any freeze so it can be matched to packet gaps, blocked writes or long game ticks.

## Phase 3 playtests

Repeat each interaction with the guest acting first, then swap roles.

- [ ] **North Clock Town** — Cut Keaton grass with regular and spin attacks. Check that both nearby players can pick up their own drops. Repeat with one player more than 600 units away and with a player joining after the cut.
- [ ] **Pirates' Fortress courtyard** — Shoot a walking purple guard, then try a Deku nut on another guard. Compare the positions through knockout, stun and recovery. Check that a guard can resume patrol and still detect either player.
- [ ] **Fortress waterway** — Hit one of two nearby water mines while the other player looks away. Check the swing and explosion on both screens. Break the wooden panels and walk through each opening on both clients.
- [ ] **Barrels and large crates** — Check drops for nearby and distant players. Rejoin after a break and verify that old drops do not appear again.
- [ ] **Signboards** — Cut the same sign simultaneously from different directions. Compare the pieces, play the Song of Healing, then check that the sign resets when both players move away.
- [ ] **Magic beans** — Plant and water a bean while both players are present. Ride together to the end of the route. Have one player step off early and check that the other stays on the platform.
- [ ] **Dawn and dusk** — Stay in South Clock Town and in Termina Field over a dawn and a dusk, with one player in a talk or a menu at that moment. Check that no dog or enemy is there twice.
- [ ] **Goron Shrine** — Light the chandelier and break its pots as a Goron. Check that both see it turn and swing alike, and that each player can carry a Rock Sirloin to the Goron.
- [ ] **Boulders and ice** — Stand together on the floating ice, and walk beside a rolling boulder on the path to Snowhead. Check that neither jumps on a slow connection.
- [ ] **Room changes** — Join during an interaction, then disconnect the room master. Look for duplicate effects, missing collision, or movement jumping back to the start.

The local tests launch an arrow in flight and simulate other inputs at the actor or collision handler. To repeat them with the [test setup](../server/README.md#tests), run these commands from the repository root.

```sh
python3 server/test/mmo_proxy_test.py --case grass
python3 server/test/mmo_proxy_test.py --case environment
python3 server/test/mmo_proxy_test.py --headless --case obstacles --scene Milk
python3 server/test/mmo_proxy_test.py --headless --case ranch
python3 server/test/mmo_proxy_test.py --headless --case things
python3 server/test/mmo_proxy_test.py --headless --case dawns
```

## Actor coverage review

- [x] **Obstacles that a switch removes** — Bombable walls, webs, sun blocks and others, 16 kinds in all, stayed solid for the other players until the scene loaded again. Two clients confirmed it. They now go for everybody.
- [x] **Things that only one player saw change** — Large snowballs, icicles, beehives, the paintings of the Ocean Spider House, mines in the air, the stone pillar in Stone Tower Temple, mirrors, lily pads, fields of grass, rolling boulders, floating ice and the chandelier of the Goron Shrine. Two clients confirmed each gap, and `--case things` now checks them.
- [x] **Scripted guards and compound props** — Keep arrest cameras, cue-driven guards and boat sentry detection local. Share the live effects of switches on the Woodfall flower, Great Bay waterfall and Snowhead pillar sections.
- [x] **Flying pots and boats** — The two-game tests cover a guest waking a Snowhead pot and all four patrol boats in the Pirates' Fortress. The Great Bay Coast boat only follows cutscene cues.
- [x] **Lily pads** — Share drift direction and phase, sinking, underwater time and return.
- [x] **The pause menu** — The world goes on behind it until every player of the room is in a menu. A hit, a text, a cutscene or another scene closes it. See the server README.
- [ ] Open the menu in a boss fight, a minigame, on Cremia's cart and on a slow connection. The automated tests only cover the Snowhead Temple.
- [ ] Play through the Inverted Stone Tower pot rooms, ride the pirate boats with a guest and check the three temple puzzles under latency. Check camera transitions, collision and the room master leaving.

Mines on a path are in the code of the game but in no scene.

Run `python3 mm/2s2h/Network/MMOnline/tools/actor_coverage.py --list` to inspect explicit registrations. A single profile can have several variants. The [interactive actor notes](../server/README.md#interactive-actors) describe the ones covered so far.

## Phase 4 — Chat and server commands

- [x] Add in-game text chat with room isolation, input limits and a way to cancel typing without triggering gameplay controls.
- [x] Support `/help` and slash commands in chat and the server terminal. Keep administrative actions restricted to the terminal until permissions are available.
- [x] Let the host make players admins, who can change the clock from the chat. Never trust a name for it.
- [x] Let the host inspect and adjust a room's clock from the terminal. Verify that every client receives the change and that time-song votes still work.
- [ ] On Windows, open the chat in fullscreen and in a window, with a controller connected and with a keyboard that is not English. In the `MMSteamLink` window type `/help` and `/settime 2 14:30`. Then make the guest an admin from the host's chat, and change the clock as the guest.

The [chat and command notes](../server/README.md#chat-and-commands) list the keys, limits and commands. To repeat the local test, run `python3 server/test/mmo_proxy_test.py --headless --case chat`.

## Phase 5 — Secure connections and player identity

- [x] Protect direct accounts with [verified TLS](../server/README.md#tls-and-player-saves). It is on by default, together with the player saves. With `tls=0` players can log in too, without encryption.
- [x] Keep the Steam name override and obtain identity from the host bridge. The mock Steam test covers a false ID, matching names and one account returning with a new name.
- [x] Use **Name**, `/register` and `/login` with a private password field. The hidden game test checks that the password stays out of logs.
- [ ] Test Windows TLS packaging and real Steam hosting with player profiles on two machines.

## Phase 6 — Optional server-side player saves

- [x] Preserve the room save and local slots. Store current resources with the verified player and protect against restoring them across cycles.
- [x] Link an ordinary room slot after sign-in. Automatically load a matching slot and leave file select available if the slot is unavailable.
- [x] Check a copy of an existing save, reconnects, simultaneous logins, interrupted writes and backup recovery.
- [x] **Per-player inventory saves** — Restore inventory slots, bottle contents, equipment, upgrades, ammunition and C-button assignments. An empty client creates the linked slot. Shared progress comes from the room. Two profiles kept separate equipment across a song and a simulated moon crash.
- [x] **Flags and counts of each player** — The server also has the bank, hearts, keys, stray fairies, tokens, stolen items, the scarecrow song, the D-pad items and the player's own flags. It corrects a local file that was edited. A player who was away for a new cycle gets its resets at sign-in.
- [x] **Characters who leave** — Kamaro, the frogs, the visitors in the mayor's office and the guard of the Bombers' hideout stayed for the other players until the scene loaded again. `--case leaving` tests them. The guard and the mayor's hall are tested with only the flag, and the frogs with the one of the Laundry Pool.
- [x] **Rewards from characters** — A player who came later got the flag of a bottle or Heart Piece without the item, for good. Now the item comes too, once. The second Heart Piece of Anju's grandmother and of the swamp tourist guide reaches the others. One player's purchase no longer sells out the Curiosity Shop or the business scrub's Heart Piece for the others.
- [ ] Play through a Song of Time and a moon crash with linked profiles on two machines. Reconnect both players and compare retained and reset items. The automated test uses a vote and a server restart on day four.

## Ideas for later

Not started. The normal quests and scenes come first.

- [ ] **One player as Kafei in Sakon's Hideout** — Now everybody plays both and changes at the same moment, as in the original. Instead, one player is Kafei and the others are Link for the whole hideout.
  - The first player on the first switch becomes Kafei. With three or more players there is still one Kafei.
  - A player who is alone, or left alone, goes back to the original way, so that nobody gets stuck.
  - A setting chooses between the two ways, because the rooms take turns and each player has to wait for the other.
  - The hard parts: the doors hand over the control and play short cutscenes (`z_obj_nozoki.c`, `z_en_test3.c`), and Kafei must pass to another player when his player disconnects. `HideoutSync.cpp` already shares the switches, the belt and the look of Kafei. See [KafeiQuest.md](../KafeiQuest.md).
- [ ] **Room settings** — Options that change the game belong to the room, and only admins and the server can set them: the cutscene skips, what the Song of Time resets, difficulty, cheats, minigames, and time savers like the Dampé skip. Graphics, camera, controls, sound, fast text and autosave stay personal.
  - The server keeps them with the room and sends them to everybody who joins.
  - While connected, the menu shows them greyed out. The player's own values stay saved, and count again offline.
  - A change in the middle of a cutscene waits until it is over.
  - The cutscene skips come first, because they matter for [the shared cutscenes](../cutscenesyncplan.md).
