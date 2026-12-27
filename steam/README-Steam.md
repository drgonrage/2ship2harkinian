# MM Online over Steam (MMSteamLink)

Play MM Online with Steam friends: no IP address, no open port. The host runs
the server, and Steam's relay network carries the game between the machines.
Friends join from the Steam friends list.

It runs on Linux and Windows, and a Linux player can play with a Windows
player.

## What you need

In one folder:

| | Linux | Windows |
|---|---|---|
| the game | `2ship.appimage` | `2ship.exe` |
| the server (only the host uses it) | `MMOnlineServer` | `MMOnlineServer.exe` |
| the helper | `MMSteamLink` | `MMSteamLink.exe` |
| the launchers | `Host over Steam.sh`, `Join over Steam.sh` | `Host over Steam.bat`, `Join over Steam.bat` |
| the Steam library | `libsteam_api.so` | `steam_api64.dll` |

The Steam library is not in the download. Without one next to it, MMSteamLink
takes a copy from your installed Steam games: many of them ship it. It finds
Steam through the registry on Windows (and `C:\Program Files (x86)\Steam`), and
in `~/.local/share/Steam`, `~/.steam` or a Flatpak or Snap Steam on Linux. It
looks in every Steam library that `steamapps/libraryfolders.vdf` lists, also on
other drives, and up to five folders deep in each game, so it also finds the
copy of a Unity game (`<Game>_Data/Plugins`) or of Proton. A copy must have the
functions that MMSteamLink uses; `SteamFriends_v017` and `v018` both work. To
pick one yourself, put it next to MMSteamLink: copy it from the Steamworks SDK
(`redistributable_bin/linux64/libsteam_api.so` on Linux,
`redistributable_bin/win64/steam_api64.dll` on Windows) or from a game folder,
or name it in `MMSTEAMLINK_STEAM_LIB`.

Steam must be running and logged in. MMSteamLink runs as Valve's free test
app Spacewar (AppID 480, `steam_appid.txt`), so your friends see you
"playing Spacewar" while it runs. You do not need to own anything.

## Host

Run `Host over Steam.sh` (Windows: `Host over Steam.bat`). It:

1. starts `MMOnlineServer` on port 21051 with `--one-room`. The room is kept in
   `mmo_server_state.json` next to it, so the next session goes on from there.
2. makes a friends-only Steam lobby and shows its id.
3. starts the game, connected to the server.

Type `i` and Enter to invite a friend through Steam, `q` and Enter to stop.
Closing the game stops it too. The server saves the room when it stops, and
also each time the world changes. On Windows, stop with `q` or Ctrl+C rather
than by closing the window: closing it gives the server only a few seconds.

### Player profiles

The server keeps the items of each player. This is on by default. To turn it off for this session, open a terminal in the game folder. On Linux, use `MMO_PROFILES=0 ./MMSteamLink host`. On Windows, use PowerShell.

```powershell
$env:MMO_PROFILES = "0"
.\MMSteamLink.exe host
```

Friends join normally. Steam signs everyone in automatically. Keep the room state file and its adjacent `.players` folder together when moving the server. Use the same room on the next visit. No TLS address or password is needed for Steam.

## Join

Run `Join over Steam.sh` (Windows: `Join over Steam.bat`). It lists the friends who host. Type the number, or
the lobby id that the host gives you, or accept a Steam invite. You can also
right-click the host in the Steam friends list and choose **Join Game**.

The game starts and connects to MMSteamLink on `127.0.0.1:21061`, which sends
everything to the host. Saves work as with any MM Online room: the room has its
own save slots on your machine, apart from your offline saves.

The game takes the address and your Steam name from MMSteamLink for this run
(`MMO_SERVER`, `MMO_NAME`). Your MM Online settings stay as they are.

Everybody plays in the host's room, the Room setting of the host's game, whatever
room they have set. A player can still pick another room in the game: the game
then connects again and goes to the file select, and the player stays in that
room. When the host changes the room, the others who are in the host's room go
along.

## Chat and commands

In the game, Y opens the chat of the room, and Enter sends. The host can also type commands in the
window of MMSteamLink, after `command:`, for example `/time` or `/settime 2 14:30` for the clock of the
room. The host can type them in the chat too, and let a friend do it with
`/admin <name>`. `/help` lists them, see
[Chat and commands](../server/README.md#chat-and-commands).

## Steam Deck and Steam shortcuts

On Linux, add `Host over Steam.sh` or `Join over Steam.sh` to Steam as a
non-Steam game.
Started by Steam without a terminal, the output goes to `MMSteamLink.log`, and
errors show in a window (zenity or kdialog). A joiner started this way waits
for a Steam invite.

On Windows, the `.bat` launchers open a console window. When its output does not go to
a console (a shortcut that logs to a file), errors also show in a message box.

## Options

```
MMSteamLink [host | join [lobby id]]
  --port <n>         port of the server on the host (default 21051)
  --local-port <n>   port that the game of a friend uses (default 21061)
  --server-exe <p>   the server (default: MMOnlineServer(.exe) next to MMSteamLink)
  --state <p>        the state file of the server
  --game-exe <p>     the game (default: 2ship.appimage or 2ship.exe next to MMSteamLink)
  --no-server        use a server that already runs on --port. If that server was
                     started with MMO_ROOM_KEY, set the same value here.
                     It must run with tls=0, and there are no player profiles
  --no-game          do not start the game; start it yourself
  --quiet-errors     no error windows
```

## How it works

The game and the server only speak TCP on `127.0.0.1`. MMSteamLink sits
between them and Steam:

- **Host.** It accepts Steam connections only from members of its lobby. Each
  TCP stream of a friend becomes one TCP connection to the local server.
- **Join.** It listens on the local port. Each connection of the game becomes a
  stream to the host.
- **Stopping the server.** SIGTERM on Linux. On Windows the server runs in its
  own process group and gets Ctrl+Break (SIGBREAK). Either way it saves the
  room and stops; after 5 s it is ended.
- **Relay.** `ISteamNetworkingMessages`, addressed by Steam ID, reliable and in
  order, channel 0. Each message is `[u8 type][u32 stream id][payload]`: 1 opens
  a stream, 2 carries up to 16 KB of it, 3 closes it. When Steam is busy
  (`k_EResultLimitExceeded`) it retries for up to 3 s.
- **Steam.** `libsteam_api.so` (`steam_api64.dll`) is opened at run time and
  only its flat C API is used, with manual callback dispatch, so the helper builds without the
  Steamworks SDK. The lobby carries `mmsteamlink` = the link version; a friend
  with another version is told so. Rich presence `connect` =
  `+connect_lobby <id>` gives the Join Game button.

The design follows OOTSteamLink of Ocarina of Time Story Co-op, rewritten for
MM Online.

## Build and test

```
cmake -S steam -B steam/build && cmake --build steam/build
python3 steam/test/steam_link_test.py --case relay   # no Steam, no game
python3 steam/test/steam_link_test.py --case games   # two headless games (cage)
```

On Windows, build with `cmake -S steam -B steam/build -G Ninja` from a Visual
Studio developer prompt. On Linux, the Windows helper can be built with
`winegcc` and tested under Wine (`--wine host|friend|both`, see the test).

The tests use `test/mock_steam_api.c`, a stand-in for the Steam library that
plays two Steam users on one machine. It checks the relay, the lobby rules and
the programs, not Steam itself: a real test needs two Steam accounts.
