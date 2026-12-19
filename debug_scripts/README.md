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

With `--auto` there are also three places that test a conversation next to
a cutscene, in the Stock Pot Inn:
- `talk-cutscene`: Alpha talks to Gorman. 5 s later Beta starts a camera
  cutscene next to Alpha (`gMMOnline.DebugTalkTest`). Alpha must stay in the
  conversation and must not be pulled into the cutscene.
- `talk-cutscene-follower`: the same with the roles swapped. The talker then
  follows the NPCs of the other player instead of running them.
- `cutscene-control`: nobody talks, and the other player must join the
  cutscene. It shows that the two tests above can fail.

`story` tests the shared story, owl statues and map (`gMMOnline.DebugStoryTest`),
with a new save for each player. Alpha sets a cleared temple, an owl statue, a
Tingle map and a temple floor alone. Beta comes in 15 s later and must get them
from the server. Then Alpha sets a second temple, owl and cloud, which Beta must
get at once. Alpha's swordsman game and first view of Snowhead must stay Alpha's.
Before it joins, Beta writes some progress of its own into its save: a cleared
Great Bay Temple, an owl statue, a chest and its first view of Woodfall. The
room's save must take away all but the first view. Both must end up with the
room's Bombers' code and lottery numbers.

`room-items` and `room-items-skip` test that the server decides the items of a
save. With bit 8 of `gMMOnline.DebugStoryTest` a save gets the items of a skipped
first cycle (magic, Ocarina, Deku Mask, Song of Time and of Healing) before it
joins. In `room-items` Alpha starts the room without them and Beta, who has them,
must lose them. In `room-items-skip` Alpha starts the room with them and Beta must
get them.

`bombers` tests the shared game of the Bombers (bit 16 of
`gMMOnline.DebugStoryTest`). Alpha starts it and catches Bombers 1 and 3, as the
game does. Beta must have the game started, the same Bombers caught and a count
of 2.

`bombers-moves` tests that the Bombers move as in the game of the room master
(bit 64 of `gMMOnline.DebugStoryTest`). Both players go next to Jim in North
Clock Town, and Jim must stand in the same place in both games.

`cremia-ride` and `cremia-ride-far` test a quest in progress (bit 32 of
`gMMOnline.DebugStoryTest`). Alpha starts the ride with Cremia as her cart does.
Beta, next to Alpha, must go to the cart at the ranch too. Across the Goht arena it
must stay where it is, without the ride flag.

`mayor`, `mayor-mutoh`, `mayor-both` and `mayor-late` test the mayor's meeting
with Mutoh and Viscen on the third day (`gMMOnline.DebugTalkTest` 4, 8 and 16): a
player who is not the room master holds it, it starts with Mutoh, both hold it at
once, and Beta starts it with Mutoh while Alpha is in it. Each meeting must end.

`heart-reset` tests a reset (Ctrl+R) after a pickup (`gMMOnline.DebugStoryTest`
512): Alpha takes a Piece of Heart, resets the game, and must have it again after
the save loads.

`time-songs-both` tests the end of the first cycle on the roof of the Clock Tower,
where every player holds the ocarina. Alpha plays the Song of Time (bits 8 and 1
of `gMMOnline.DebugSongTest`), and Beta plays it too before the prompt of Alpha's
vote opens (bit 16). Beta's prompt must answer that vote: both go back to the
first day, and neither alone.

`time-songs` tests the songs of time online (`gMMOnline.DebugSongTest`). The
room clock starts at 9:00 on day 1. Alpha plays the Song of Double Time twice,
the Inverted Song of Time twice and the Song of Time, 20 s apart, and both games
say yes to each. Both must reach the night of day 1, the dawn of day 2, the slow
clock (a third of the speed), the normal clock, and the dawn of day 1 in South
Clock Town, and end on the same clock.

`file-select` boots both games to the file select, each with an offline save in
slot 1. Online, the file select must read the room's slots in
`saves/online/<id>/`, the same for both players, and the offline save must stay
as it was.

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
