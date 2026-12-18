# MM Online debug scripts

## boss_test.py

Starts a local MM Online server and two to four game clients. Every client
starts in the same fight, with a complete debug save, infinite health and
infinite magic. Each client gets its own save folder, so your own config and
saves are never touched.

Build first:

    cmake --build build -j$(nproc)
    cmake --build server/build

### Play it yourself

    python3 debug_scripts/boss_test.py goht
    python3 debug_scripts/boss_test.py majora --players 3

Places: `goht`, `gyorg`, `twinmold`, `majora`, `biobaba` (the grotto with the
Bio Deku Babas), `odolwa` (the boss that was synced before, to compare),
`inn` (Stock Pot Inn, doors with a knob) and `woodfall` (Woodfall Temple,
sliding doors).

Each window is one player. The second one starts 12 s after the first
(`--start-delay`), like a player who joins a fight that already runs. Close
all windows when you are done. The script then prints, for each player, the
boss stage changes, hits, deaths and doors from the game logs. Everything
stays in `debug_scripts/runs/<time>-<place>/`:
- `alpha_game.log`, `beta_game.log`: the full game logs
- `server.log`
- `alpha/`, `beta/`: the save folders

### Let the game play the fight

    python3 debug_scripts/boss_test.py all --auto --headless --mute
    python3 debug_scripts/boss_test.py twinmold --auto --inspect

`--auto` sets the `gMMOnline.DebugBossTest` CVar:
- Player 1 skips an intro that waits for another player for more than 6 s.
- Player 2 takes 10 health off the nearest boss every 4 s.
- In the grotto, both players knock off the head of the nearest Bio Deku Baba.

The script then checks the logs and prints PASS or FAIL for each check:
- someone followed the room master
- the boss is there on every machine
- the fight ran on every machine
- every part of the boss died on every machine
- no game crashed

`--headless` draws the games on invisible screens (it needs `cage`), so no
window opens on your desktop.

`--inspect` sends the clients through a relay in the script. The relay counts
every message as it is on the wire and as JSON. It fails the run if any
message other than the handshake went out uncompressed.

### What --auto cannot test

- What you see: animations, effects, camera, sound.
- The giant Twinmold arena with the Giant's Mask. The packets convert the
  positions, but only a player with the mask can enter it.
- Doors. A door needs a player who walks through it; use `inn` or `woodfall`
  and watch the other window.

Keep `gMMOnline.DebugBossTest` at 0 in a normal config. The scripts set it
only in their own save folders.
