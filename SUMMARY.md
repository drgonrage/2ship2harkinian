# Codebase summary

A map of this repository: a fork of 2 Ship 2 Harkinian (the PC port of Majora's Mask) that adds
online co-op, called **MM Online**. It says how the parts fit together and where to look.
The rules of each feature are in [server/README.md](server/README.md).

Written from the code on 2026-12-28. Update it when the structure changes.

## The short version

- Every player runs the full game. The server never simulates gameplay. It relays packets, and it
  owns the few things that a room must agree on: the clock, the shared world and the votes.
- For everything that moves, one client is in charge and the others copy it. That client is usually
  the one with the **lowest client id** in the place.
- Actors have no network id. A packet names an actor by its **id, params and spawn point**.
- Other players are **puppets**: `ACTOR_PLAYER` actors with their own init, update and draw.
- Offline, the game must behave like the original.

## Repository layout

| Path | What it is |
|---|---|
| `mm/src/`, `mm/include/` | The decompiled game, in C. One folder for each actor in `mm/src/overlays/actors/ovl_*`. |
| `mm/2s2h/` | The port layer, in C++: startup, menus, hooks, enhancements, randomizer, saves. |
| `mm/2s2h/Network/` | The transport of the client: socket thread, framing, TLS. |
| `mm/2s2h/Network/MMOnline/` | **The co-op client.** |
| `server/` | **The co-op server**, a separate CMake project. It compiles `sox.cpp` and `FrameCodec.cpp` from the client. |
| `steam/` | `MMSteamLink`, a helper that carries the TCP streams over Steam's relay. |
| `debug_scripts/`, `server/test/`, `steam/test/` | Tests that start real servers and games. |
| `libultraship/`, `ZAPDTR/`, `OTRExporter/` | Submodules: engine (rendering, input, audio, CVars) and asset extraction. |
| `docs/` | Build guide, co-op planning and the actor coverage list. |

`mm.o2r` holds assets from the player's own ROM and must never be committed. `2ship.o2r` holds the
port's own assets.

## How the base port works

**Startup:** `main` (`mm/src/code/main.c`) → `InitOTR` (`mm/2s2h/BenPort.cpp`) → engine, config, menus →
`ShipInit::InitAll()` → the game loop in `mm/src/code/graph.c`.

**One frame** (`GameState_Update` in `mm/src/code/game.c`):

1. Hook `OnGameStateMainStart`
2. `gameState->main()`, which in a scene updates the world and builds its draw commands
3. Hook `OnGameStateMainFinish` ← **`MMOnline::Tick()` runs here**

The game logic runs at 20 frames per second.

**Adding features without editing the game:**

- **Hooks:** the list is in `mm/2s2h/GameInteractor/GameInteractor_HookTable.h`. Register with
  `COND_HOOK`, `COND_ID_HOOK` (one actor id) or `COND_VB_SHOULD` (replace a vanilla decision).
- **Registration:** a static `RegisterShipInitFunc` runs at startup, and again when one of its listed
  CVars changes. It must be safe to run twice.
- **CVars:** settings, read with `CVarGetInteger("gName", default)`.

## Co-op client

### Files in `mm/2s2h/Network/MMOnline/`

| File | Job |
|---|---|
| `MMOnline.h` / `.cpp` | The main class, all client state, `Tick()`, packet dispatch and hook registration. |
| `Packets.cpp` | The largest file. Builds and reads most packets. Also authority, NPCs, enemies, guards, blocks, cutscenes, time songs and the debug aids. Search for `// MARK:`. |
| `RemotePlayer.cpp` | Puppets and everything drawn on them: Tatl, Epona, arrows, bombs. Also the name tag: above the drawn head (`PlaceNameTag`), blue while that player is in the pause menu (`NameTagColor`), with a crown for the leader and a star for an admin (`NameTagIcons`, drawn in `NameTag.cpp`, also in the list of `PingMenu.cpp`). |
| `ActorSync` | Reads and writes the skeletons and AI state of an actor. |
| `BossSync` | Boss and miniboss stages: intro, fight, death. |
| `EnvironmentSync` | Interactive scenery: temple machinery, signs, mines, beans, the ranch. Alien positions are not sent: each game computes them from the spawn times and `MMOnline_InvasionTime` (a smooth copy of the server clock, not `CURRENT_TIME`). |
| `WorldSync` | Shared progress: flags, chests, items, trades, story. |
| `CartSync`, `KeatonGrass` | Cremia's ride, and Keaton grass. |
| `SceneSync` | Shared scenes and talks: one player turns the texts for all, and who takes over. |
| `RobberySync` | Sakon while he flees with the bag: the hits on him, and the end of the chase. |
| `HideoutSync` | Kafei's part in Sakon's Hideout: one conveyor belt and result, late players, drawing a player as Kafei. |
| `QuestTest` | Test aid: a script plays a quest through a file (`gMMOnline.DebugQuestTest`). |
| `MenuPause`, `Lobby`, `Chat`, `PingMenu`, `Menu` | Pause behaviour, and the user interface. |
| `RemoteAudio`, `RemoteMotion.h`, `RemoteText.h` | Sounds of other players, smoothing of positions, visible conversations. |
| `EnemyStateTable.c` | By hand: which fields of each enemy are synced, and the list of props (`sProps`). |
| `NpcStateTable.c`, `SharedCodeTable.c` | **Generated** by the scripts in `tools/`. |

### What `Tick()` does

1. Connects or disconnects when the settings changed.
2. Reads incoming packets: at most 64, for about 4 ms.
3. Sends changed state: scene, world changes, then the player update.
4. Sends NPCs and enemies, about 20 times a second.
5. Applies the server's clock and matches remote state with the local actors.

Remote actor state is applied in `AfterActorUpdate`: after the local update, so that the local AI does
not overwrite it, and before the draw.

### Threads

`Network` runs the socket on a worker thread. It hands decoded JSON to the game thread through queues
protected by a mutex. **Only the game thread may touch game state.** When a queue is crowded, old
position snapshots are dropped, but events never are: if they do not fit, the client reconnects.

### Who is in charge

| Thing | Controlled by |
|---|---|
| Enemies, bosses, moving scenery | The **room master**: lowest active id in the same scene *and* room |
| NPCs | The lowest active id in the same *scene* |
| An actor that a player holds, talks to, pushes or is grabbed by | That player's client ("carried") |
| Clock, votes, shared flags and items | The server |
| Damage to a player, camera, personal cutscenes | Each player's own client |

A client in a menu, conversation or cutscene reports itself as `frozen`, and the next id takes over.
A client that just arrived, or was silent, waits a moment before it takes control.

Enemies can go after other players. While such an enemy updates, the game's player pointer is swapped
for the nearest puppet, so **`GET_PLAYER` may return a puppet inside enemy code**. Use
`MMOnline_LocalPlayer` when the real local player is needed.

### Calls from the game code

Game files call `MMOnline_*` functions, which are declared as `extern "C"`. The edits are marked
`// 2S2H [MMOnline]`. To find them all:

```sh
grep -rn "MMOnline" mm/src
```

## Co-op server

One loop on one thread (`Server::Run` in `server/src/Server.cpp`): accept, read, handle, votes, clocks,
save. Password hashing and state file writes run in the background.

| File | Job |
|---|---|
| `Server.cpp` | Connections, relay, clock, time votes, state file |
| `World.cpp` | The shared world of each room, and its resets |
| `Profiles.cpp` | Accounts and player saves |
| `Lobby.cpp`, `Chat.cpp`, `Terminal.cpp` | Lobby, chat and commands, the server terminal |
| `Certificate.cpp` | Makes the server's own TLS certificate |

The state is in `server/mmo_server_state.json`, with the player saves in `.players/` and the TLS key in
`.tls-key.pem` next to it. All three are git-ignored. **Keep the key and the player saves private.**

## Protocol

- TCP, default port 21051, TLS by default. A frame is a 4 byte length and JSON, usually compressed.
- The packet list is in [server/README.md](server/README.md#wire-format).
- The version is `MMO000010`, and the server refuses any other. To change it, edit all of these:
  `MMOnline.h` (`ClientVersion`), `server/src/Server.cpp` (`ALLOWED_VERSION`),
  `server/test/mmo_proxy_test.py` (`PROTOCOL_VERSION`), `server/README.md` and `docs/index.html`.

Who receives what:

| Packet | Goes to |
|---|---|
| `PLAYER_UPDATE`, `NPC_UPDATE`, carried actors | The same scene |
| `ENEMY_UPDATE` | The same scene and in-game room |
| `ENEMY_SPAWN` | The same scene and in-game room, within 4000 units |
| `ENEMY_HIT`, `ENEMY_DEATH` | The whole online room, and each client checks if it applies |

"Room" has two meanings: the **online room** that players join by name, and the **in-game room** of a scene.

## Saves and shared progress

- An online room has its own save slots in `saves/online/<room id>/`. Offline saves are not touched.
- **The room is the save.** A client that joins takes the room's progress. What its save had before does
  not go to the server, except that the first save in a new room sets the starting items.
- Three settings, on by default: Share World, Sync Quests, Sync Story. All are off in a randomizer save.
- Lasting changes have a number and are sent again until the server confirms them (`WORLD_ACK`), so a
  lost connection does not lose them. Closing the game before that does.
- Flags travel as `scene`, `word`, `bit`. The word list is in `WorldSync.cpp` and must match `World.cpp`.

## Build and test

```sh
cmake -S . -B build -GNinja -DCMAKE_BUILD_TYPE=Release
cmake --build build --target Generate2ShipOtr            # first time
cmake --build build                                      # game: build/mm/2s2h.elf
cmake -S server -B server/build -DCMAKE_BUILD_TYPE=Release
cmake --build server/build                               # server/build/MMOnlineServer
```

| Test | Covers |
|---|---|
| `python3 server/test/mmo_proxy_test.py --headless --case <name>` | Two games through a proxy. Cases include `world`, `enemy`, `lobby`, `temple`, `ride`, `ranch`, `kafei`, `busy`, `cycle`, and `scenes`, which finds where a cutscene drifts apart (`scene_drift.py`). |
| `python3 debug_scripts/boss_test.py <place> --auto` | Boss fights, grabs, quests, songs |
| `python3 server/test/server_relay_test.py` | Server rules, without a game |
| `python3 -B server/test/profiles_test.py` | TLS, accounts, player saves |
| `python3 -B server/test/player_save_test.py` | The player save with hidden games: new computer, edited file, missed song and moon crash |

- `--headless` needs `cage` and keeps the game windows off the desktop.
- `--case world` and `--case songs` start only the server, no game, so they are a quick first check.
- The `gMMOnline.Debug*` CVars are test aids, described in `MMOnline.h`. Leave them off for normal play.

## Common changes

| To do this | Start here |
|---|---|
| Sync the AI of an enemy | `EnemyStateTable.c`, then `tools/gen_shared_code_table.py` |
| Sync an NPC after its struct changed | `tools/gen_npc_state_table.py`, then `tools/gen_shared_code_table.py` |
| Sync something breakable or carried | `sProps` in `EnemyStateTable.c` |
| Sync moving or special scenery | `EnvironmentSync.cpp` |
| Add a miniboss | `sMinibosses` in `BossSync.cpp` |
| Keep a story flag personal | `LOCAL_EVENTS` in `WorldSync.cpp`, or `PROGRESS_EVENTS` when it is on only during a game or a scene |
| Make a character leave for the players who stay in the scene | `LEAVING_EVENTS` in `WorldSync.cpp` |
| Add a bottle or Heart Piece that a character gives | `REWARDS` in `WorldSync.cpp` |
| Put more into the player save on the server | `ValidOwn` in `PlayerSave.h`, `CaptureOwn` and `RestoreOwn` in `WorldSync.cpp`, and `ClearMissedCycle` when a new cycle resets it |
| Add a packet | Send in the client, handle in `Server.cpp` or `World.cpp`, receive in `ProcessIncoming` or `WorldSync::HandlePacket` |

The step-by-step guide is "How To: Add and Sync New Things" in [docs/index.html](docs/index.html).

## Easy mistakes

- **Table order is part of the protocol.** AI state names functions by their place in
  `SharedCodeTable.c`. Change the version when a table or a packet changes.
- **Do not sync pointers** or handles for lights, effects, cameras and object slots. They only mean
  something on one machine.
- **Do not use the live home position as an actor's name.** It can move. Use `MMOnline_HomeOf`.
- **Do not call `Object_SpawnPersistent` in the middle of a scene.** It can overflow the object slots
  and crash or warp the player. Use `MMOnline_ObjectSlotOrKeep`.
- **Things that every client makes by itself** must not be sent as spawns too, or they appear twice
  (`IsNeverSpawned` in `BossSync.cpp`).
- **Flags that reset at dawn** must also be cleared on the server (`StartNewWorldDay` in `World.cpp`).
- Keep edits in `mm/src` small, because they make upstream merges harder
  ([CONTRIBUTING.md](CONTRIBUTING.md)).

## Other documents

| Document | For |
|---|---|
| [server/README.md](server/README.md) | The full reference for co-op behaviour, packets and tests |
| [docs/MULTIPLAYER_TODO.md](docs/MULTIPLAYER_TODO.md) | Remaining work and playtests |
| [docs/MULTIPLAYER_ROADMAP.md](docs/MULTIPLAYER_ROADMAP.md) | The phases and their results |
| [docs/MULTIPLAYER_ACTORS.md](docs/MULTIPLAYER_ACTORS.md) | Which actors are synced, and how far |
| [docs/NPC-Encounters.md](docs/NPC-Encounters.md) | NPCs with special multiplayer rules |
| [KafeiQuest.md](KafeiQuest.md) | The Anju and Kafei quest: what works, what is untested, where to look |
| [cutscenesyncplan.md](cutscenesyncplan.md) | Plan for shared cutscenes: the system is built, the scenes come one by one |
| [docs/Minigames-Todo.md](docs/Minigames-Todo.md) | Ideas for shared minigames |
| [docs/Bugs.md](docs/Bugs.md) | Bug notes |
| [docs/BUILDING.md](docs/BUILDING.md) | Building on each platform |
| [steam/README-Steam.md](steam/README-Steam.md) | Hosting and joining over Steam |
| [debug_scripts/README.md](debug_scripts/README.md) | The boss and quest test places |
