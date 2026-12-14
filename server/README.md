# MM Online server

A small relay server for the MM Online client in `mm/2s2h/Network/MMOnline`.

The server does not simulate the game. It keeps a list of clients per room and
forwards their state. All gameplay stays on the clients.

## Build and run

```sh
cmake -S server -B server/build -DCMAKE_BUILD_TYPE=Release
cmake --build server/build -j
./server/build/MMOnlineServer --port 21051
```

The build also compiles `mm/2s2h/Network/sox.cpp`, the socket wrapper that the
game client uses. Keep the `server` folder inside the repository.

Start the game, open the menu, then **Network → MM Online**. Set the host and
port, then tick **Enable MM Online**.

## Wire format

Every message is a 4 byte little endian length, then that many bytes of JSON
text. The same framing is used in both directions.

Each JSON object has a `type` field:

| Type | Direction | Purpose |
| --- | --- | --- |
| `HANDSHAKE` | client → server | First packet. Carries `room`, `clientId` (0 for a new one) and the full client state. The server answers with `ALL_CLIENT_STATE` and fixes the client id. |
| `ALL_CLIENT_STATE` | server → client | Full list of clients in the room. Each entry has `self` set for the receiving client. Sent on join, leave and disconnect. |
| `UPDATE_CLIENT_STATE` | both | One client's slow state changed (scene, room, entrance, form, name). The server stores it and relays it to the room. |
| `PLAYER_UPDATE` | both | Realtime player position, rotation, pose, form and the tip of the hookshot while it is out. Sent per frame, only when another client is in the same scene. The server forwards it to `targetClientId` only. |
| `NPC_UPDATE` | both | NPC positions and angles, ten times a second. The server forwards it to the rest of the room. |
| `ENEMY_UPDATE` | both | Enemy positions, angles, velocity, health and the colour filter of the last hit, ten times a second. The server forwards it to the rest of the room. |
| `ENEMY_DEATH` | both | One enemy died: id, params and variant. The authority sends it, and the followers kill their copy. The server relays it to the rest of the room. |
| `FLAG_STATE` | both | The scene flags of one client, once a second while **Flag Sync** is on: `flags`, the 11 numbers of `switches[0..3]`, `chest`, `clearedRoom`, `clearedRoomTemp` and `collectible[0..3]`. The server relays it to the rest of the room. |
| `TIME_STATE` | client → server | The pause state, `day` and `time` of one client, once a second. The server uses it to start the room clock and to stop the clock only when every loaded client is paused. |
| `WORLD_TIME` | server → client | The clock of the room: `time`, `day` and the client id that reported it. The server owns it and advances it. Sent when a client joins, four times a second, and when the clock starts or stops. |
| `HEARTBEAT` | client → server | Keeps an idle client connected. |
| `SERVER_MESSAGE` | server → client | Info or error, for example a version mismatch. |

The protocol version is `MMO000001`. The server refuses other versions.

## Tests

`test/mmo_proxy_test.py` starts its own server, a proxy in front of it and two
game clients. The proxy changes the NPC packets of the first client, so the
script can check how the second client reacts.

```sh
python3 server/test/mmo_proxy_test.py                # every case
python3 server/test/mmo_proxy_test.py --case clock   # one case
```

- `stable match` sends two NPC entries with the same id and params. The second
  client must move only the entry with variant 0.
- `server clock` reports clock `0x2AAA`, then pauses only the first client,
  then both clients. The server clock must tick in the first two phases and
  stop in the last one. The second client must take the clock from the server.
- `enemy death` uses the same spot. The proxy sets the health of the
  authority's enemies to 1, and the authority kills its enemies with the
  `gMMOnline.DebugKillEnemies` test CVar. The follower must take the health,
  receive the death and kill its own Deku Baba.
- `flag sync` turns **Flag Sync** on in both clients. The proxy sets one
  clear switch bit and one clear chest bit in the `FLAG_STATE` packet of the
  first client. The follower must send both flags in its own packets, which
  shows that its game took them.
- `enemy sync` runs in Termina Field and moves every enemy in the packets of
  the first client. The second client must match the enemies and follow them.
  Both clients start next to the Deku Babas near the south of the field. The
  check looks for a Deku Baba that aims at its shifted position and reaches it.
  Use `--entrance` and `--pos x,y,z` to try another spot.
- `--keep` copies the client logs to the temp folder for a failed run.
- The script stops only the processes it starts. Each case uses its own ports,
  from the `--server-port` and `--proxy-port` values: 21071 and 21072 for the
  stable case, plus 10 for the clock, plus 20 for the enemy sync and plus 30
  for the enemy death.
- It needs a built game (`build/mm/2s2h.elf`), a built server, a config in the
  repository root, and a desktop session for the game window.
- It prints `PASS` or `FAIL` for each check, and exits with an error when a
  check fails.

## The clock

The server owns the in-game clock of each room. The first loaded client starts
the clock at its local time. After that the server advances the clock itself at
the game rate: 60 units per real second (3 units per logic frame at 20 frames a
second). The server sends the clock to every client, including the source
client. A client takes the value when its own clock is more than 50 units away
(about 0.8 seconds of game time). The client never changes the day from the
server value. This keeps a client that is on another day from jumping across
the day change.

Every client sends `TIME_STATE` once a second with its pause state. The clock
stops only when all loaded clients in the room are paused, for example in the
pause menu, a message or a cutscene. A clock with no loaded clients is also
stopped. A client that is not paused keeps the room clock running.

## Flag sync

**Network → MM Online → Flag Sync** shares the scene flags between the
players. The option is off by default.

A client sends `FLAG_STATE` once a second, and only when another player is in
its scene. The packet holds `gPlayState->actorCtx.sceneFlags`: the same flags
that the save editor shows under the current scene flags. That is the four
switch words, the chest, the cleared rooms and the four collectible words.

The receiver adds the flags to its own scene flags. It never clears a flag, so
two players cannot undo each other and a late packet cannot remove a flag that
the player just set. A client applies the flags only when the sender is in the
same scene, because the bits belong to that scene.

## Test aid

`gMMOnline.DebugKillEnemies` is for the two-client test only. With value 1, the
client kills the enemies within 2000 units of the local player, eight seconds
after another player enters the scene. It uses the normal kill path, so the
death goes to the server. The client resets the value to 0 after the kill.

## Puppet effects

The puppet draws the hookshot chain from its hand height to the remote tip.
The chain is visual only: it has no collision and does no damage on the
follower. A spin charge is not drawn as an extra effect. The spin motion
itself is still visible, because the puppet copies the pose of the remote
player.

## Limits

- Rooms are created on demand by the `room` string in the handshake.
- The server drops a client after 20 seconds without a packet, and a connection
  without a handshake after 10 seconds.
- There is no encryption and no authentication. Do not expose it to the internet
  as it is.
