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
| `PLAYER_UPDATE` | both | Realtime player position, rotation, pose and form. Sent per frame, only when another client is in the same scene. The server forwards it to `targetClientId` only. |
| `NPC_UPDATE` | both | NPC positions and angles, ten times a second. It also carries the clock and the day as a report for the server. The server forwards the actor data to the rest of the room. |
| `ENEMY_UPDATE` | both | Enemy positions, angles and velocity, ten times a second. The server forwards it to the rest of the room. |
| `WORLD_TIME` | server → client | The clock of the room: `time`, `day` and the client id that reported it. The server owns it. Sent when a client joins and on every accepted NPC update. |
| `HEARTBEAT` | client → server | Keeps an idle client connected. |
| `SERVER_MESSAGE` | server → client | Info or error, for example a version mismatch. |

The protocol version is `MMO000001`. The server refuses other versions.

## Tests

`test/mmo_proxy_test.py` starts its own server, a proxy in front of it and two
game clients. The proxy changes the NPC packets of the first client, so the
script can check how the second client reacts.

```sh
python3 server/test/mmo_proxy_test.py             # both cases
python3 server/test/mmo_proxy_test.py --case day  # one case
```

- `stable match` sends two NPC entries with the same id and params. The second
  client must move only the entry with variant 0.
- `server clock` makes the first client report clock `0x2AAA`. The server
  must send that clock to both clients, and the second client must take it.
- `enemy sync` runs in Termina Field and moves every enemy in the packets of
  the first client. The second client must match the enemies and follow them.
  Both clients start next to the Deku Babas near the south of the field. The
  check looks for a Deku Baba that aims at its shifted position and reaches it.
  Use `--entrance` and `--pos x,y,z` to try another spot.
- `--keep` copies the client logs to the temp folder for a failed run.
- The script stops only the processes it starts. Each case uses its own ports:
  21071 and 21072 for the first, 21081 and 21082 for the second, and 21091
  and 21092 for the third.
- It needs a built game (`build/mm/2s2h.elf`), a built server, a config in the
  repository root, and a desktop session for the game window.
- It prints `PASS` or `FAIL` for each check, and exits with an error when a
  check fails.

## The clock

The server owns the in-game clock of each room. The client with the lowest id
in the room reports its clock in `NPC_UPDATE`. The server stores that value and
sends it back to every client, including the reporter. A client takes the value
when its own clock is more than 50 units away (about 0.8 seconds of game time).
The client never changes the day from the server value. This keeps a client
that is on another day from jumping across the day change.

## Limits

- Rooms are created on demand by the `room` string in the handshake.
- The server drops a client after 20 seconds without a packet, and a connection
  without a handshake after 10 seconds.
- There is no encryption and no authentication. Do not expose it to the internet
  as it is.
