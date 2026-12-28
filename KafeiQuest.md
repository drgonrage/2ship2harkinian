# The Anju and Kafei quest in co-op

State on 2026-12-28: every step that was tested works. Most of it was already synced. What broke was
mainly Sakon's Hideout, plus one crash.

- Every player needs a build with these changes. The server did not change.
- The tests ran two hidden games on one computer. A script moved the players around and set some of the
  earlier quest progress. Nobody has played the quest through with real controllers yet.

## Step by step

| Step | When | Result |
|---|---|---|
| Midnight meeting, letter to Kafei | Night 1, from 0:00 | Already worked. Both players get the letter |
| Laundry Pool bell, the postman hands over the letter | Day 2 | Already worked, in step |
| Meeting Kafei, his face reveal, the pendant | Day 2, from 16:10 | **Could crash, fixed** |
| Giving Anju the pendant | Tested on day 2, 18:00 | Already worked for both |
| Keaton Mask and priority mail | Day 3, back room of the Curiosity Shop | Already worked. Both players get them |
| The door of the hideout in Ikana | Day 3, 19:00 to 19:30 | **Fixed** |
| Inside the hideout | Day 3 | **Mostly fixed or new** |
| Kafei's run through East Clock Town | Night 3, 4:00 | Already worked, in step |
| Reunion, Couple's Mask | Night 3, tested at 4:30 | Already worked. Both see it and get the mask |

## What was fixed

| Problem | Now | Code |
|---|---|---|
| **Crash** in the back room of the Curiosity Shop when Kafei arrives at 16:10: a division by zero, in 4 of 7 runs. It can look like a freeze | None in 7 runs | `waypointRemainingTime` in `z_en_test3.c` |
| **Door in Ikana:** a player who arrived or left could close it for everyone | Stays open until 19:30 while another player is in the canyon or inside | `z_bg_iknv_obj.c`, `MMOnline_IsHideoutInUse` |
| **Sun's Mask:** every game had its own conveyor belt | One belt for all. You win or lose together | `ObjNozoki_ShareBelt` and `ObjNozoki_FollowBelt` in `z_obj_nozoki.c` |
| **Joining late** | You skip the opening and go on where the others are | `MMOnline_JoinHideout` |
| **Falling behind:** a door shuts between the players | You move up at the next change between Link and Kafei | `MMOnline_CatchUpInHideout` |
| **Control:** one player was Kafei while the other was still Link | A game that is wrong for 2.5 seconds corrects itself | `MMOnline_IsHideoutControlWrong` |
| **Looks:** a player who plays Kafei looked like Link | Looks like Kafei to the others | `HideoutSync::DrawKafei` |
| **Clock:** it ran on in the hideout | Stands still, as in the original, unless someone outside keeps it running | `paused` of `TIME_STATE` in `Packets.cpp` |
| **Second visit** in one session began with the old belt position, also offline | Starts clean | Init of the mask in `z_obj_nozoki.c` |
| **Kafei's face reveal and the reunion:** every player turned the texts alone, up to 30 seconds apart | One player turns them for all | `SCENES` in `SceneSync.cpp` |
| **The reunion played twice** for a player whose clock was behind | Once | `MMOnline_HasJustJoinedCutscene` |
| **The reunion with skipped cutscenes:** only one player saw it. Everybody got the mask | Everybody sees it | `MMOnline_MissedReunion` |
| **Later cycles:** a player did not join a cutscene again that they had seen in an earlier one | They join it again | `SeenCutscenes` in `Packets.cpp` |

The other `MMOnline_*` functions are in `mm/2s2h/Network/MMOnline/HideoutSync.cpp`. The rules are in
[server/README.md](server/README.md#sakons-hideout).

## Not tested

Look here first when something does not work.

- Getting the room key from Anju on day 1.
- Posting the letter in a mailbox, and Kafei at the mailbox early on day 1.
- Delivering the priority mail, to the postman or to Madame Aroma.
- Three or more players in the hideout.
- The player whose game runs the belt leaves or loses the connection in the middle of the hideout. The
  next lowest id should take over after 1.5 seconds.
- Whether the bell can be rung again after a second ring. The second ring itself worked.

## Not a bug

- When Sakon sees one player outside, the door stays shut for everybody, as in the original.
- Only one game runs the belt. With a bad connection the mask can move unevenly for the others.
- The mask can be lost for you while you do well, because the result is shared.

## When something goes wrong

| What you see | Where to look |
|---|---|
| A game stops or closes at 16:10 in the shop | `EnTest3` paths in `z_en_test3.c`. Look for a crash report in the log |
| The door in Ikana is shut for one player | `z_bg_iknv_obj.c`. `WEEKEVENTREG_51_10` is set while the door is open |
| The mask is at different places, or only one player wins | `FindLeader` and `FollowedClient` in `HideoutSync.cpp` |
| One player is Link and the other Kafei for longer than 3 seconds | `MMOnline_IsHideoutControlWrong`, and the doors in `z_obj_nozoki.c` |
| Somebody is stuck behind a shut door | `MMOnline_CatchUpInHideout`, `DOOR_ROWS` |
| A late player sees the opening, or stands still | `MMOnline_JoinHideout`, and phase 0 in `EnTest3_HandleSchedule_SakonHideout` |
| An item or a step reaches only one player | `HANDOVER_EVENTS` and `TRADE_SLOTS` in `WorldSync.cpp` |
| Kafei does not come to the inn | `WEEKEVENTREG_ESCAPED_SAKONS_HIDEOUT` must be set and `WEEKEVENTREG_90_02` (mask lost) clear |

Write down the day and time in the game, who joined the server first, and who was in the room. Keep the log
of **every** player, from the `logs` folder of the game. Useful lines:

```text
[MMOnline] Joined client <id> in Sakon's Hideout, belt at <distance>
[MMOnline] The others play Kafei in the hideout      (this game corrected who is in control)
[MMOnline] Link moved up to the others in the hideout
```

For more detail, set `DebugQuestTest` to 1 under `gMMOnline` in the config file before you start the game. It
then logs the quest twice a second (`Quest state {...}`): scene, time, cutscene, text, flags and actors. In
`flags`, 32 means the mask is lost and 64 that it is saved. Turn it off afterwards.

## The test

```sh
python3 server/test/mmo_proxy_test.py --case kafei --headless
```

It plays the hideout three times at once, in about two minutes: together to the end, with a player who comes in later,
and with a lost mask. `--scene together`, `--scene late` or `--scene lost` runs one of them. It covers only
the hideout. `--case scenes --scene kafei` plays the other steps and reports where the two games drift apart. It passed all 33 checks on this build.

The cases `clock`, `ride`, `environment`, `obstacles` and `dawns` still passed too. Offline, the hideout was
checked up to the first door that waits for the enemies.

## Side questions

- **Loading screens in Clock Town:** shorter fades are easy. One seamless town would be a very big job.
- **Crosshair:** the bow has one under Enhancements → Gameplay → Accessibility → Bow Reticle, off by
  default. The hookshot always shows its red dot.
