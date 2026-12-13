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
| `NPC_UPDATE` | both | NPC positions, angles, the clock and the day, ten times a second. The server forwards it to the rest of the room. |
| `HEARTBEAT` | client → server | Keeps an idle client connected. |
| `SERVER_MESSAGE` | server → client | Info or error, for example a version mismatch. |

The protocol version is `MMO000001`. The server refuses other versions.

## Limits

- Rooms are created on demand by the `room` string in the handshake.
- The server drops a client after 20 seconds without a packet, and a connection
  without a handshake after 10 seconds.
- There is no encryption and no authentication. Do not expose it to the internet
  as it is.
