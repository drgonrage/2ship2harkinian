# MM Online roadmap

Phases 1 and 2 are committed. Phase 2 passed local tests.
The next gameplay issue is Keaton grass. The order of work after Phase 2 is proposed.

## Phase 1 — Steam relay, movement and server stability

- [x] Limit retries on blocked Steam streams and close sessions before shutdown (`cf69a1f25`).
- [x] Smooth remote players, NPCs and enemies across uneven packet delivery. Reset movement history on transitions (`c043f70de`).
- [x] Bound server relay work, isolate rooms and write room snapshots asynchronously (`aef2488a0`).
- [x] Collect per-session game, relay and host server logs (`3729952f6`).

## Phase 2 — Client congestion and reconnects

- [x] Keep receiving while a write is blocked. Resume the partially sent frame without breaking compression.
- [x] Limit each network queue to 512 packets and 8 MiB of uncompressed payload. Keep up to four recent movement samples per matching sender, destination and game context.
- [x] Preserve the order of events such as shots, sounds, door interactions and deaths. If events alone fill a queue, disconnect and retry. Events still in transit can be lost on disconnect.
- [x] Limit packet handling to 64 packets per game tick, checking a 4 ms budget between handlers. Request fresh world state if the scene transition queue overflows.
- [x] Run connection callbacks and actor cleanup on the game thread. Discard packets from previous connections and interrupt retry waits on shutdown.
- [x] Log queue sizes, skipped movement samples and blocked writes. Keep the existing `MMO000010` protocol and room save format.

### Local verification

| Test | Result |
| --- | --- |
| [Client congestion and reconnects](../server/test/client_network_test.cpp) | Passed, including partial writes, both queue limits, shutdown, AddressSanitizer and UndefinedBehaviorSanitizer |
| [Server relay](../server/test/server_relay_test.py) | All six tests passed, including slow readers and failed saves |
| [Shared world and time songs](../server/test/mmo_proxy_test.py) | Both suites passed, including room state after restart |
| Two headless game clients with repeated 130 ms delays | Player, NPC and dog updates arrived in South Clock Town. Eight enemy deaths reached the other client in Termina Field. |
| [Mock Steam sessions](../steam/test/steam_link_test.py) | Both games connected and recorded packet timing and queue statistics with debug logging off |

### Open checks for Phases 1 and 2

- [x] Review and commit the Phase 2 changes.
- [ ] On Windows with real Steam, host a game, join through the friends list, disconnect, rejoin and close the host game. Check for the socket lock warnings and invalid pipe errors reported during shutdown.
- [ ] Watch remote players, NPCs, dogs and enemies on a high-latency connection. The local tests confirmed packet delivery. Visual smoothness still needs a playtest.
- [ ] Compare both players' `game.log` and `relay.log` with the host's `server.log` in the matching `logs/MMOnline-*/` folders. Record the time and scene of any freeze so it can be matched to packet gaps, blocked writes or long game ticks.

## Phase 3 — Keaton grass and actor synchronization

- [ ] Reproduce the running grass desync with each player taking the first swing. Trace [Keaton grass (`En_Kusa2`)](../mm/src/overlays/actors/ovl_En_Kusa2/z_en_kusa2.c), including its child actors and category changes.
- [ ] Make both clients agree on which bushes run, where they move, which have been cut and when Keaton appears. Check for duplicate drops.
- [ ] Test simultaneous hits, late joins, room re-entry and the controlling player leaving. Repeat the player, dog, NPC and enemy movement checks.

## Phase 4 — Chat and server commands

- [ ] Add in-game text chat with room isolation, input limits and a way to cancel typing without triggering gameplay controls.
- [ ] Support `/help` and slash commands in chat and the server terminal. Keep administrative actions restricted to the terminal until permissions are available.
- [ ] Let the host inspect and adjust a room's clock from the terminal. Verify that every client receives the change and that time-song votes still work.

## Phase 5 — Secure connections and player identity

- [ ] Protect direct connections before accepting credentials. The [current server](../server/README.md#limits) has no authentication or encryption.
- [ ] Keep Steam's name override and verify Steam identity before linking a profile. A display name alone cannot establish ownership.
- [ ] For direct connections, reuse the existing **Name** field. Add `/login` with private credential entry and keep secrets out of chat, command history and logs.

## Phase 6 — Optional server-side player saves

- [ ] Decide which progress belongs to the room and which belongs to a verified player. Preserve existing [room saves and local slots](../server/README.md#the-save-slots-of-a-room).
- [ ] Decide when to load a linked profile automatically and when to show file select. Cover first joins, returning players and unavailable profiles.
- [ ] Test migration with copies of existing saves, including reconnects, simultaneous logins, interrupted writes and recovery from backup.
