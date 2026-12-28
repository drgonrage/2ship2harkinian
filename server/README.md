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
game client uses, and `FrameCodec.cpp` next to it. Keep the `server` folder
inside the repository.

The server needs zlib. Linux and macOS use the system zlib (on Linux the
`zlib` development package). On Windows the build downloads zlib 1.3.1 and
links it in with the C++ runtime. A dynamically linked OpenSSL build also needs its OpenSSL runtime libraries.
`-DMMONLINE_BUNDLED_ZLIB=ON` does the same on other systems.

The Windows download from GitHub (`2ship-windows`) contains
`MMOnlineServer.exe` next to the game. A server built with
`-DMMONLINE_PORTABLE=ON`, as that one is, keeps its state file in the folder
it is started from.

The server keeps the clock of each room in `server/mmo_server_state.json`. The
file stays in the server folder, so a clean rebuild does not reset the clock.
Use `--state <file>` to put the file somewhere else. Delete the file to start
every room clock from scratch.

Start the game, open the menu, then **Network → MM Online**. Set the host and
port, then tick **Enable MM Online**. The server shows the address for the host when it starts, see
[TLS and player saves](#tls-and-player-saves).

## TLS and player saves

The server starts with TLS and player saves on. Existing room state and local slots keep their formats. Use a trusted host. The server can see your login password while processing it, so choose a unique password for each server.

| Start | Connections | Player saves |
|---|---|---|
| `./MMOnlineServer` | TLS | on |
| `./MMOnlineServer profiles=0` | TLS | off |
| `./MMOnlineServer tls=0` | not encrypted | on |
| `./MMOnlineServer tls=0 profiles=0` | not encrypted | off |

### Quick start

1. Start `MMOnlineServer`. At the first start it makes its own certificate. It then shows an address such as `tls://localhost#3f0c…`.
2. In **Network → MM Online**, copy the whole address to **Host**, with the part after `#`. On other computers, put the name or IP address of the server in place of `localhost`. The port stays in its own field.
3. Choose your name and room, enable chat and at least one sharing option, then connect. Press **Y**, send `/register` by itself and enter the password in the private prompt. On later visits use `/login` with the same room and name.

The part after `#` is the SHA-256 fingerprint of the certificate. The game accepts only that certificate, so nobody else can pose as the server. Give the address to the players over a channel that you trust. It stays the same as long as the server keeps its certificate.

The certificate and its private key are in `mmo_server_state.json.tls-key.pem`, next to the state file. Keep that file private, and move it together with the state file. If it is damaged, the server does not start. Restore it, or delete it to get a new certificate and a new address.

A game with an address without `tls://` gets a message that the server needs TLS.

With `tls=0` the players enter only the name or IP address. **Then passwords and everything else travel without encryption**, and others on the network can read them. The game says so in the password prompt. Use this on a network that you trust, or through a VPN.

For Steam, see [Steam hosting](#steam-hosting). It needs no address, password or TLS settings.

### Direct connections

Install OpenSSL development files before configuring the client and server. Both builds look for OpenSSL 1.1.1 or newer. A server without it only starts with `tls=0`, and has no logins.

To use a certificate of your own, for example for a domain, its subject alternative names must include the hostname or IP that players enter. The players then need no fingerprint.

For example, start the server from a shell with these environment variables set.

```sh
MMO_TLS_CERT=/path/to/fullchain.pem MMO_TLS_KEY=/path/to/key.pem \
  ./server/build/MMOnlineServer --port 21051
```

1. The certificate chain and private key must be PEM files. Keep the key on the server.
2. Enter `tls://game.example.org` in **Host** and use the separate **Port** field. The client requires TLS 1.2 or later, checks the certificate chain and server name, and never retries in plaintext. For a private CA, set `MMO_TLS_CA` to a trusted CA file on the player's machine before starting the game. Otherwise the client uses OpenSSL's default trust paths.
3. Set **Name** before connecting. Direct accounts use the exact name in that room. Keep text chat and at least one sharing option enabled. At file select or in game, type `/register` once or `/login` on subsequent visits. Press Enter, then type the password in the masked field. Enter submits and Escape cancels. The password must be 12 to 128 UTF-8 bytes. Never append it to a command.
4. Guests may still play. A connection name carries no account or admin rights. Only one connection may use a particular room profile at once. A reconnect can resume a linked profile for two minutes with its private session token. After a server restart, direct players sign in again.

The server hashes passwords on a bounded worker with a random salt and PBKDF2-HMAC-SHA256 (600,000 iterations). Credentials travel in a separate TLS-protected frame outside the chat and compression streams. The room can still receive ordinary gameplay from guests. Keep the server restricted to players you trust.

### Steam hosting

Player saves are on when MMSteamLink starts the server and the game. Set `MMO_PROFILES=0` on the host to turn them off. They are also off with `--no-server`, and with `--no-game` unless `MMO_ROOM_KEY` or `MMO_PROFILES=1` is set. The game that you start yourself then needs the same `MMO_ROOM_KEY`. A server for `--no-server` must run with `tls=0`. Leave the direct TLS variables unset. The helper uses the host's Steam identity and accepts friends through the Steam lobby. Each guest connection gets the sender ID from the host's Steam networking API. The helper sends that identity on the local stream before the game handshake, using a fresh bridge key shared only with the server. The server listens on IPv4 loopback in this mode. The host game proves ownership with the existing room key. Keep both keys private.

Steam names still override the **Name** field. Steam profiles sign in automatically and use a separate namespace from direct accounts. A name change keeps the same Steam profile. This design trusts the host machine and helper. The local connections between game, helper and server use loopback TCP.

### What gets saved

- The room keeps the shared clock, world flags, shared collectibles, heart upgrades, quests and story under the existing sharing options.
- A verified player keeps inventory slots, bottles, equipment, upgrades, C-button assignments, health, magic, rupees and ammunition. Room items, trades and quest flags are reconciled after the personal inventory loads. Every two seconds during gameplay the client sends changed values and retries until acknowledged. A Song of Time empties bottles, clears trades, rupees and ammunition, and resets the Razor Sword. A moon crash returns to the last song checkpoint when available. Restoring respects the current slot's capacities.
- The same save also has what the room does not keep (`own` in `PlayerSave.h`): the bank, the heart containers and pieces, the quest items, the dungeon maps, small keys, stray fairies and Skulltula tokens, what Takkuri stole, the scarecrow song, the D-pad items, the player's own [story flags](#story), the rewards that the player got from characters, and the flags of the scenes. The flags of the scenes belong to the counts: without them the room would give a heart or a key a second time.
- **At sign-in the save of the server wins.** The game puts these values in place of the local ones, and then a message in the chat names the parts that were different, for example after somebody edited the file. The file on the computer gets them the next time the game saves. A save that the server got from an older game has no `own`, so its first sign-in takes those values from the local save as they are.
- The client sends nothing during a talk, a cutscene or a minigame, or while an item is on its way. The save would have only a part of it.
- When the others play the Song of Time, or the moon falls, while a player is away, `PROFILE` has `missedCycle`. The client then resets the flags and counts with the rules of `Sram_SaveEndOfCycle` (`ClearMissedCycle` in `WorldSync.cpp`).
- These stay in the local save only: the minigame records, the lottery guess, Epona's place, the form and the mask, the photo of the Pictograph Box, the position, the play time, and the flags of a game that is running.
- The first ordinary room slot used while signed in links its slot number and eight game name bytes. A returning player with a matching room slot goes through the game's normal load path. On a new computer, a profile with an inventory creates its linked slot through the game’s new-file routine, without the intro, and starts in South Clock Town. An existing file or backup blocks creation. For older resource-only profiles, first sign in and play on the original computer to upload the inventory. Renamed, offline and debug slots cannot overwrite the profile. Local files still hold the complete game save. A different slot can still be played locally.
- Back up the room state file together with its adjacent `.players/` directory, such as `mmo_server_state.json.players/`. Each room and account gets a separate versioned file. Protect that folder because it contains password hashes and personal save data. The server writes via a temporary file and keeps a `.bak` copy. It ignores abandoned temporary files and reads the backup when the main record is damaged. If both copies are unreadable, the server leaves them untouched. The host must restore a working backup.

Run `python3 -B server/test/player_save_test.py` for the player save with real games. It is for Linux and needs `cage`. The hidden games sign in on a new computer, with an edited file, and after a missed Song of Time and a missed moon crash. They also check that the rewards of characters reach a late player once.

Run `python3 -B server/test/profiles_test.py` for the TLS, account and storage tests. It also starts hidden games on Linux. To include the test with an existing save, set `MMO_TEST_SLOT` to an existing normal new-cycle room save. The test copies it to a temporary home. Run `python3 -B steam/test/profiles_test.py` with the built mock Steam library for the identity test.

## Wire format

Every message is a 4 byte little endian length, then that many bytes of JSON
text. The same framing is used in both directions.

When the top bit of the length is set, the bytes are compressed: a piece of one
raw deflate stream (zlib, window bits -15) per connection and direction, ended
with a sync flush whose last 4 bytes (`00 00 FF FF`) are left out, as in
WebSocket compression. Each message is compressed against the ones before it,
which makes the traffic about 7 times smaller. The client sends its
`HANDSHAKE` plain and the server answers plain until it accepts the handshake,
so a client or server of another version still reads the version error. Both
sides accept plain and compressed frames. See `mm/2s2h/Network/FrameCodec.h`.

Each JSON object has a `type` field:

| Type | Direction | Purpose |
| --- | --- | --- |
| `STEAM_IDENTITY` | host helper → server | Once per guest stream, only with the private bridge key. |
| `PROFILE_AUTH` | client → server | Direct registration or login, when `login` in `ROOM_INFO` is true. |
| `PROFILE` | server → client | Private linked player save or a new profile with an empty save. `missedCycle` is true when the save is from before a new cycle. |
| `PROFILE_SAVE` and `PROFILE_SAVED` | both | A validated update of the player save and its private acknowledgement. |
| `HANDSHAKE` | client → server | First game packet. Carries `room`, `clientId` (0 for a new one) and the full client state. The server answers with `ALL_CLIENT_STATE` and fixes the client id. |
| `ALL_CLIENT_STATE` | server → client | Full list of clients in the room. Each entry has `self` set for the receiving client. Sent on join, leave and disconnect. |
| `UPDATE_CLIENT_STATE` | both | One client's slow state changed (scene, room, entrance, form, name). The server stores it and relays it to the room. |
| `PLAYER_UPDATE` | both | Realtime player position, rotation, pose, form, Tatl, weapon effects, sounds, the note of the instrument, the tip of the hookshot while it is out and the textbox of the NPC that the player talks to. Sent once per frame, only when another client is in the same scene. The server gives it to every client with a loaded save in that scene. An older game sends one for each client, with `targetClientId`, and the server forwards it to that one only. |
| `NPC_UPDATE` | both | NPC positions, angles, poses and AI state, twenty times a second. The server forwards it to the clients in the same scene. |
| `ENEMY_UPDATE` | both | Enemy positions, angles, velocity, health and the colour filter of the last hit, twenty times a second. Each enemy also carries the spawn point that names it. The server forwards it to the clients in the same scene and in-game room, or in the whole scene when `carried` is set. |
| `ENEMY_DEATH` | both | One enemy died: id, params and the spawn point that names it. Any client sends it for an enemy that it killed, and the other clients kill their copy. The server relays it to the rest of the room. |
| `ENEMY_SPAWN` | both | One client made an enemy that the other clients may not have: id, params, home position, world position, rotation and health. The server sends it only to the clients that are in the same scene and in-game room and within 4000 units of the spawn point. |
| `ROOM_INFO` | server → client | `room`, `saveId`, the id of the room's save slots, `session`, a secret of this client, and `features`, what this server can do that an older one cannot (`worldAck`, `playerRelay`, `chat`, `lobby`). Sent after the handshake. |
| `WORLD_STATE_REQUEST` | client → server | Asks for the shared world. Sent on join and after a new cycle. |
| `WORLD_STATE` | server → client | The shared world of the room: `cycle`, the scene flags (`scenes`), the flags that only last while a player is in the scene (`temp`), the lit `torches`, the `items` and the `trades`. |
| `WORLD_FLAG` | both | Scene flags that changed: `changes`, a list of `scene`, `word`, `bit`, `on`, `keep` and `dungeon`. `keep` is set when the Song of Time does not reset the flag. `dungeon` is set when a small key was used. |
| `WORLD_ITEM` | both | One player got an item that everyone gets. `key` names the chest or the giver, so it counts only once. |
| `WORLD_TRADE` | both | One of the three trade slots changed: `slot` and `item`, 255 when the item was handed over. |
| `WORLD_KOUME_SAVED` | client → server | The player of this game gave Koume the potion. The server keeps who it was in `koumeSavers` of the room in its state file, one entry for each cycle, and writes it to its log. |
| `WORLD_ACK` | server → client | The server has the change with the number `seq`. See [Changes that the room must get](#changes-that-the-room-must-get). |
| `WORLD_ITEM_SHOWN` | both | The player who opened the chest holds the item up now. |
| `WORLD_TORCH` | both | One torch was lit, and for how many milliseconds (`ms`, -1 for good). |
| `WORLD_SCENE_ENTER` | client → server | The client entered a scene. When nobody else is in it, the scene starts over. |
| `WORLD_SCENE_CLEAR` | server → client | The temporary flags and torches of a scene are gone. |
| `TIME_STATE` | client → server | The pause state, `sceneNum`, `day` and `time` of one client, once a second. The server uses it to start the room clock when the client is in Clock Town, and to stop the clock only when every loaded client is paused. `menu` says that the player is in a menu, and is also sent at once when that changes. `busy` says why the player cannot be asked about a song of time, or is empty. |
| `ROOM_PAUSED` | server → client | `paused`: every player of the room is in a menu, so the world stops. Sent when a client joins and on every change. See [The pause menu](#the-pause-menu). |
| `WORLD_TIME` | server → client | The clock of the room: `time`, `day` and the client id that reported it. The server owns it and advances it. Sent when a client joins, four times a second, and when the clock starts or stops. |
| `HEARTBEAT` | both | Keeps an idle client connected. The server echoes an optional `sentMs` to the sender so the game can estimate transit time for rolling boulders. With `pingMs`, the last ping that this game measured (-1 for none), the answer also has `pings`: the client id and ping of each player in the room, and `admins`: the ids of the host and the admins there. |
| `CHAT` | both | One line of the chat. The client sends `text`. The server sends `text`, `name` and `clientId` to the whole room, the sender included. With `system` set it is a notice without a name, for one player or the room. See [Chat and commands](#chat-and-commands). |
| `LOBBY_JOIN`, `LOBBY_READY` and `LOBBY_LEAVE` | client → server | The player waits in the lobby, is ready or not (`ready`, also in `LOBBY_JOIN`), or goes back to the file select. See [The lobby](#the-lobby). |
| `LOBBY` | server → client | To the players in the lobby, on every change: `host`, the client id with the start button, and `players`, the `clientId` and `status` of everybody in the room (`waiting`, `ready`, `choosing` a file, `playing` or `away`). |
| `LOBBY_START` | both | The host sends it to start the game, with `anyway` set when somebody is not ready. The server sends everybody in the lobby `delayMs`, the time until the start, and `late` when the others play already. |
| `SERVER_MESSAGE` | server → client | Info or error, for example a version mismatch. |

The protocol version is `MMO000010`. The server refuses other versions.

## Tests

`test/mmo_proxy_test.py` starts its own server, a proxy in front of it and two
game clients. The proxy changes the NPC packets of the first client, so the
script can check how the second client reacts.

```sh
python3 server/test/mmo_proxy_test.py                # every case
python3 server/test/mmo_proxy_test.py --case clock   # one case
```

- `stable match` sends two NPC entries with the same id and params. The second
  client must reject the incorrect home and follow the entry with the original home.
- `server clock` reports clock `0x2AAA`, then pauses only the first client,
  then both clients. The server clock must tick in the first two phases and
  stop in the last one. The second client must take the clock from the server.
- `enemy death` uses the same spot. The proxy sets the health of the
  authority's enemies to 1, and the authority kills its enemies with the
  `gMMOnline.DebugKillEnemies` test CVar. The follower must take the health,
  receive the death and kill its own Deku Baba.
- `--case hearts` spawns the boss heart container in North Clock Town on
  two temporary debug saves. The host, guest and both together collect it.
  A fourth run disconnects the guest before the shared animation starts.
  Each player should gain one heart of maximum health and have no pickup left.
- `shared world` (`--case world`) needs no game. Two socket clients check the
  flags, items, torches, the start of the Bombers' game, a hidden Bomber that two players reach, a late join, the resets of the Song of Time and of a
  moon crash, and a server restart.
- `lost connection` (`--case progress`, Linux and macOS) runs three games. Each loses
  its connection around a story flag, an owl statue, a map, a floor, two powers, a
  mask and an egg: while they are on their way, before they are made, and after they
  arrived but before the answer. The room must have each of them once.
- `--case ranch --headless` runs two clients through the entrance checks, scoring, Romani’s retry dialogue, Great Bay movement effects, the Twinmold sword test and the alien invasion. `--scene clock` compares where both games show the aliens, and `--scene late` lets the host come back in the middle of the defense. Use `--case things --scene Ranch --headless` for balloons, invaders and chicks, and `--case obstacles --scene Milk --headless` for the Milk Road boulder.
- `--case ride --headless` plays Cremia's milk run five times with two games: won with the hits of the
  player who does not run the chase, lost, with the game that runs it frozen on the way, with the
  Circus Leader's Mask on one rider, and with arrows of the player who does not run the chase that
  hit just before a bandit reaches the pots. The intro is skipped.
- `--case kafei --headless` (Linux and macOS) plays Sakon's Hideout three times with two games: together
  to the end, with a player who comes in later, and with a lost mask. It steers the games through
  `mmonline_test_commands.txt` (`gMMOnline.DebugQuestTest`, see `QuestTest.cpp`).
- `--case leaving --headless` (Linux and macOS) has one player finish with Kamaro, the frog of the Laundry
  Pool, the mayor's meeting and the guard of the Bombers' hideout. The other player stays there and must see the
  same characters as after a reload.
- `--case robbery --headless` (Linux and macOS) plays the robbery of the Bomb Shop's lady with two games.
  Only the first player may turn the texts. It also has that player leave, come late, hang and do nothing,
  stops the server in the middle, sets the clocks a little apart (`--scene clock`), lets Sakon escape in one
  game first (`--scene escape`), plays her thanks with the Blast Mask (`--scene thanks`), and has each of
  them hit Sakon (`--scene hit`), with and without the option that skips the story.
- `--case texts --headless` (Linux and macOS) checks the rules of a [shared scene](#shared-scenes) with a text of
  three pages and a question: who turns it, the answer, the same text twice, a player who hangs, and a player
  with another text.
- `--case scenes --headless` (Linux and macOS) plays the robbery, the quest of Anju and Kafei and Romani's thanks in two games, also
  with skipped cutscenes and in a second cycle. It reports where they drift apart:
  a page that opens more than 1.5 seconds later, a character more than 100 units away for 3 seconds, a flag or an
  item that only one player gets, or a scene that does not end. `--scene kafei` or `--scene romani` plays a part of them. A new scene is
  one row in `SCENES` of `scene_drift.py`. `scene_drift_test.py` tests the comparison without a game.
- `--case busy --headless` (Linux and macOS) has one player play the songs of time while the other rides
  Epona or reads a text, and then when both are free. The way the busy player is found is in
  [Busy players](#busy-players).
- `--case cycle --headless` (Linux and macOS) turns on every flag of the story and of the scenes, and checks
  that a new cycle turns off all that the original game does not keep: for players who are there, for one whose
  scene loads just as the vote passes, and for one without a connection (`--scene together`, `interrupted` or
  `away`).
- `--case chat` (needs `--headless`, Linux) presses real keys in two hidden games
  (`virtual_keyboard.py`). It checks that typing does not move the player, that
  Escape cancels without opening the menu, that a message reaches both games, and
  that both follow the clock of the terminal and a Song of Double Time after it.
  With `--keep` and `grim` it also takes screenshots.
- `--case soaring` (Linux and macOS) has a player soar away from the inverted Stone Tower
  while another one is on the tower, in the temple or in Clock Town.
- `--case temple` compares the moving parts of the Great Bay Temple in two games: the valves and their
  cameras, the elevators, a seesaw and the shaft. `--scene valves`, `elevators`, `seesaws` or `shaft` runs one.
- `--case lobby` (needs `--headless`, Linux) makes a new file in two hidden games with key
  presses. It checks the ready marks, the question before a start without everybody, the
  way back, a server restart in the lobby, that both cutscenes start within 250 ms and a
  player who comes later. `LobbyTest` in `server_relay_test.py` checks the rules without a
  game.
- `time songs` (`--case songs`) needs no game. Two socket clients vote on the
  Song of Double Time by day and by night, a refusal, Pierre's dance (by
  distance, no prompt), a player far from him, his dig on the third night, the
  Inverted Song of Time
  there and back (the clock must run at a third of the speed) and the Song of
  Time, which also ends the slow time. A player without a save is not asked.
- `spawn` runs in the same spot. The proxy adds one `ENEMY_SPAWN` packet from
  the first client. The server must pass it to the second client, and the
  second client must make the enemy and log it without echoing the spawn.
- `enemy sync` runs in Termina Field and moves every enemy in the packets of
  the first client. The second client must match the enemies and follow them.
  Both clients start next to the Deku Babas near the south of the field. The
  check looks for a Deku Baba that aims at its shifted position and reaches it.
  Use `--entrance` and `--pos x,y,z` to try another spot.
- `--headless` draws the games on invisible screens, so no window opens. It
  needs `cage`.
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
start. Before that moment every client keeps its own clock, so the intro does
not use up the first day.

The server is the only source of the time. A client never sets it: the client
in South Clock Town only says when to start, and the room starts at the dawn
of the first day (6:00, day 1), whatever day or hour that client has. Every
client then takes the clock of the server. A Song of Double Time or an
Inverted Song of Time before the clock has started also starts it there. The
client must report day 1, 2 or 3 to start it: a new save comes out of the
clock tower on day 0 at 5:59, so the clock starts a minute later.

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
sends `SOT_RESET` or `SDT_APPLY` and then the new clock.

A vote waits for every player in the room with a loaded save, and does not start while one of them is
[busy](#busy-players). A player who joins
or loads a save while the vote is open is asked too. The vote stays open for 60
seconds (`--vote-seconds`), and a player who is asked late gets at least half of
that. Then the server sends the cancel packet with `"reason": "timeout"`, and
each game says that not every player answered.

Pierre the scarecrow can dance the night away too. The client whose player
chose to dance sends `KAKASI_REQUEST` with the scene and the position of
Pierre, and counts as a yes. The server sends `KAKASI_PROMPT` with them to the
other loaded clients of the room, and each answers `KAKASI_VOTE` by itself: yes
when its player stands within 400 units of Pierre in the same scene. Nobody
gets a prompt. When everybody is near, the server moves the clock as for the
Song of Double Time and sends `KAKASI_APPLY`: the Pierre of each client dances.
Otherwise it sends `KAKASI_CANCEL`. When two players near the same Pierre ask
at once, the second request is a yes to the first dance, so the clock moves once.
On the third night Pierre digs away and the
clock stays. The client sends `KAKASI_DIG`, and the server passes it to the
others, so the Pierre near them digs away too. Each client plays the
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

A new save is on day 0 in the intro, until the first dawn after the clock tower.
There it keeps its own clock and reports itself paused, so the intro does not use
up the room's time even in a room whose clock already runs. At that dawn it takes
the day and the time of the room.

Every client sends `TIME_STATE` once a second with its pause state. The clock
stops only when all loaded clients in the room are paused, for example in the
pause menu, a message or a cutscene. A clock with no loaded clients is also
stopped. A client that is not paused keeps the room clock running.

### What a new cycle resets

Each game resets its own save with the code of the original (`Sram_SaveEndOfCycle`), and the server drops
the flags and items of the room that do not have `keep`. Two cases need help:

- A scene that loads just as the vote passes takes the new cycle away from that game. `MMOnline::RetryNewCycle`
  starts it again, and does not reset the save twice.
- A player without a connection misses it. When the state of the room comes with another cycle than the save
  had, `WorldSync` turns off the flags of the old cycle (`ClearMissedCycle`).

Some options turn a flag on again at once. *Skip Misc Interactions* makes Romani act as if she had met Link,
opens the gates of Clock Town and moves the Deku salesman. These flags are shared, so one player with the option is enough.

### Busy players

A song of time in the middle of a ride, a minigame or a cutscene breaks it. So nobody is asked while a
player with a loaded save is busy. The server answers the request with the cancel packet with
`"reason": "busy"` and the players in `busy`. Only the player of the song gets it, and reads who is busy
with what. An open vote of somebody else goes on.

Each game reports `busy` in `TIME_STATE`, at once when it changes (`MMOnline::BusyReason`):

| `busy` | The player |
|---|---|
| `horse` | rides Epona |
| `cart` | is on Cremia's cart |
| `game` | plays a minigame or a room with a timer |
| `ranch` | defends the ranch from the aliens |
| `hideout` | is in Sakon's Hideout |
| `cutscene` | watches a cutscene, or cannot move for more than 2 seconds |
| `talk` | has had a text open for more than 2 seconds |

A door, a scene that loads and the pause menu do not count, the question waits for them. When the player becomes busy
after the question was sent, the game answers no with `busy`. When it happens after the yes, the song
waits up to 4 seconds and then ends with `"agreed": true`, and everybody reads why. A player who joins busy is
asked when they are free. Pierre's dance has no such rule.

## The pause menu

The world goes on behind the pause menu and the Bombers' Notebook while another
player of the room plays (`MenuPause.cpp`). The player stands still, because the
buttons only reach the menu. The live world is drawn behind the menu. A hit,
grab, conversation, cutscene or scene change closes the menu. The others see the name
of the player in blue as long as the menu is open (`paused` in `PLAYER_UPDATE`).

The menu keeps its own 30 frames a second and the world its 20, so the world skips
every third frame of the menu (`MMOnline_SkipsWorldFrame`). In a skipped frame nothing
of the world is updated and nothing is sent, so the others get one position for each
step of the world, as always. `Play_SetWorldFramerate` sets the frame rate that
movements and animations are scaled for.

The world stops as in the game without other players when everybody is in a menu.
The server finds that out from `menu` in `TIME_STATE` and sends `ROOM_PAUSED`.
Players on the file select do not count. A text or a cutscene stops the clock, but
not the world. A player who is alone in the room, and one on a server that never
sends `ROOM_PAUSED`, pauses at once. The game over screen and the map of the Song of
Soaring still stop the world of their own player.

## Chat and commands

Y opens the chat in the game, and Enter sends. A slash opens it for a
command. Escape cancels. While a player types, the controls of the game do nothing,
and neither do Escape (the menu), Tab (the textures) and Ctrl+R (a reset). They work
again when the key that closed the chat is up. **Text Chat** in the menu turns it off.

Only the room sees a message. The server cuts it at 200 characters, takes out control
characters and those that change the direction of the text, and lets a player send 5
messages at once and then one each second. The text is not in the logs, because they go
into bug reports. An older game shows no chat, and with an older server the game says so.

A line with a slash is a command, and only the player who typed it sees the reply. The
terminal of the server takes the same commands, with or without the slash, and more:

| Command | Who | What it does |
| --- | --- | --- |
| `/help` | everybody | Shows the commands that this player can use. |
| `/players` | everybody | Shows who is in the room, and who is the host or an admin. |
| `/time` | everybody | Shows the clock of the room. For admins also the clock that each game shows, to see that everybody follows. |
| `/settime [day] <hour:minute>` | admins | Sets the clock, for example `/settime 14:30` or `/settime 2 14:30`. |
| `/speed <normal\|slow>` | admins | Sets the speed of the clock. `slow` is that of the Inverted Song of Time. |
| `/say <text>` | admins | Writes to the room as the server, with the name of the admin. |
| `/admin <player>` | host | Makes a player an admin. |
| `/unadmin <player>` | host | Takes that back. |
| `/rooms` | terminal | Shows the rooms, their players and clocks. |
| `/room <name>` | terminal | Picks the room for the other commands. Without it they are for the only room with players. |

The terminal can use all of them, the host those of an admin, and an admin those of
everybody. The host is the player whose game `MMSteamLink` started with the server: it
proves that with the key of the room (`MMO_ROOM_KEY`). A server without a key has no
host, so there the terminal makes the admins.

An admin is one only in the room of that moment, or in the next one when the host
changes the room. The server knows an admin by the `session` of `ROOM_INFO` and not by
the name, which anybody can copy. So it stays after a lost connection, and is gone when
the game or the server starts again. When two players have the same name, the chat and
`/players` show their numbers, and `/admin #3` picks one.

The name tags and the list of the players (P) show a star before the name of the host and
of each admin (`admins` in `HEARTBEAT`, so after up to 5 seconds, or one while the list is open). A crown is before the
player whose game leads where you are: who turns the texts of a shared scene, else the
room master, who runs the enemies (`LeaderClientId`). Without a server that sends
`admins` there is only the crown.

A day goes from 6:00 to 6:00: `/settime 1 2:00` is late in the first night.
The clock must have started, and it cannot change while the moon falls. A change goes
to every client at once, also when all of them are paused, and the chat says it. A new
day ends the game of the Bombers, as at dawn. An open vote stays open, and its song then
counts from the new time.

A terminal shows `command: ` where the commands go. Lines of the log appear above it, and
what is typed stays. Into a file or a pipe the server writes only the log.

With [MMSteamLink](../steam/README-Steam.md) the terminal is that of the helper. It gives
each line with a slash to the server through a pipe, and shows the lines of the server's
log that start with `> `, which are the replies.

## The lobby

A file that starts with the opening cutscene opens the lobby first. It shows everybody in
the room. The host has **Start Game**, the others have **Ready**, and **Back** goes to the
file select. The mouse works, and A and B on the controller. The chat works too.

- The host is the room owner of `--one-room` when they are in the lobby, or else the player
  in the lobby with the lowest client id, who joined the room first. When the host leaves or
  gets no signal, the next player is the host.
- When somebody is not ready or still picks a file, the host has to press twice. Then
  everybody in the lobby starts, ready or not.
- The server picks a moment one second later. It takes half of the ping of each player off
  their wait, so the cutscene starts at the same time for all. Skipping parts of it is up
  to each player.
- Somebody who opens a new file while others in the room play goes into the game at once.
- After a lost connection the game joins the lobby again and stays ready.
- A signed-in player whose file is made again on a new machine goes past the lobby.
- There is no lobby offline, with an older server, in a file that is past the opening, or
  in a randomizer file, which has no opening cutscene.

## Pings

P shows the players of the room and their pings, and closes the list again. It does
nothing while a player types or the menu is open. **Show Players and Pings** in the menu
picks another key.

Each game measures its own ping, the time to the server and back, and tells the server
with its heartbeat. That is every 5 seconds, and every second while its list is open, so
the ping of another player can be a few seconds old. An older game shows as `...`, and
with an older server a player only sees their own.

## Shared world

**Network → MM Online → Share World** shares the progress in the world. The
option is on by default. It does nothing in a randomizer save.

The server keeps the world of each online room in its state file, so it also
reaches players in other scenes, players who join later and a restarted
server. It holds:

- switches, cleared rooms, opened chests and unlocked doors of every scene. A
  small key that opens a door is taken from every player once.
- lit torches, with the time that they still burn.
- owl statues, the map (the Tingle maps, their clouds and the regions that a
  player reached) and the floors of a temple that a player has been on. These
  are words 9, 10 and 11 of `WORLD_FLAG`. The game sets them without a hook, so
  the client compares them with what it knew each frame. Only bits that come on
  are sent.
- items from chests, heart pieces, small keys, stray fairies and Skulltula
  tokens, and quest items from characters. A player near the opened chest
  (same scene, 600 units) holds the item up together with the opener. The
  others get it straight into the inventory with a message.

The Stone Tower turns over for everybody, because its switch is shared. Players on the
tower see it at once, and players in the temple when they come out. The Song of Soaring
turns it back in the game, but not while another player is on the tower, in its temple or
in Twinmold's Lair (`MMOnline_IsStoneTowerInUse`). When the last two soar away within a few
seconds, each still sees the other there and the tower stays inverted.

Rupees and ammunition from chests are shared too, and so are the Great Fairy's
Sword and Mask and the powers from the Great Fairies (magic, double magic, spin
attack, double defense). A power is a `WORLD_ITEM` with `power` instead of
`item`.

Nothing that a player buys is shared: the All-Night Mask, the bomb bags, the
Razor Sword, a Hero's Shield, a Powder Keg that costs money and the heart piece
that the business scrub sells. Prizes of games are shared, although a game costs
money. Each player also keeps their own rupees and ammunition from elsewhere.
"Sold out" is therefore a flag of each player.

The bottles and Heart Pieces that characters give have no flag of a chest or a
pickup, and a save can have several of them. The story flag of the reward is the
receipt (`REWARDS` in `WorldSync.cpp`). A player who joins gets each item whose
flag the room has and their save does not (`GiveMissedRewards`). For an account
the receipts are in the player save (`rewards`). Then the bottles are counted,
also one that Takkuri took: a player with fewer than the room gave gets empty ones.
This helps a save that has the flag without the bottle, but not when the player
brought a bottle that is not from the room.

Two players can get the same reward from the same character, each in their own game and at the same time. The
server keeps one of them, because they have the same key. The game that got its own ignores the one of the other
player (`HasOwnReward`). While the character still talks to this player, the reward of the other one waits
(`UpdateHeldRewards`), as only the end of that talk shows if this player gets their own.

A pickup that counts for the room goes away for everybody in the scene: a heart
piece, a small key, a stray fairy (also the one in Clock Town and those in
bubbles) and the token of a gold Skulltula. The token itself appears for
everybody, because the spider dies on every client.

### Quests

**Network → MM Online → Sync Quests** shares the items that go to characters. It
is on by default and works without Share World.

- Some characters look at their story flag only when the scene loads. The game of the
  player who finished with them moves them away, and the others do the same when the flag
  arrives (`LEAVING_EVENTS` in `WorldSync.cpp`): Kamaro, the frogs, the visitors in the
  mayor's office, who then stand in the hall, and the guard of the Bombers' hideout. It
  waits until the player there has no text or cutscene open.
- The three trade slots are the same for everybody: the Moon's Tear and the
  deeds, the room key and the letter to Mama, and the letter to Kafei and the
  pendant. When one player hands an item over, all players lose it, and all of
  them get what comes back.
- The characters remember the trade for everybody. These are event flags of the
  save. They are sent as word 6 of `WORLD_FLAG`, where `scene` is the number of
  the byte. `HANDOVER_EVENTS` in `WorldSync.cpp` lists them.
- A business scrub that traded with one player also leaves for the others in
  the scene.
- A player who joins later gets the trade items and the event flags.

A new cycle empties the trade slots. A moon crash does so too.

### Story

**Network → MM Online → Sync Story** shares the rest of the event flags of the
save (`weekEventReg`): the cleared temples, so the swamp, the mountain, the sea
and Ikana change for everybody, the side quests and what the characters
remember. It is on by default and works without the other two options. The
flags go as word 6 of `WORLD_FLAG`, like the quest flags.

Each player keeps some flags for themselves (`PROGRESS_EVENTS` and `LOCAL_EVENTS`
in `WorldSync.cpp`). The [player save](#what-gets-saved) on the server has only the
second list:

- `PROGRESS_EVENTS`: the flags that the game clears again. They hold a game or a scene in
  progress, such as the swordsman's game, the bomber's hide and seek or Cremia's
  cart while it rolls. `tools/find_local_events.py` lists them.
- `LOCAL_EVENTS`: the first view of each place and the first transformation into each form.
- What each Great Fairy said to the player the first time.
- The texts of the dog race and the state of the horse race. These bytes hold
  numbers, not flags.

The scarecrow song is not an event flag, so each player keeps their own. It is in
the player save too.

The game draws some codes for each save: the lottery numbers, the colors of the
masks in the Oceanside Spider House and the Bombers' code. The server draws them
once for each room, with the same rules, keeps them in its state file and sends
them in `WORLD_STATE`. A player who joins takes them, so they are the same for
everybody.

A new cycle resets the same things as the base game:

| | Song of Time | Moon crash |
| --- | --- | --- |
| Flags that the game resets each cycle | reset | back to the last Song of Time |
| Flags that the game keeps | kept | back to the last Song of Time |
| Trade items | reset | reset |
| Dungeon keys | reset | back to the last Song of Time |
| Other items | kept | back to the last Song of Time |
| Torches and temporary switches | reset | reset |

`cycle` counts the cycles. The server ignores a `WORLD_` packet with an old
number, so a late packet cannot bring back something from the last cycle.

### The save slots of a room

Each room has its own save slots. The server gives the room a random id the
first time somebody joins it, keeps it in its state file and sends it in
`ROOM_INFO` after the handshake. While a client is online with Share World,
Sync Quests or Sync Story on, its file select shows the slots in
`saves/online/<id>/` instead of `saves/`. Slot 1 of the room is a different file
from slot 1 offline, so the offline saves are never changed by a room, and the
room's saves are never played offline by mistake.

- The file select picks the slots when it starts. When the connection comes or
  goes while it is open, it starts again, but not while a file is named or
  copied.
- A loaded save keeps its slots until the next file select, so it is always
  written where it came from, even after the connection is lost.
- A save that is not the room's (one loaded offline before connecting) shares
  nothing of the world, the quests or the story. The player is told so. Players
  still see each other.
- A new state file gives the room a new id, so it starts with new saves too.
- The debug save and the boot to a warp point are never written, so they count
  as the room's save.

### The room is the save

The server is the only record of what was done in a room. Only changes made in
the room are sent; the progress that a save had before it joined never goes to
the server. A client that joins, or comes back after a new cycle or a lost
connection, takes the room as it is (`ClearWhatRoomLacks` in `WorldSync.cpp`):

- each shared story or quest flag, scene flag, owl statue, map or temple floor
  that the room does not have goes off, then the room's flags come on.
- the flags that stay with each player are not touched.
- the game of the Bombers is shared: it leads to the Bombers' Notebook. The room
  has its flags (the game started, each Bomber caught, the game won), and the
  count of caught Bombers follows them. The Bombers move and look as in the game
  of the room master, but each machine runs their AI for its own player, who
  talks to them and catches them there. A Bomber that another player caught
  sits down, as after a catch, and Jim leaves when another player starts the game.
- the quests are shared: Kafei and Anju, the postman's rounds, Darmani's ghost,
  the Goron Shrine gate, Pamela, the monkey, the lab fish, the giant rupees of the
  telescope scarecrow, Cremia, the beavers and Gorman. The games in the shops stay
  with each player.
- a quest in progress takes the players near along (`WORLD_ACTIVITY`): the same
  scene, layer and room, within 1000 units, as for the cutscenes. These are
  Cremia's cart, Lulu's way to the band, Aveil throwing the player out and Captain
  Keeta's race. A player who was near gets the flag, and goes to the same entrance
  when the quest changes the scene. The server passes this on and does not keep
  it. Each game ends the quest itself, and what it leads to (Cremia escorted) is
  shared with everyone. The ride with Cremia has [its own rules](#cremias-ride).
- a hit on the balloon of the Bombers or on a rock that a bomb or a Powder Keg
  breaks, such as the boulder on Milk Road, is repeated on the other players in
  the scene, like the hits on pots and grass.
- the items and powers that this player found are given back too, when the save
  that is loaded again is from before them.
- the items and powers follow the room too (`FollowRoomItems`): the save gets
  the room's, and loses the ones that the room does not have. These are the
  items that a save has only once, such as masks, songs, the Ocarina, the bow,
  the remains and the quiver and wallet upgrades, and the powers of the Great
  Fairies. Not the dungeon items (their flags count), the Powder Keg (a player
  can buy one), the Gilded Sword and the Mirror Shield (they replace another
  one) and the items that come in numbers (heart pieces and containers, keys,
  stray fairies, tokens): those come from the room, but are not taken away. The
  mask of the form that the player has at that moment stays until the next time.
- the first save that joins a room, which has no `start` item yet, gives the
  room its items instead. So Skip First Cycle counts when the room starts with
  it: the magic, the Ocarina, the Deku Mask and the two songs are then the
  room's. A save that skipped the first cycle in a room that started without
  it loses them.
- what a player buys, their rupees and their ammunition stay their own.

Only the room's own saves get here, so this changes nothing that was played
offline.

### Changes that the room must get

Flags, items, trades and eggs are kept by the room, so none may get lost. The game
gives each of these packets a number (`seq`) and its random key (`sender`), and
keeps it until the server answers with `WORLD_ACK`. The temporary switches, torches
and activities are only for the players who are there, and have no number.

- After a lost connection the game sends the unanswered changes again, and only
  then asks for `WORLD_STATE`. So the state has them, and the save keeps them.
- What the player does without a connection is recorded and sent in the same way.
  This ends when the save leaves the room's cycle: the Song of Time or a moon crash
  without a connection, or loading a save. What was done before that still counts.
- The server keeps the last number of each game with the world of the room, also
  over a restart. A change that comes twice counts once, so an egg is not counted
  twice, and an old change does not undo what another player did since.
- When the others played the Song of Time in the meantime, the changes that stay
  after the song (`keep`) still count. After a moon crash none of them do.
- The list is in memory. Closing the game before it is connected again loses it.

### One room for a host

`MMOnlineServer --one-room` puts every player into the room of the room owner,
whatever room they have set. The owner is the game that says `roomOwner` in its
handshake: the game of the host, which MMSteamLink starts with `MMO_ROOM_OWNER=1`.
MMSteamLink also makes a random `MMO_ROOM_KEY` for each run and gives it to the
server and to the host's game only, which sends it as `roomKey`. Without the
right key the server ignores the claim and the player follows the owner. A server
that was started without a key accepts a claim only while no other owner is
connected.
A player who picks another room in the game during the run (`roomChosen`) gets
that room. When the owner changes the room, the server drops the players who
follow it, and their games connect again into the new room.

A game connects again by itself when its Room setting changes (after the name
stays the same for a second), and goes back to the file select, because each
room has its own save slots.

## Enemy sync

The room master is the lowest client id in the same scene and room. It runs the
enemy AI and sends `ENEMY_UPDATE` every frame. The other clients follow it.

The game only updates actors that its own camera can see. So the room master also
wakes the enemies within 4000 units of every other player in the room. The client
that runs the NPCs of the scene, which can be another one, wakes the NPCs within
2000 units of every other player. An enemy goes after the nearest player. While it updates,
the puppet of that player takes the place of the local player. Enemies that are
not in `EnemyStateTable.c` still only notice the room master.

In the pause menu, a cutscene or a conversation the game does not update its
enemies. A client reports that in the `frozen` field of `PLAYER_UPDATE`, and the
lowest id that is not frozen becomes the room master. The NPCs have their own
bit, because a conversation does not stop them. Offline it stops the ones with a schedule, like Kafei, Sakon
and the postman, because the clock stands still too. Online the clock goes on, and they go on with it
(`MMOnline_KeepsSchedule`). After a pause the client follows
for 0.4 seconds more, so it has the current state before it takes over again.
A client that just came into a room also counts as frozen, for 1.5 seconds, so it
takes over the state of the others and does not reset it.
When every client is frozen, the lowest id stays the master. Enemies do not go
after a frozen player.

The same wait of 1.5 seconds holds for the NPCs when a client loads a scene. Some
NPCs load their skeleton in their first update. A copy takes the state of the other
machine only when both have the same number of skeletons, or it would skip that
update and crash. The lady of the Bomb Shop, Sakon and Kotake also leave when they
load after somebody has seen them. They stay for a late player while another one in
the scene still has them (`MMOnline_IsActiveForOthers`), and go on from where they
are there. They wait up to 10 seconds to hear that, but not for a client that waits
itself (4 in `frozen`), or two that come in together would wait for each other.

The scene places some characters only for a player who came through one entrance: the
beavers of a race, the Gorons at the racetrack during a race, the lady of the Bomb Shop
after the robbery, Sharp after his song, the leader of the
Bombers at the hideout, and Pamela. The packet of the carried actors has them in
`arrivals`, with the `entrance` of the player. A game in the same room that does not have
one makes it with that entrance, shows it without its own update, and removes it when
it is gone there (`UpdateGuests` in `Packets.cpp`). Pamela and Koume stay a normal
NPC for everybody. A beaver that waits at the rapids is hidden while the same brother
races another player.

A character that speaks at once to a player who comes back from a game or a scene
(`SpeaksOnArrival`) belongs to that player until the talk is over. The others see its
pose.

A follower applies the packet after its own actor update and before the draw.
Before the update, or after the draw, the local AI would overwrite it. Each
enemy gets its transform, health, hit flash and the pose of all its skeletons.
The skeletons are found at run time (`ActorSync.cpp`), so no offsets are written
down by hand.

Enemies in `EnemyStateTable.c` also get their AI state: the current action, its
timers, the damage effect and the collider switches. The state names
functions by their place in `SharedCodeTable.c` and animations by their asset
path, so a Windows and a Linux client understand each other. Run
`tools/gen_shared_code_table.py` after a synced actor gets a new action function.
Both clients must be built from the same version of that list. When a compiler
lays out the struct of an enemy in another way, only that enemy goes on without
its AI state, and the log says which one it is. Enemies that grab the player,
need another actor or drive a camera are left out on purpose.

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
a picture: it takes no input and starts no event. Both clients need the same version.
Its arrow for the next page is grey, also for the player who leads. Only the one who
talks has a blue arrow.

A client can control a single actor in place of the authority. It then sends the
actor in an `ENEMY_UPDATE` with `carried` set, and everybody follows that, the
authority too. This is used for:

- an actor in the hands of a player, and a dog until five seconds after the throw
- an NPC that talks to a player
- an NPC that stands still, for the nearest player within 200 units
- an enemy that holds the local player: a Like Like, ReDead or Gibdo, a Floormaster,
  a Wallmaster, a Dexihand, a Deep Python, or a Takkuri until a minute after it stole
  an item. Its `carry` is `HOLDS_PLAYER`. The other clients do not run it, they only
  copy its state, so the enemy never acts on a puppet with a player function. Those
  change the save of the machine that runs them.
- an enemy that grabs, for the machine of the nearest player within 600 units, so it
  grabs that player in the right frame. A 40 unit margin keeps it from going back
  and forth between two players.

Another player can free a held player by hitting the enemy. The copy of the enemy
on the other machines does not update, but it keeps its colliders in the collision
check. A hit on such a copy goes out as an `ENEMY_HIT` with `rescue` set, the collider,
the element, the damage flags, the damage and the effect. The room master does not
apply it. The machine of the held player puts the hit on its enemy right before the
next update, so the enemy reacts by its own code, and the player breaks free as by
mashing the buttons. Every enemy that grabs lets go when it sees that. A Wallmaster
lifts the player in a cutscene instead: that ends, and the player falls.

Enemies of the room master see a puppet the way they see the local player: the
puppet has the `PLAYER_STATE2_8` bit (`pose.noise`, a loud step) of its player, so a
ReDead wakes up from it too.

Guards that stop or catch a player by what that player is (the gate guards of Clock
Town, the guards of the Deku Palace and the patrols of the Pirates' Fortress, see
`IsGuard` in `Packets.cpp`) decide that on each machine for its own player, by their
own code. Everybody still sees the same guard:

- While it deals with nobody, the others follow the one of the room master, so a patrol
  walks the same way everywhere.
- While it deals with a player (blocks the way, talks, has seen the player or holds
  them in its cutscene), the machine of that player runs it alone and sends it as
  carried. The others keep running their own guard for their own player, but draw
  the one of that machine: the bytes of the actor are swapped for the draw and put
  back after it, and its place after its shadow. The lower client id shows when two
  players deal with one guard.

Blocks that a player pushes or pulls (push blocks, puzzle blocks, sliding ice
blocks, the Ikana blocks, Armos statues, Darmani's grave and the Oceanside shelves,
see `IsBlock` in `Packets.cpp`, with their state in `EnemyStateTable.c`):

- The machine of the player who pushes a block runs it, and sends it as carried
  until it stops. A push block also takes its rest place as its new home on the
  other machines, as its own code does.
- When more players push one block, the lowest client id among them runs it. The
  others send their push with their player update (`push`), and that machine adds
  the pushes as directions: pushes against each other cancel and the block stays.
  A block at rest waits 200 ms before it starts, while another player is in the
  scene, so that a push from the other side can come in time.
- Each player more who pushes the same way adds half of the normal speed, and the
  speed never goes over twice the normal one, however many players push. The block
  takes extra updates in the frame for that, so it works for every kind of block.
- The room master sends the blocks that are not where they were spawned every 2
  seconds, and a player who comes later gets them there.

Cuccos are driven by the room master like enemies. Small rocks, grass, pots,
crates, snowballs of both sizes, icicles, beehives and the paintings of the Ocean
Spider House (`sProps` in `EnemyStateTable.c`) are separate copies on
every client. When a player lifts or throws one, the copies are lifted and thrown
too, and then break by their own code. A hit goes out as an `ENEMY_HIT` with
`prop` set. Every client drops its own items.

An enemy is named by its spawn point, not by a number in a list: the client
sends the home position that the enemy had when the scene loaded, and the other
clients pick the enemy with the same id, params and spawn point. This stays
right when the two players have a different number of enemies, for example
after one of them killed an enemy that the other one still has. Some enemies
change their params when they start, so `ENEMY_SPAWN` also has the place of the
enemy in the actor list of the scene (`index`, or -1).

The scene places its actors again at every dawn and dusk, and each client does
that at its own moment. A spawn that comes before makes a copy, which goes as
soon as the scene places the real one. `--case dawns` checks it in four scenes.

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

`gMMOnline.DebugEnemyTest` is an actor id: the room master spawns that enemy, with
the params of `gMMOnline.DebugEnemyParams`, in front of the puppet of another player.
`gMMOnline.DebugHorseTest` 1 puts the player on Epona at save load, and 2 only logs.
`gMMOnline.DebugRescueTest` is a time in tenths of a second: the room master sets off a
bomb at that enemy when it has held another player that long.
`gMMOnline.DebugGuardTest` gives the player form value - 1 at save load and puts them in
front of the first Clock Town gate guard of the scene (the `guards` place).
`gMMOnline.DebugBlockTest` places one push block in front of both players: 1 has the
follower push it and then put its own copy back at the start, 2 has both push it the
same way, 3 has them push it against each other (the `blocks*` places).
`gMMOnline.DebugEnemyEverywhere` has every machine place the `DebugEnemyTest` actor at
`DebugEnemySpotX`/`DebugEnemySpotZ`, as a scene would (a Wizrobe gets three platforms and
skips its intro), and `gMMOnline.DebugEnemyRage` has the follower hurt that Cucco until it
calls its swarm (the `enemy-wizrobe` and `cucco-swarm` places). The boss and enemy aids log
`Attack counts`, which the `gyorg`, `twinmold`, `odolwa` and `enemy-wizrobe` places compare.
`gMMOnline.DebugEnemyNatural` only watches the `DebugEnemyTest` enemy that the scene has
(the `enemy-gibdos`, `enemy-skullfish` and `enemy-deeppython` places).
`debug_scripts/boss_test.py` uses them in the `grab-*`, `rescue-*`, `enemy-*` and `horse` places.

`gMMOnline.DebugKillEnemies` is for the two-client test only. With value 1, the
client kills the enemies within 2000 units of the local player, eight seconds
after another player enters the scene. It uses the normal kill path, so the
master reports deaths and a guest reports lethal hits. The client resets the value to 0 after the kill.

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
- Epona (`horse`): position, rotation, scale, the jump flag and the joints of her
  skeleton, while the player rides her. The puppet draws her itself, she is not an
  actor on the follower.
- The Deku bubble (`bubbles`), in front of the mouth and in flight, and the thrown
  Zora fins (`fins`). A fin on its way is not drawn on the arm.

- Arrows, Deku nuts, bombs, powder kegs, Bombchus and carried bomb flowers
  (`shots`), from the moment the player holds them. Each has an id, so the follower
  keeps one copy with its own trail and fuse. `UpdateOwnShots` decides in the first
  frame if a shot belongs to the local player or to an enemy.

`shotEvents` carries what a shot leaves behind, once: an explosion, the fizzle of a
bomb in water, the flash of a nut. The ice platform of an ice arrow is the only one
with collision on the follower, so everybody can stand on it.

## Bosses

Odolwa is synced (`BossSync.cpp`, and the hooks in `z_boss_01.c` that are marked
`2S2H [MMOnline]`). Goht, Gyorg, Twinmold and Majora are synced the way of the
[minibosses](#minibosses) below: the room master runs the fight, and the stages,
cutscenes and death are shared. Majora's forms come from the cutscene of the form
before (`Boss07_SyncPhase`).

In the fight, Odolwa and his bugs are synced like enemies: the room master runs
them, and the hits of everybody count. Damage to a player is worked out on that
player's own machine.

- The intro, the summoning of the bugs and the death are cutscenes of the boss. Their
  actions are never copied. Each client runs its own, and starts it when another
  client in the room reports it. `PLAYER_UPDATE` carries that in `boss`: the stage
  (`BossStage`), the attack of the player that the boss guards against, and the place
  of the warp. Each client names that place some seconds before the warp appears, or
  takes over one that is named already. The one of the lowest client id counts.
- A cutscene that puts the player on a fixed spot puts the players next to each other.
- Falling blocks, the fire ring and the moths go out once, as `bossEffects` in
  `ENEMY_UPDATE`. The moths are a separate swarm on each client, after its own player.
- A player who comes in late skips the intro and joins the fight. When Odolwa is
  already dead, they get the warp and the heart container.

### Minibosses

Dinolfos, Wizrobe, Garo Master, Eyegore, Iron Knuckle, Gomess and his bats, Big Poe,
Wart, Gekko with the Snapper, Mad Jelly, Igos du Ikana with his lackeys, Captain Keeta,
the Garo and the pirate fighters use the same idea (`sMinibosses` in `BossSync.cpp`).
The fight is synced like an enemy, through `EnemyStateTable.c`. The Poe sisters have no
cutscene, so they are plain enemies. The owner of the Ghost Hut makes them on each
client and is not synced during the fight.

- `minibosses` in `PLAYER_UPDATE` carries every miniboss in the room with its stage:
  intro, fight, a cutscene in the middle of the fight, or death. A client whose copy
  is behind starts the same stage.
- While a copy runs a cutscene it takes nothing from the packets, because only its own
  code gives the camera and the player back. `GetStage` must say so until then.
- A player who comes into a running fight skips the intro. `HoldsIntro` stops it until
  the state of the others is there.
- A miniboss is never killed or made by `ENEMY_DEATH` or `ENEMY_SPAWN`.
- Stage `HOLD`: the boss has the player of that client, for example inside Mad Jelly.
  The other copies wait, and the others can free that player. `BUSY`: something that
  only that player sees, such as being thrown out by a pirate.
- A hit that only a follower sees, such as a light arrow on the guard of Gomess, goes
  out with `MMOnline_NotifyBossHit`.
- Every client has its own ring of fire for a Garo (`EN_ENCOUNT3`) and raises its Garo
  when another player fights it.
- The bubbles of Wart move on each client by themselves. Only the popped ones are
  shared, as a bit mask.
- A Deep Python comes from its wall in Pinnacle Rock, and the patrolling Gibdos of
  Ikana Canyon from the scene, on every machine (`IsNeverSpawned`). A Deep Python sent
  as a spawn would have no wall as parent and crash, and a Gibdo would start a whole
  new group on its path.
- The spawners of endless enemies (`EnEncount1`: Skullfish, Wallmasters, Dragonflies)
  run only on the machine of the room master, and the others get its enemies as
  spawns. Before, every machine made its own, and the followers saw both.
- Big Octo is synced like the other enemies that grab (`IsGrabber`): the machine of
  the nearest player runs it, and the player it sucks in keeps its camera. A player
  who is far away from Big Octo or Captain Keeta does not see its death cutscene.
- Attacks that an enemy makes with its own code on every machine are not sent as
  spawns: the fire of a Wizrobe (on the same frame of its synced attack) and the small
  fish of Gyorg (in its cutscene).
- The Cuccos that a hurt Cucco calls go after the player who hurt it (the hit
  counter of a Cucco is local). That machine sends them as carried, and the others
  show copies of them that only follow those places and hurt nobody (`SwarmCopy`).
- The ruins of the Twinmold arena break on the machine of the room master only. The
  copy of Twinmold on the other machines does not break them, and a hit of another
  player goes to the room master as a rescue hit. The opening cutscene breaks its
  ruin on every machine.

## Sync exceptions

| Area | What each player handles separately |
| --- | --- |
| Scene transitions | Goron Racetrack, personal item and mask scenes, doors, shop and dialogue camera angles, and repeat viewings of remembered scenes. Time songs, the moon crash, carnival midnight and the Bombers’ game use their own triggers. |
| Conversations | Players within 500 units of both the speaker and the NPC see the text when free. Only the initiator advances the interaction. Active scripts and automatic talk prompts stay with their owner. The Bombers and mayor’s meeting share poses. After a miniboss fight each player can speak to the character. |
| Rides | Only the riders see [Cremia’s ride](#cremias-ride), and each one has their own cutscenes and texts. Other players at the track see neither the cart nor the riders. The swamp tour boat runs for its own passenger. Great Bay’s cutscene boat follows scene cues. |
| World and inventory | Great Fairy Fountain scene flags, first visits and transformations, the scarecrow song, race data, purchases, non-chest rupees and ammunition, and temporary shop and minigame flags. Temporary switches only reach players in the scene. See [Story](#story) and [Shared world](#shared-world) for the differences between progress, purchases and pickups. |
| Combat | Each client handles its own camera, arrests, Giant’s Mask transformation, Garo fire ring and Ghost Hut operator. Wart shares stages and popped bubbles. Majora’s projectiles, Bio Deku Baba fragments and Dampé’s fires run locally. The room master handles Twinmold ruin damage, including forwarded guest hits. |
| Spawns and effects | Actors that require a local parent, including Deep Pythons and Bio Deku Baba heads, are created by the native scene or parent. Wizrobe fire and Gyorg’s fish come from the attack or cutscene. Puppet visuals and copied Cucco swarms cause no damage. Cucco movement is shared, but each client keeps its own damage counter. |
| Audio | System sounds and sounds without a position stay local. Ocarina notes use a separate channel. The looping sequence for Saria’s Song is excluded from remote fanfares. |

These rules are in `RemoteAudio.cpp`, `Packets.cpp` (`IsSharedExit`, `IsSceneCutscene`, `IsPoseOnlyNpc`), `BossSync.cpp` (`IsLocalOnly`, `IsNeverSpawned`) and `WorldSync.cpp` (`PROGRESS_EVENTS`, `LOCAL_EVENTS`, `IsSharedScene`, `IsStoryEvent`). An actor without an explicit registration may still follow a shared switch or a parent.

### Romani Ranch

For daytime Epona practice, each player in the same room and scene layer within 1,000 units must be human. The initiator asks for fresh confirmation through player updates. A missing answer cancels after five seconds. Each participant checks their own form again before following the entrance. Only the initiator receives Romani’s interactive retry prompt. The others can see the conversation nearby, as with Pierre.

Either rider can pop a balloon. The actor key includes the scene layer so daytime targets and practice targets stay separate. A pop advances Romani’s own counter once, even if two shots arrive together. The room master also shares the balloon’s movement phase and the order and growth of Grog’s chicks. The lowest client ID among active marchers leads the flock.

During the night defense, any player can shoot an alien. The room master counts
the kill, sets its next spawn time and shares the outcome of the defense. Then every
game goes to Romani’s thanks, which are a [shared scene](#shared-scenes).

The place of an alien is not sent. Every game works it out from the spawn time and the
clock. The clock of a game can be 50 units away from the one of the server, and it stands
still in a cutscene, so the invasion uses `MMOnline_InvasionTime` instead: the clock of the
server, moved on every frame.

A player who comes to the ranch after 3:50 only has the old spawn times, by which the aliens
have reached the barn. If another player is there, the game waits for the spawn times of the
room master and then joins the invasion. It gives up when nobody has sent `defendsRanch` in
`PLAYER_UPDATE` for 3 seconds. A player without the aliens counts as frozen (`frozen`) while
somebody else defends the ranch, so they never decide how it ends.

### Cremia's ride

The players who start the milk run together ride on one cart, and win or lose together
(`CartSync.cpp`). Every game has its own copy of the cart, with its own cutscenes and texts.
The cart leaves the usual sync of the NPCs for that time.

- Each rider sends `cart` in `PLAYER_UPDATE`: how far they are, their hits and the way they face.
- One game runs the chase: the one of the player who started the ride, else the one with the lowest
  id that is ready. It also sends the place of the cart and both bandits, and the pots. The others show
  that. When it leaves, pauses or sends nothing for 1.5 seconds, another rider's game goes on from there
  and keeps the chase.
- The chase starts when all riders have seen the intro. It waits up to 10 seconds for a player whose game
  still loads the track, and up to 30 seconds for one who still reads what Cremia says. Whoever comes
  later skips the intro and joins the chase.
- An arrow hits in the game of the player who shot it. That game sends how many hits its player made, and
  the game that runs the chase counts each one once. A bandit is only knocked back while it rides at
  the pots, and the game of the shooter decides that (`knocks`). When the bandit has broken into a pot
  before the news of the hit came, the pot gets that damage back.
- The bandits leave the pots alone while any rider wears the Circus Leader's Mask.
- The result goes to all riders, and each game leaves the track with it. The shared flags of the result
  (`ESCORTED_CREMIA`, `52_02`) do not hold up a rider who comes after the first one.
- Riders see each other on their seats, at the place of the seat on their own cart. Nobody else sees
  them or the cart (`inCart`).
- While they are away, their games tell the room so every 5 seconds (`WORLD_ACTIVITY` without a scene).
  Cremia is then not at the ranch, and nobody can start a second ride. Without that news she is back
  after 15 seconds, when the ranch loads again.

### The robbery in North Clock Town

Every game plays the robbery and the thanks of the lady itself, as a [shared scene](#shared-scenes).

- Sakon follows no other game from the start of the scene until the chase. The clocks of two games are a
  little apart (up to 50 units), so one starts first. The other one does not join its cutscene, but starts
  its own a moment later (`SceneSync::StartsHere`). A Sakon who only follows would never open the texts.
- A hit on Sakon counts for everybody (`sakonHit`, `RobberySync.cpp`): he drops the bag, or an arrow or a bomb
  kills him, in every game. With both at the same moment he is dead. For a second after a hit he follows no
  other game, or a game that does not know the hit yet would undo it.
- The original drops the bag while he is drawn. A player who looks elsewhere gets it 0.2 seconds later.
- The chase ends for all when he is at the end of his way in one game (`sakonEscaped`, for 3 seconds). In
  another one he can have missed the last corner by then, and would run on for ever.
- With "Skip Story Cutscenes" the hit of any player leads to the lady at once.

### Sakon's Hideout

Every player plays both Link and Kafei (`HideoutSync.cpp`). The switches, the blocks and the enemies
are shared, so the control changes from one to the other for everybody at the same time. A player who
plays Kafei looks like Kafei to the others.

- Each player in the hideout sends `hideout` in `PLAYER_UPDATE`: whether the opening is over, who they
  play, which doors are open, where their Link and Kafei stand, and the conveyor belt.
- One game runs the belt with the Sun's Mask: the lowest id that is past the opening. The others follow
  it, and take from it whether the mask is saved or lost. Any player can start the belt, by going
  through the first door as Kafei. Doors that wait for the enemies open when they open in that game.
- When a door shuts between the players, those behind it move up at the next change of control.
- A player who comes in later skips the opening and goes on where the others are.
- The clock counts as stopped for the players inside. It stands still when nobody else keeps it going.
- The door in Ikana Canyon stays open until 19:30 while another player is in the canyon or inside, also
  for a player who comes late. When Sakon sees one player, he does not open the door for anybody.

## Cutscenes

When a player starts a cutscene of the scene, the players nearby start it too.
`PLAYER_UPDATE` carries it in `cutscene` while it runs: a serial, its number, the
scene layer, the room, the position of the player at the start and the actor it
belongs to. A client joins when it is in the same room and layer and within 1000
units of that position. When it is in a conversation or a menu, it joins up to 3
seconds later, or not at all.

A player does not join a cutscene that they have already seen in this cycle, alone or
with somebody else. In the next cycle the quests start again, and so do their
cutscenes. Each client keeps a list for each save file in
`mmonline_seen_cutscenes.json`, next to the saves, with the cycle of the server. The views of a place at the
first visit also have an event flag in the save, which counts too. It is set for a
player who joins one, so it does not play again when they come there later.

- A scripted cutscene ends by itself. A camera cutscene ends with the one of the
  player who started it, or when that player leaves.
- A joined cutscene is not sent again, so it does not spread from player to player.
- When a local actor wants the cutscene that runs already, it takes it over
  (`MMOnline_TakeOverCutscene`), so it does not play twice. Many actors stand still
  until it is over and only ask then. For 3 seconds after a joined cutscene
  `CutsceneManager_Start` does nothing for it, and the actor goes on as after its end
  (`MMOnline_HasJustJoinedCutscene`).
- With the option that skips the reunion of Anju and Kafei there is no cutscene to join.
  A player in the room whose game gets the flag of the end first still sees it
  (`MMOnline_MissedReunion`).
- The cutscenes of one player alone are not sent: items, masks, doors, and the
  camera of a shop or a conversation.
- The cameras of the valves, wheels and geysers of the Great Bay Temple are only for the
  player who changed the water (`IsMachineCamera`, `MMOnline_IsSwitchChangeRemote`). So
  are those of the Goron switches and the pillars of the Snowhead Temple
  (`MMOnline_IsSwitchUsedByOther`).

Some cutscenes start with a change of the scene, for example the warp after a
boss. `cutsceneExit` carries the entrance and the cutscene index while the player
leaves, and the players nearby go along. `IsSharedExit` leaves out the ones that
all clients start anyway (time songs, moon crash, midnight of the carnival) and
Goron Racetrack transitions.

Cutscenes that an actor runs with its own code (`Cutscene_StartManual`), like the
intro of a boss, can not be started from outside and are not shared. The ones of
Odolwa have their own sync, see [Bosses](#bosses).

### Shared scenes

Some scenes have texts that every game shows itself, because everybody gets the flags and the rewards. There one
player turns the texts and answers the questions for all (`SceneSync.cpp`). `SCENES` lists these scenes, with
their texts and the actors that must not follow another game meanwhile.

- The lowest id of those who have the same text open turns it. The buttons of the others do nothing there,
  and their arrow for the next page is grey instead of blue (`MMOnline_IsTextOfOthers`).
- `sharedScene` in `PLAYER_UPDATE` has the text that is open, and the steps of the last 10 seconds. A step is
  one page or the end of one text, with the answer. A game goes on when somebody else has made the step. So a
  player who was away for a moment catches up, and gives the same answer.
- A player who leaves or loses the connection does not count. One who sends nothing does not count after
  3 seconds. When a page stands for 15 seconds, everybody can turn it.
- A player with another text does not wait: after 2 seconds they turn their own.
- Without a server every player turns their own texts.
- The hook is in `Message_ShouldAdvance`, which every actor asks, so an actor needs no code of its own. One
  that starts its scene before the first text calls `MMOnline_EnterSharedScene` until then.
- To add a scene, put it in `SCENES`, and test it with `--case scenes`.

A talk that a player starts needs no entry. There is one talk with a character at a time:

- While somebody talks to a character, the other games only show it (`MMONLINE_CARRY_HELD`), so A does nothing
  there. The players nearby see the textbox.
- Two players can still press A before one game hears of the other. Then it is one talk: `talk` in `sharedScene`
  names the character, and all its texts are shared as in a scene, with the answer of the lowest id. Somebody
  who is behind catches up with the pages and the answers of the whole talk.
- Shops, the bank and games are left out (`OWN_TALKS`). Each player pays for themselves there.

The plan for the other scenes is in [cutscenesyncplan.md](../cutscenesyncplan.md).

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

## Interactive actors

Clients send confirmed interactions as ordered `ENEMY_HIT` events. The room
master includes movement and periodic state in `ENEMY_UPDATE`. The existing
relay forwards both. Clients match a loaded actor by scene, room, actor ID,
parameters, placement index and home position. Use the same game build on
both clients. These messages add no fields to the server save.

| Spawn category | Supported actors | What other players see |
| --- | --- | --- |
| PROP | Square signs (`En_Kanban`) | Cuts, moving pieces and repairs. The sign resets when everyone moves away. |
| PROP | Mines in the water and in the air (`Obj_Mine`) | Chain movement, impacts and explosions. |
| PROP → ENEMY | Flying pots (`En_Tubo_Trap`) | Either player can wake a pot. Lift, flight and impact use one actor identity. |
| BG | Pirate boats (`Obj_Boat`) | Boarding and path motion update the rideable boats. Cutscene boats use the native scene cues. |
| BG and PROP | Woodfall flower, Great Bay waterfall and Snowhead pillar | Room switches update the live flower collision, freeze or thaw the waterfall and remove individual pillar sections. A section slides the way its puncher sent it. A game that stood still while the pillar went down and up again puts its sections back from the switches. |
| BG | Valves, water wheels, shaft, elevators and seesaws of the Great Bay Temple | Every client moves them from the shared switches, and the room master keeps them together. A push turns the valve for everybody in the room. The weight of every player counts on a seesaw. A player on a moving part is sent with the place on it (`ride` in `PLAYER_UPDATE`), so they stay on it whatever the delay is. This needs Share World. |
| BG | The chandelier of the Goron Shrine (`Obj_Chan`) | It turns and swings alike, and its pots break. Every player gets a Rock Sirloin. |
| PROP and BG | Rolling boulders (`En_Goroiwa`), floating ice (`Obj_Driftice`) | They follow the room master. A boulder also turns around or breaks for everybody. |
| BG and others | The stone pillar (`Bg_Ikana_Dharma`), icicles that fall (`Bg_Icicle`), mirrors (`Bg_Ikana_Mirror`), lily pads (`Bg_Lotus`), fields of grass (`Obj_Grass`) | The hit, the fall, the light, the sinking and the cut blades. Lily pads share their drift, sinking, hidden time and return. |
| ENEMY and others | Gold Skulltulas (`En_Sw`), fairies in bubbles (`En_Elfbub`) | The spider dies and leaves its token. The bubble pops. |
| BG | Panels and barrels (`Obj_Taru`), large crates (`Obj_Kibako2`) | Broken wood stops blocking movement. Nearby players within 600 units run the native barrel or crate drop logic. |
| BG and ITEMACTION | Magic beans (`Obj_Bean`) | Linked soil changes category after spawning. Watering starts growth without a reload. Either player can start the ride. |
| BG, PROP and others | Obstacles that a switch removes: bombable walls and floors, spider webs, sun blocks, ivy, the ceiling blocks of Ikana Castle, gravestones, the fireplace gate, big icicles, lilies and the sleeping scrub | They break as soon as the shared switch is set, with their own effects and no cutscene. |
| NPC | Purple fortress patrols (`En_Ge2`) | The shooter's native hit starts the knockout or stun. Patrol updates pause until recovery. Arrests and detection stay local. |

The server's existing shared switch flags still handle persistent world changes.
The live room snapshot can remove an already broken object without replaying
the explosion or awarding another drop. Temporary movement and damage last
only while a client retains the room state.

Run `python3 server/test/mmo_proxy_test.py --case environment` to launch two
temporary games. The test launches an arrow in flight and lets the game check
its collision. It supplies the other interactions at the actor or collider,
including a simulated rider. It also repeats break packets in the fortress
waterway. The test uses the debug save and `gMMOnline.DebugEnvironmentTest`
with 1 for interactions, 2 for observation and 0 for normal play.

The obstacles need no packet of their own. The game looks at their switch only when they
spawn, so `EnvironmentSync` looks at it all the time and removes one that is still whole.
One that this player hit keeps its own cutscene. Run
`python3 server/test/mmo_proxy_test.py --headless --case obstacles` to break them in twelve
scenes with two games each, three scenes at a time. `--scene ikana` runs only those scenes.

Run `python3 server/test/mmo_proxy_test.py --headless --case things` for the rest of the
table, the props with colliders, the fairies and the tokens. Add `--scene Gibdo` to test
the five-bean trade in Beneath the Well as host, as guest and as both at once. The test
shows the beans with button presses. The game of the
player that a well Gibdo goes after runs it, and the others follow that copy. In a trade it
only sends its pose, because its actions hold the player who sees them. The others see its
text, and the shared switch opens the door and removes their copy. `--scene "Gibdo grab"`
has it hold one player, and `--scene "Gibdo walk"` has it chase one. Both compare its place
and animation in the two games, also with the Gibdo Mask on the player who watches.

Run `python3 mm/2s2h/Network/MMOnline/tools/actor_coverage.py --category PROP`
to inspect explicit registrations. Use `--list` for all spawn profiles.
The report excludes indirect effects from switches, story events and items.
An entry can cover just one variant of an actor.

## Keaton grass

The room master confirms the first cut and keeps control of the patch while
it stays in the room. A hit on a running bush goes to the same player.
`ENEMY_HIT` carries a request or a confirmation with the patch's starting
position, parameters and bush index. That index stays the same as the bush
runs. If the owner leaves, the new room master continues from the latest
movement and timers.

Each confirmed cut drops a collectible for the player who hit the bush and
for every player within 600 game units of it. Each player picks up their own
drop. Spin attacks count across the patch, so the ninth spin cut drops a red
rupee. Keaton's mask and collectible requirements still apply to each player.

`PLAYER_UPDATE` carries the running bushes, missing slots and elapsed time.
Someone joining or returning to the room sees the current patch without
getting earlier drops. This state lasts while players are in the scene and
doesn't change the server save format.

Run `python3 server/test/mmo_proxy_test.py --case grass` with the game and
server built. The test uses two temporary game profiles in North Clock Town
and feeds sword and spin hits into the grass collision handler.

## Deku flowers

One player fits in a Deku flower. `MMOnline_IsDekuFlowerTaken` stops the dive of
the local player while a remote Deku player is in the same flower, from the start
of its dive until it launches. When two players dive at the same moment, the one
with the lower client id stays and the other jumps out.

## Lost connections

A client sends `TIME_STATE` every second. After 4 seconds without a packet the
server sends its room an `UPDATE_CLIENT_STATE` with `online` false. The others
hide its player, and the next client runs the enemies and NPCs. When packets
come again, the server waits 0.5 seconds for the backlog to pass, then sends
`online` true. The client that was silent follows the others for 2 seconds
before it can be the room master again.

`ROOM_INFO` gives each client its own `session`. A client that connects again
sends it in the `HANDSHAKE`, and takes its id back even when the server still
holds the old connection open. Without it, a client gets a new id while the old
one is in use. The other clients never see the `session`.

When the server refuses a handshake, it sends a `SERVER_MESSAGE` with the reason
and closes the connection one second later. The game shows the reason and tries
again every 30 seconds, or at once when the player changes the server or room.

`python3 server/test/mmo_proxy_test.py --case takeover` freezes the game of the
room master for 9 seconds (Linux and macOS) and checks both changes of master.

## Limits

- Rooms are created on demand by the `room` string in the handshake.
- The server drops a client after 20 seconds without a packet, and a connection
  without a handshake after 10 seconds. See [Lost connections](#lost-connections).
- With `tls=0` nothing is encrypted, see [TLS and player saves](#tls-and-player-saves). Profile authentication
  controls access to personal saves. Clients still report gameplay, so restrict access to trusted players.
