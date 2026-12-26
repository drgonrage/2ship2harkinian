# MM Online roadmap

Phases 1 through 6 have local implementations. The [remaining work checklist](MULTIPLAYER_TODO.md) tracks manual playtests and platform checks.

## Phase 1 — Steam relay, movement and server stability

- [x] Limit retries on blocked Steam streams and close sessions before shutdown (`cf69a1f25`).
- [x] Smooth remote players, NPCs and enemies across uneven packet delivery. Reset movement history on transitions (`c043f70de`).
- [x] Bound server relay work, isolate rooms and write room snapshots asynchronously (`aef2488a0`).
- [x] Collect per-session game, relay and host server logs (`3729952f6`).

## Phase 2 — Client congestion and reconnects

- [x] Keep receiving while a write is blocked. Resume the partially sent frame without breaking compression.
- [x] Limit each network queue to 512 packets and 8 MiB of uncompressed payload. Keep up to four recent movement samples per matching sender, destination and game context.
- [x] Preserve the order of events such as shots, sounds, door interactions and deaths. If events alone fill a queue, disconnect and retry. Events still in transit can be lost on disconnect. Lasting changes of the world are sent again.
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

Phase 2 was committed in `8d0884de0`. The [Windows and Steam playtest](MULTIPLAYER_TODO.md#windows-and-steam-playtest) remains open.

## Phase 3 — Synchronization correctness

### Keaton grass

- [x] Reproduce the desync with either player hitting first. The [grass controller](../mm/src/overlays/actors/ovl_En_Kusa2/z_en_kusa2.c) clears its list of nine bushes when the patch activates.
- [x] Track each bush by patch and slot. Let one player confirm cuts and share movement, missing bushes and the timer for Keaton's appearance. Keep each player's mask and collectible checks.
- [x] Give the hitter and each player within 600 units their own collectible. Verify the [drop rules](../server/README.md#keaton-grass) for simultaneous hits, spin attacks and late joins.
- [x] Check distant players, scene re-entry, ownership transfer and reconnects. All 15 checks passed in the seven North Clock Town scenarios in [the two-client test](../server/test/mmo_proxy_test.py).
- [x] Repeat the player, dog, NPC and enemy movement checks under simulated delay. Both scenes passed with repeated 130 ms pauses.

### Interactive actors

- [x] Inventory all 576 spawn profiles with [actor_coverage.py](../mm/2s2h/Network/MMOnline/tools/actor_coverage.py). Check category changes and variants before extending a handler. The inventory lists explicit registrations only.
- [x] Add [room events and recovery snapshots](../server/README.md#interactive-actors) for supported props, scenery and patrols. Keep normal NPC and enemy movement sync.
- [x] Reproduce a guest arrow hitting a purple Gerudo patrol and the next NPC packet cancelling the knockout. Check both shooters, Deku nut stun, stationary recovery and wake-up.
- [x] Follow sign cuts, detached pieces and repairs. Remove wooden panels, barrels and large crates, including collision.
- [x] Sync water mine knockback, chain motion and explosions. Keep a struck mine moving offscreen. Test duplicate break packets and a second mine with identical parameters.
- [x] Share live bean planting and watering, trigger growth on screens already in the area and follow the platform path.
- [x] Run the two-client [environment checks](../server/test/mmo_proxy_test.py) with normal observer culling. All 13 checks passed in the fortress courtyard, waterway and Termina Field.
- [x] Share flying pots, patrol boats, lily pad movement and live temple switch effects on the Woodfall flower, Great Bay waterfall and Snowhead pillar sections. The two-client `--case things` suite passed all 24 scenarios.

See the [Phase 3 playtests](MULTIPLAYER_TODO.md#phase-3-playtests) and [actor coverage review](MULTIPLAYER_TODO.md#actor-coverage-review) for outstanding checks.

## Phase 4 — Chat and server commands

- [x] Chat in the game for each room, with limits for length and speed. The keys do nothing in the game while a player types.
- [x] [Commands](../server/README.md#chat-and-commands) in the chat and in the terminal of the server. Those that change the game work in the terminal, which with Steam is that of the host's helper, and for the host and the admins that the host picks.
- [x] Show and set the clock and its speed from the terminal. Two hidden games followed each change of the day and the hour, back and forth, and a Song of Double Time after them.

## Phase 5 — Secure connections and player identity

- [x] Add optional certificate-verified TLS for direct connections. The existing Name field identifies the account within a room. Chat opens a private password prompt for `/register` and `/login`.
- [x] Bind Steam profiles to the host helper's verified lobby peer. Exercise the real helper and server with the mock Steam library, including name changes and rejected identity claims.

## Phase 6 — Optional server-side player saves

- [x] Keep the existing room state and local game slots. Store verified personal resources in a separate versioned profile with a backup. See [setup and ownership](../server/README.md#tls-and-player-saves).
- [x] Link the first ordinary room slot, load matching slots automatically and preserve manual selection for unavailable saves.
- [x] Test a copied room slot in a hidden game, reconnects, duplicate logins, stale cycles, interrupted writes and recovery from backup.
- [x] Restore the personal inventory on a fresh machine and retain the last Song of Time checkpoint across a moon crash.
