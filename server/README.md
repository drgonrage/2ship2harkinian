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

The server keeps the clock of each room in `server/mmo_server_state.json`. The
file stays in the server folder, so a clean rebuild does not reset the clock.
Use `--state <file>` to put the file somewhere else. Delete the file to start
every room clock from scratch.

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
| `PLAYER_UPDATE` | both | Realtime player position, rotation, pose, form, Tatl, weapon effects, sounds, the note of the instrument, the tip of the hookshot while it is out and the textbox of the NPC that the player talks to. Sent per frame, only when another client is in the same scene. The server forwards it to `targetClientId` only. |
| `NPC_UPDATE` | both | NPC positions, angles, poses and AI state, twenty times a second. The server forwards it to the rest of the room. |
| `ENEMY_UPDATE` | both | Enemy positions, angles, velocity, health and the colour filter of the last hit, ten times a second. Each enemy also carries the spawn point that names it. The server forwards it to the rest of the room. |
| `ENEMY_DEATH` | both | One enemy died: id, params and the spawn point that names it. Any client sends it for an enemy that it killed, and the other clients kill their copy. The server relays it to the rest of the room. |
| `ENEMY_SPAWN` | both | One client made an enemy that the other clients may not have: id, params, home position, world position, rotation and health. The server sends it only to the clients that are in the same scene and within 4000 units of the spawn point. |
| `FLAG_STATE` | both | The scene flags of one client, once a second while **Flag Sync** is on: `flags`, the 11 numbers of `switches[0..3]`, `chest`, `clearedRoom`, `clearedRoomTemp` and `collectible[0..3]`. The server relays it to the rest of the room. |
| `TIME_STATE` | client → server | The pause state, `sceneNum`, `day` and `time` of one client, once a second. The server uses it to start the room clock when the client is in Clock Town, and to stop the clock only when every loaded client is paused. |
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
- `spawn` runs in the same spot. The proxy adds one `ENEMY_SPAWN` packet from
  the first client. The server must pass it to the second client, and the
  second client must make the enemy, log it and report it back.
- `enemy sync` runs in Termina Field and moves every enemy in the packets of
  the first client. The second client must match the enemies and follow them.
  Both clients start next to the Deku Babas near the south of the field. The
  check looks for a Deku Baba that aims at its shifted position and reaches it.
  Use `--entrance` and `--pos x,y,z` to try another spot.
- `--keep` copies the client logs to the temp folder for a failed run.
- The script stops only the processes it starts. Each case uses its own ports,
  from the `--server-port` and `--proxy-port` values: 21071 and 21072 for the
  stable case, plus 10 for the clock, plus 20 for the enemy sync, plus 30 for
  the enemy death, plus 40 for the flag sync and plus 50 for the enemy spawn.
- It needs a built game (`build/mm/2s2h.elf`), a built server, a config in the
  repository root, and a desktop session for the game window.
- It prints `PASS` or `FAIL` for each check, and exits with an error when a
  check fails.

## The clock

The server owns the in-game clock of each room. The clock starts only when a
client first stands in South Clock Town, at the gate by the Happy Mask
Salesman. That is the one place where the player enters Clock Town at the
start. The clock takes the local time of that client. Before that moment every
client keeps its own clock, so the intro does not use up the first day.

After the start the server advances the clock itself at the game rate: 60 units
per real second (3 units per logic frame at 20 frames a second). The server
sends the clock to every client, including the source client. A client takes
the value when its own clock is more than 50 units away (about 0.8 seconds of
game time) or when its day differs.

The server changes the day at dawn. When the third night is over it goes to
day 4 and waits there, and every client shows the moon crash. The first client
that is back in the new cycle (it reports day 1) starts the clock again at the
morning of day 1.

When a vote for the Song of Time or the Song of Double Time passes, the server
sends `SOT_RESET` or `SDT_APPLY` and then the new clock. Each client plays the
cutscene of the song first and the dawn or night transition after it, as the base
game does. From the packet until that transition is done a client does not follow
the clock of the server.

The server writes the clock of each room to `mmo_server_state.json` every two
seconds and reads it at startup. A restart therefore keeps the day and the
time. The file holds one entry per room:

```json
{
  "version": 1,
  "rooms": {
    "default": { "time": 10922, "day": 1 }
  }
}
```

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

## Enemy sync

The room master is the lowest client id in the same scene and room. It runs the
enemy AI and sends `ENEMY_UPDATE` every frame. The other clients follow it.

The game only updates actors that its own camera can see. So the room master also
wakes the enemies within 4000 units of every other player in the room, and the
NPCs within 2000 units. An enemy goes after the nearest player. While it updates,
the puppet of that player takes the place of the local player. Enemies that are
not in `EnemyStateTable.c` still only notice the room master.

In the pause menu, a cutscene or a conversation the game does not update its
enemies. A client reports that in the `frozen` field of `PLAYER_UPDATE`, and the
lowest id that is not frozen becomes the room master. The NPCs have their own
bit, because a conversation does not stop them. After a pause the client follows
for 0.4 seconds more, so it has the current state before it takes over again.
When every client is frozen, the lowest id stays the master. Enemies do not go
after a frozen player.

A follower applies the packet after its own actor update and before the draw.
Before the update, or after the draw, the local AI would overwrite it. Each
enemy gets its transform, health, hit flash and the pose of all its skeletons.
The skeletons are found at run time (`ActorSync.cpp`), so no offsets are written
down by hand.

Enemies in `EnemyStateTable.c` also get their AI state: the current action, its
timers, the damage effect and the collider switches. The state holds code
addresses, so it is used only when both clients run the same build. Enemies that
grab the player, need another actor or drive a camera are left out on purpose.

Health is shared, and the lowest health wins. A follower that hits an enemy
sends `ENEMY_HIT` with the reaction of its copy, and the room master takes that
reaction over. For half a second after the hit the follower keeps its own copy,
so the reaction is not cancelled by a packet that does not know about the hit.

NPCs use the same packet format through `NPC_UPDATE` and are named by their
spawn point too. The lowest client id in the scene that is not frozen drives
them. They sync position, angles, speed, pose and AI state. The AI state comes
from `NpcStateTable.c`, which `tools/gen_npc_state_table.py` makes from the actor
headers. While an NPC talks to a player, plays a cutscene or hands over an item,
the other clients only show it, so its text, cutscene and item stay with that
player.

A conversation is visible to players nearby. While a player talks to an NPC, its
`PLAYER_UPDATE` has a `text` field with the state of the textbox. A client in the
same scene draws that textbox when its player is within 500 units of both the NPC
and the player who talks, and has no text, menu or cutscene of its own. It is only
a picture: it takes no input and starts no event. Both clients need the same build.

A client can control a single actor in place of the authority. It then sends the
actor in an `ENEMY_UPDATE` with `carried` set, and everybody follows that, the
authority too. This is used for:

- an actor in the hands of a player, and a dog until five seconds after the throw
- an NPC that talks to a player
- an NPC that stands still, for the nearest player within 200 units

Cuccos are driven by the room master like enemies. Small rocks, grass, pots,
crates and snowballs (`PropTable` in `EnemyStateTable.c`) are separate copies on
every client. When a player lifts or throws one, the copies are lifted and thrown
too, and then break by their own code. A hit goes out as an `ENEMY_HIT` with
`prop` set. Every client drops its own items.

An enemy is named by its spawn point, not by a number in a list: the client
sends the home position that the enemy had when the scene loaded, and the other
clients pick the enemy with the same id, params and spawn point. This stays
right when the two players have a different number of enemies, for example
after one of them killed an enemy that the other one still has.

Enemy packets only count inside the room that both players are in. Two players
in the same scene but in different rooms do not share enemies, because each
room has its own actors.

The scene load puts the same enemies on every client. An enemy that only one
client has, for example because that client started it, is new: that client
sends `ENEMY_SPAWN` for it. The server gives the packet to the clients that are
in the same scene, in the same room and within 4000 units of the spawn. Such a
client makes the enemy with the game's own spawn function. A spawn for an enemy
that a client already has at that spawn point is dropped, so the packets cannot
loop.

The spawn goes to the player that is nearest to the enemy, not only to the
player of the sender: the other player can stand next to an enemy while the
sender is far away. The same spawn is sent again every three seconds, because
the server drops it for a client that has no scene yet and the sender gets no
answer. The receiving client drops the copies, so a repeat is harmless.

A client reports an enemy that it owns, or one that the owner does not have.
The owner then makes that enemy too, so the room shows the same enemies. A spawn packet names the enemy by the spawn
point from scene load. The live home position of an enemy moves, so it must not
be used for that: the receiver would save a moved point as the name of the
enemy and report it back as a new one.

## Test aid

`gMMOnline.DebugKillEnemies` is for the two-client test only. With value 1, the
client kills the enemies within 2000 units of the local player, eight seconds
after another player enters the scene. It uses the normal kill path, so the
death goes to the server. The client resets the value to 0 after the kill.

## Puppet effects

The puppet draws the hookshot chain from its hand height to the remote tip.
The chain is visual only: it has no collision and does no damage on the
follower.

`PLAYER_UPDATE` also has the state of these effects. None of them does damage or
takes part in the targeting on the follower:

- The trail of a sword, punch, fin or Deku spin. The puppet draws it itself while
  `pose.swing` or the matching state flag is set, and holds effect slots only in
  that time.
- The charge, the ring of a spin attack and the sword beams (`thunder`). The
  sparks of the charge and the light on the ground are not drawn.
- The drums, the guitar and the pipes. `Player_Draw` picks them from the animation,
  so `pose.anim` names it for the animations in `sDrawAnims` (`RemotePlayer.cpp`).
- Tatl (`fairy`): position, size, colours and glow. She belongs to the puppet and
  is not an actor.

## Player sounds

`AudioSfx_PlaySfx` is the one entry of all sounds. While another player is in the
scene, `RemoteAudio.cpp` records each sound at the position of the local player,
of Tatl, or of an arrow, hookshot or Zora fin, and `PLAYER_UPDATE` carries the
list in `sfx`: id, pitch, volume, reverb, and the position when it is not that of
the player. The other clients play them at the puppet. Menu and system sounds
stay local.

`note` is the note that the instrument plays: a serial that changes with each new
note, instrument, pitch, vibrato, bend and volume. The game has one ocarina
channel, for the local player. `remote_ocarina.c` runs the same script on a
sequence player of its own with a channel for each remote player, so all of them
can play together. It reads the script address from sequence 0, and stays silent
when a mod replaced that sequence with another layout. An instrument is silent
from 2000 units.

The receiver queues two frames before it plays, about 0.1 seconds, so an uneven
connection does not change the rhythm. The sound of an
arrow or bomb at the place it hits is not sent.

After the last note of a song the game plays the full song. `song` carries its
number and the form of the player, once, and the other clients play the same
sequence with the instrument of that form. It replaces their scene music until it
ends, so a client ignores it when the player is far away, in a cutscene, or while
its own game plays a fanfare. A local fanfare always takes over.

## Deku flowers

One player fits in a Deku flower. `MMOnline_IsDekuFlowerTaken` stops the dive of
the local player while a remote Deku player is in the same flower, from the start
of its dive until it launches. When two players dive at the same moment, the one
with the lower client id stays and the other jumps out.

## Limits

- Rooms are created on demand by the `room` string in the handshake.
- The server drops a client after 20 seconds without a packet, and a connection
  without a handshake after 10 seconds.
- There is no encryption and no authentication. Do not expose it to the internet
  as it is.
