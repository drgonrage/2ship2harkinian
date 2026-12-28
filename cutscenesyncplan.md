# Plan: one system for shared cutscenes

Status: the system is built (`SceneSync.cpp`, see [Shared scenes](server/README.md#shared-scenes)). The robbery in
North Clock Town is the first scene that uses it. The other scenes come one by one.

## The problem

Three pieces take part in a cutscene, and none of them knows about the others:

| Piece | What it does | Where |
| --- | --- | --- |
| Joining | Players within 1000 units start the same cutscene | `JoinCutscene`, `UpdateRemoteCutscene` in `Packets.cpp` |
| Shared dialogue | Shows the text box of another player | `RemoteText.h`, `Message_CaptureText` in `z_message.c` |
| Character sync | One game runs the characters, the others follow | `UpdateActorAuthority`, `YieldsToOwnPlayer` in `Packets.cpp` |

Nothing keeps the players on the same step. When a scene has its own dialogue in every game, each A press only
moves the copy of that player. The others then snap to the game that runs the characters.

## The idea: a shared scene

The players in a cutscene form a group with one leader. Every game still plays the scene itself.

1. **Only the leader turns the texts.** Each press and each answer goes to the others as a numbered step, for
   example "text 2 is over, the answer was Yes".
2. **The others follow the steps in order.** Who was away for a moment catches up.
3. **The characters of the scene run in each game until it ends.** Then they follow the usual game again.
4. **Nobody gets stuck.** See the rules below.
5. **Everybody gets the flags and the rewards**, because every game plays the scene.

### Rules for the leader

These are the ones of the robbery.

| Case | What happens |
| --- | --- |
| Start | The lowest player id in the scene leads |
| The leader leaves or disconnects | The next lowest id leads |
| The leader sends nothing for 3 seconds | The others can go on. The leader catches up afterwards |
| A text stands for 15 seconds | Everybody can turn it |
| No server | Everybody turns their own texts |
| A player comes in late | They do not hold up the others, and nobody waits for them |

## Where it hooks in

- `Message_ShouldAdvance` and `Message_ShouldAdvanceSilent` in `z_message.c`. 115 actors call the first one, in
  392 places. Both end in the hook `VB_MSG_ADVANCE`, so most actors need no code of their own.
- A step names the text and its page, and for a question also the answer (`choiceIndex`). The answer has to be
  set before the actor hears that the text is over.
- The steps go in `PLAYER_UPDATE`, as an optional field. That needs no new protocol version.
- `MMOnline_TakeOverCutscene` and `YieldsToOwnPlayer` get one question to ask: is this character in a shared scene?

## What stays personal

Shops, signs, the bank and games. A talk that a player starts is one talk, also when two players start it at the
same time: the answer of the leader counts for both. See "Shared scenes" in [server/README.md](server/README.md).

## What it does not solve

- Boss intros and other scenes that an actor runs with its own code (`Cutscene_StartManual`)
- Minigames
- Scenes that hang on the exact time, like the start of the robbery at 0:20. The clocks of two games are a
  little apart, so each such scene needs its own start in both games. The robbery has one (`StartsHere`).
- Rewards that a player reads alone, like the message of a new mask. They are not steps.

## Risks

- **A personal talk counts as shared.** The A button of that player would not work. So the system starts with a
  list of tested scenes, and is not on everywhere at once.
- **Options that skip parts of the story.** Two players can have different ones, so a step can be missing in one
  game. A later step also ends the earlier ones. Test every scene with "Skip Story Cutscenes" on and off.
  This goes away when the room sets these options, see "Room settings" in
  [docs/MULTIPLAYER_TODO.md](docs/MULTIPLAYER_TODO.md).
- **A different text in each game.** Story items and flags are shared, also the Bombers' Notebook, so these texts
  are the same. But some characters say something else to a Goron or to somebody with a certain mask, and each
  player has their own form and mask. A step only counts for the same text. If the texts differ, that player
  turns their own.

## Steps

- [x] **1. The shared scene.** The robbery uses it, and the lady of the Bomb Shop has no code of her own for it any
      more. The hits on Sakon and the end of the chase stay in `RobberySync.cpp`. `--case robbery` and `--case texts` test it.
- [x] **2. A test for any scene.** `--case scenes` plays a scene in two games. One player turns every text at once,
      the other one reads slowly. It reports where the texts, the characters or the flags drift apart, and who does
      not get free. The scenes are in the table `SCENES` of `server/test/scene_drift.py`. It also plays the robbery
      without the shared scene, and has to find the drift there.
- [x] **3. Anju and Kafei.** The scene where Kafei shows who he is and the reunion are shared scenes now. The other
      steps are talks of one player and were in step. See [KafeiQuest.md](KafeiQuest.md). Fixed for all cutscenes: one
      that was joined could play a second time, and in a later cycle nobody joined one that they knew.
- [ ] **4. The rest of Clock Town.** Kamaro, the mayor, the Bombers, Madame Aroma, the priority mail, the stray
      fairy and the business scrub.
- [ ] **5. Everything else**, area by area. Add each scene to the list when its test passes. Done: Romani's thanks
      after the defense of the ranch.

Also to test: three or more players, and a slow connection.
