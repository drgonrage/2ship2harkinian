[comment]: <> (Todo: Make Light Mode Image)
[comment]: <> (Todo: Make Dark Mode Image)

# 2 Ship 2 Harkinian

## Discord

Official Discord: https://discord.com/invite/sxrPyuh697

If you're having any trouble after reading through this `README`, feel free ask for help in the 2 Ship 2 Harkinian Support text channels. Please keep in mind that we do not condone piracy.

# Quick Start

2Ship does not include any copyrighted assets.  You are required to provide a supported copy of the game.

This fork adds online co-op (MM Online), play over Steam and mouse controls. Its builds are for Windows and Linux.

### 1. Verify your ROM dump
You can verify you have dumped a supported copy of the game by using the compatibility checker at https://2ship.equipment/. If you'd prefer to manually validate your ROM dump, you can cross-reference its `sha1` hash with the hashes [here](docs/supportedHashes.json).

### 2. Download this fork from [Releases](https://github.com/drgonrage/2ship2harkinian/releases/latest)

### 3. Launch the Game!
#### Windows
* Extract the zip
* Launch `2ship.exe`

#### Linux
* Extract the zip, and place your supported copy of the game in the same folder as the appimage.
* Execute `2ship.appimage`. You may have to `chmod +x` the appimage via terminal.

The game keeps its settings, saves, logs and `mm.o2r` in the folder of `2ship.exe` or `2ship.appimage`, wherever you start it from. Set `SHIP_HOME` to a folder to use that one instead.

### 4. Play!

Congratulations, you are now sailing with 2 Ship 2 Harkinian! Have fun!

# Online Co-op (MM Online)

Play Majora's Mask together. Everyone in a room plays in the same world:

* **Players:** you see each other move, attack, change form, play instruments and talk to NPCs.
* **Enemies and bosses:** the room master runs them for everyone, and everyone can hit them.
* **The world:** switches, chests, keys, torches, blocks, owl statues, the map, cleared temples and the story.
* **Time:** the room has one clock. The Song of Time and the dawn of a new day happen for everybody.
* **Items:** the server decides which items and powers a save has, such as masks, songs, magic and upgrades. A save that joins the room gets the room's items, and loses the ones that the room does not have. What a player buys, their rupees and their ammo stay their own.
* **Saves:** each room has its own save slots. Your offline saves are not touched.

### Play over Steam
The downloads come with a Steam helper, so friends can join without opening ports.

* **Host:** keep Steam running, then run `Host over Steam` (`.bat` on Windows, `.sh` on Linux). It starts the server and the game, and makes a friends-only Steam lobby.
* **Join:** run `Join over Steam`, or right-click the host in your Steam friends list and choose **Join Game**.

Everybody plays in the host's room. Steam shows you as "playing Spacewar", Valve's free test app that the helper uses. The helper needs Valve's Steam library, and finds a copy in your installed Steam games. See [README-Steam.md](steam/README-Steam.md) for more.

### Play with your own server
1. Run `MMOnlineServer` (`MMOnlineServer.exe` on Windows) on one machine. It listens on port 21051, and shows an address that starts with `tls://`. To play without encryption, start it with `tls=0`.
2. In each game, open the menu (F1), go to **Network → MM Online**, copy the whole address to the host (on other computers with the name or IP address of the server in place of `localhost`), set the port and room, then tick **Enable MM Online**.
3. To keep your items on the server, open the chat with **Y** and type `/register`, on later visits `/login`.

Players in the same room play together. Changing the room connects the game again and goes back to the file select. See [server/README.md](server/README.md) for the server options and the details of what is shared.

Everyone needs the same build: the game, the server and the Steam helper of one release go together.

See the [MM Online roadmap](docs/MULTIPLAYER_ROADMAP.md) for recent fixes, open tests and planned features.

# Mouse Controls

Open **Enhancements → Camera** in the menu (F1):

* **Mouse Look:** aim in first person (bow, hookshot, pictograph box and so on) with the mouse, and spin the mouse for a quickspin attack. With **Free Look** on, the mouse also turns the camera.

Press F2 to turn Mouse Look on or off while you play. While it is on, the game hides the cursor and keeps the mouse until the menu opens. It is off by default.

# Configuration

### Default keyboard configuration
| N64 | A | B | Z | Start | Analog stick | C buttons | D-Pad |
| - | - | - | - | - | - | - | - |
| Keyboard | X | C | Z | Space | WASD | Arrow keys | TFGH |

### Other shortcuts
| Keys | Action |
| - | - |
| F1 | Toggle menubar |
| F11 | Fullscreen |
| Tab | Toggle Alternate assets |
| P | Show the players in the room and their pings (MM Online, the key can be changed) |
| F2 | Turn Mouse Look on or off |
| Ctrl+R | Reset |

### Graphics Backends
Currently, there are two rendering APIs supported on Windows and Linux: DirectX 11 (Windows) and OpenGL (both). You can change which API to use in the `Settings` menu of the menubar, which requires a restart.

If you're having an issue with crashing, you can also change the API manually in the `2ship2harkinian.json` file by finding the `"Backend": {` section and updating the backend ID and name. Be sure to use one of the valid values:

- `0` = DirectX 11 (default on Windows)
- `1` = OpenGL

# Custom Assets

Custom assets are packed in `.o2r` or `.otr` files. To use custom assets, place them in the `mods` folder.

If you're interested in creating and/or packing your own custom asset `.o2r`/`.otr` files, check out the following tools:
* [**retro - OTR and O2R generator**](https://github.com/HarbourMasters/retro/releases/latest)
* [**fast64 - Blender plugin**](https://github.com/HarbourMasters/fast64)

# Building

These steps build the game, the MM Online server and the Steam helper. The full building instructions, with the packages for each Linux distribution, are in [docs/BUILDING.md](docs/BUILDING.md).

### Linux
Install the dependencies first. On Debian or Ubuntu:
```bash
sudo apt-get install gcc g++ git cmake ninja-build lsb-release libsdl2-dev libpng-dev libsdl2-net-dev libzip-dev zipcmp zipmerge ziptool nlohmann-json3-dev libtinyxml2-dev libspdlog-dev libopengl-dev libopus-dev libopusfile-dev libogg-dev libvorbis-dev zlib1g-dev
```
On Arch:
```bash
sudo pacman -S gcc git cmake ninja lsb-release sdl2 libpng libzip nlohmann-json tinyxml2 spdlog sdl2_net libogg libvorbis opus opusfile zlib
```
Then build:
```bash
# Clone the repo with its submodules
git clone --recursive https://github.com/drgonrage/2ship2harkinian.git
cd 2ship2harkinian

# The game
cmake -S . -B build -GNinja -DCMAKE_BUILD_TYPE:STRING=Release
cmake --build build --target Generate2ShipOtr
cmake --build build

# The MM Online server
cmake -S server -B server/build -DCMAKE_BUILD_TYPE=Release
cmake --build server/build

# The Steam helper
cmake -S steam -B steam/build -DCMAKE_BUILD_TYPE=Release
cmake --build steam/build --target MMSteamLink
```
The game is `build/mm/2s2h.elf`, the server `server/build/MMOnlineServer` and the helper `steam/build/MMSteamLink`. To make the appimage, run `cpack -G External` in the `build` folder.

### Windows
You need Visual Studio 2022 with **Desktop development with C++** (the v143 tools and a Windows SDK), Python 3, Git and CMake. See [docs/BUILDING.md](docs/BUILDING.md) for the details. Then, in PowerShell:
```powershell
# Clone the repo with its submodules
git clone --recursive https://github.com/drgonrage/2ship2harkinian.git
cd 2ship2harkinian

# The game
cmake -S . -B build/x64 -G "Visual Studio 17 2022" -T v143 -A x64
cmake --build build/x64 --target Generate2ShipOtr
cmake --build build/x64 --config Release
```
Build the server and the Steam helper from a **Developer PowerShell for VS 2022**, which has Ninja:
```powershell
# The MM Online server
cmake -S server -B server/build -G Ninja -DCMAKE_BUILD_TYPE=Release -DMMONLINE_PORTABLE=ON
cmake --build server/build

# The Steam helper
cmake -S steam -B steam/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build steam/build --target MMSteamLink
```
The game is `build/x64/mm/Release/2ship.exe`. The server build downloads zlib by itself. To make the zip, run `cpack -G ZIP` in `build/x64`.

### Your game data
The first time the game starts, it asks for your supported copy of the game and makes `mm.o2r` from it. That file holds the game's assets, so never share it or add it to the repository: `.gitignore` already keeps every `.o2r` file out.

### Using the Steam helper with your build
Put `MMSteamLink`, `MMOnlineServer`, the `Host over Steam` and `Join over Steam` scripts from the `steam` folder and a `steam_appid.txt` that contains `480` next to the game, as the downloads have them. See [README-Steam.md](steam/README-Steam.md).

# Nightly Builds
Every push to `main` builds Windows and Linux downloads. You can find them on the [Actions page](https://github.com/drgonrage/2ship2harkinian/actions/workflows/main.yml) (you need to be signed in to GitHub to download them). Keep in mind that these are for playtesting only, and you will likely encounter bugs and possibly crashes.

<a href="https://github.com/Kenix3/libultraship/">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="./docs/poweredbylus.darkmode.png">
    <img alt="Powered by libultraship" src="./docs/poweredbylus.lightmode.png">
  </picture>
</a>

