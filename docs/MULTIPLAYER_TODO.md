# MM Online remaining work

The [roadmap](MULTIPLAYER_ROADMAP.md) records implementation and local test results. Start with the playtests below. Phases 5 and 6 are proposals.

## Known issues

- [x] **Lost progress** — A flag, item, trade or egg was lost when the connection dropped before the server had it, or while it was down. The server now confirms each change and the game sends the rest again. See [the notes](../server/README.md#changes-that-the-room-must-get).
- [x] **Duplicate uploads** — Each game uploaded its player update once for every other player in the scene. It now sends one, and the server gives it to the others.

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
- [ ] **Room changes** — Join during an interaction, then disconnect the room master. Look for duplicate effects, missing collision, or movement jumping back to the start.

The local tests launch an arrow in flight and simulate other inputs at the actor or collision handler. To repeat them with the [test setup](../server/README.md#tests), run these commands from the repository root.

```sh
python3 server/test/mmo_proxy_test.py --case grass
python3 server/test/mmo_proxy_test.py --case environment
```

## Actor coverage review

- [x] **Obstacles that a switch removes** — Bombable walls, webs, sun blocks and others, 16 kinds in all, stayed solid for the other players until the scene loaded again. Two clients confirmed it. They now go for everybody.
- [ ] Check the scripted guards and the props with several colliders or cutscenes that the list below leaves out.
- [ ] For each gap below, reproduce it with two clients and add a regression test when extending the handler.

Found by reading the code, not yet reproduced. None of them stops the progress of a room, because every player can still do it alone.

- Snowballs, icicles and bushes break on one screen only. Their drops stay with that player, unlike those of crates.
- Mines in the air and on a path explode for one player. Only those in the water are shared.
- Beehives and the paintings of the Ocean Spider House fall for one player. Their contents need a check.
- The stone pillar in Stone Tower Temple (`Bg_Ikana_Dharma`) is hit apart on one screen. Its switch does not remove it after a reload either, so it needs its own packet.
- Rolling boulders, floating ice and lily pads move by themselves and can be at another spot for each player.
- Mirrors light up only for the player who holds the light. The sun blocks behind them are shared.

Run `python3 mm/2s2h/Network/MMOnline/tools/actor_coverage.py --list` to inspect explicit registrations. A single profile can have several variants. The [interactive actor notes](../server/README.md#interactive-actors) describe the ones covered so far.

## Phase 4 — Chat and server commands

- [x] Add in-game text chat with room isolation, input limits and a way to cancel typing without triggering gameplay controls.
- [x] Support `/help` and slash commands in chat and the server terminal. Keep administrative actions restricted to the terminal until permissions are available.
- [x] Let the host make players admins, who can change the clock from the chat. Never trust a name for it.
- [x] Let the host inspect and adjust a room's clock from the terminal. Verify that every client receives the change and that time-song votes still work.
- [ ] On Windows, open the chat in fullscreen and in a window, with a controller connected and with a keyboard that is not English. In the `MMSteamLink` window type `/help` and `/settime 2 14:30`. Then make the guest an admin from the host's chat, and change the clock as the guest.

The [chat and command notes](../server/README.md#chat-and-commands) list the keys, limits and commands. To repeat the local test, run `python3 server/test/mmo_proxy_test.py --headless --case chat`.

## Phase 5 — Secure connections and player identity

- [ ] Protect direct connections before accepting credentials. The [current server](../server/README.md#limits) has no authentication or encryption.
- [ ] Keep Steam's name override and verify Steam identity before linking a profile. A display name alone cannot establish ownership.
- [ ] For direct connections, reuse the existing **Name** field. Add `/login` with private credential entry and keep secrets out of chat, command history and logs.

## Phase 6 — Optional server-side player saves

- [ ] Decide which progress belongs to the room and which belongs to a verified player. Preserve existing [room saves and local slots](../server/README.md#the-save-slots-of-a-room).
- [ ] Decide when to load a linked profile automatically and when to show file select. Cover first joins, returning players and unavailable profiles.
- [ ] Test migration with copies of existing saves, including reconnects, simultaneous logins, interrupted writes and recovery from backup.
