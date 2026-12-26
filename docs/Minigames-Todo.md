# Multiplayer minigames

Ideas for minigames that players could play together or against each other. Nothing on the open lists has been started. The [remaining work checklist](MULTIPLAYER_TODO.md) tracks everything else.

"Today" comes from reading the code and the [server notes](../server/README.md), not from tests with two clients. Sizes are rough guesses:

- **Small** — Mostly shares a score or a start signal.
- **Medium** — One game has to run the shared parts and send the result.
- **Large** — Needs new rules, or many moving objects that must match on every screen.

## Shared groundwork

Most entries need the same three things, so build them once with the first minigame.

- [ ] **Entry window** — The first player to pay opens it. Others nearby can join, and the game starts early when everybody has. Players who do not join carry on as they do now. The confirmation for [Epona practice](../server/README.md#romani-ranch) is a starting point.
- [ ] **Shared result** — One game keeps the time, the scores and the finishing order. Another takes over if that player disconnects.
- [ ] **Scoreboard** — Show the names, scores and places of everybody who takes part.

## Races

- [ ] **Doggy Racetrack** (medium) — Each player picks a different dog, bets and races against the others.
  - Today: a race only starts for the player who bets. Each game decides the finishing order and the condition of the dogs by itself.
  - One game runs all 14 dogs and sends out the finishing order and the dogs' conditions.
  - Give every entrant's dog the higher top speed that only the player's own dog has now (7.5 instead of 7.0). Mark each entrant's dog.
  - Proposed rules: a 30-second entry window, and Mamamu Yan's normal payouts. Turn off "Always Win Doggy Race" for shared races. A pot for the winner could come later.
  - Check leaving during a race, a disconnect of the player who runs it, and the clock, which moves during races.
  - Code: `z_en_aob_01.c`, `z_en_racedog.c`.
- [ ] **Goron Racetrack** (large) — Goron players race each other and the other Gorons.
  - Today: each player enters alone, because the scene changes of this track are not shared.
  - Needs a shared countdown, laps and finishing order, the same racers on every screen, and a rule for bumping into another player.
  - Code: `z_en_rg.c`, `z_en_go.c`.
- [ ] **Gorman horse race** (large) — Players on Epona race each other and the Gorman brothers.
  - Today: the state of the race stays with each player. Remote players on Epona are already drawn.
  - Needs a shared start, checkpoints and finishing order, and the same brothers on every screen.
  - Code: `z_en_in.c`, `z_en_horse_game_check.c`.
- [ ] **Beaver race** (medium) — Zora players race through the rings, or share them as a team.
  - Today: the result of the quest is shared. The rings are not synced.
  - Versus: each player has their own rings and the best time wins. Team: a ring counts for everybody, with more rings or less time.
  - Code: `z_en_az.c`, `z_en_twig.c`.

## Shooting and score games

- [ ] **Town Shooting Gallery** (medium) — Shoot at the same Octoroks. Play for the highest score, or for a team score.
  - Today: each player has their own game and score. The targets are not synced.
  - Needs the same waves for everybody, one owner for each hit, and room for several players at the counter.
  - Code: `z_en_syateki_man.c`, `z_en_syateki_okuta.c`.
- [ ] **Swamp Shooting Gallery** (medium) — The same rules with Deku Scrubs, Guays and Wolfos. Do it after the town gallery, since both use the same owner actor.
  - Code: `z_en_syateki_man.c`, `z_en_syateki_dekunuts.c`, `z_en_syateki_crow.c`, `z_en_syateki_wf.c`.
- [ ] **Koume's boat archery** (medium) — Several archers on one boat, with a shared score.
  - Today: the boat runs for its own passenger. The others only see where it is.
  - Needs more than one passenger and shared targets. Decide whether hits on Koume count for the whole team.
  - Code: `z_en_tru_mt.c`, `z_en_jc_mato.c`, `z_bg_ingate.c`.
- [ ] **Honey & Darling's Shop** (medium) — Clear the targets as a team before the 60 seconds are over.
  - Today: each player has their own game. The targets and baskets are not synced.
  - Needs a shared platform, targets and timer. The game changes each day, so start with one day.
  - Code: `z_en_fu.c`, `z_en_fu_mato.c`, `z_en_fu_kago.c`.
- [ ] **Swordsman's School** (small) — Take the same course side by side and compare scores out of 30.
  - Today: the state of the game stays with each player.
  - Start both courses together and share only the scores. Each player keeps their own logs.
  - Code: `z_en_kendo_js.c`.

## Jumping, timing and puzzles

- [ ] **Deku Scrub Playground** (medium) — Deku players collect the six rupees as a team, or fight over them.
  - Today: the rupees are not synced.
  - Needs shared rupees, the same movement of the platforms and one timer.
  - Code: `z_en_lift_nuts.c`, `z_en_gamelupy.c`.
- [ ] **Fisherman's jumping game** (medium) — Jump to the lit island first, or reach 20 jumps together.
  - Today: each player has their own game and score.
  - Needs the same lit island for everybody and one owner for each point.
  - Code: `z_en_jgame_tsn.c`.
- [ ] **Postman's counting game** (small) — Everybody stops the hidden clock at 10 seconds. The closest wins.
  - Each player keeps their own timer, so only the start and the results are shared. Lag does not affect the times.
  - Code: `z_en_mm3.c`.
- [ ] **Treasure Chest Shop** (medium) — Race through the same maze to the chest.
  - Today: each game draws its own random maze.
  - Needs the same maze for everybody and a rule for the prize, which depends on the player's form.
  - Code: `z_en_takaraya.c`.

## Fights and escort

- [ ] **Ghost Hut** (medium) — Fight the four Poe sisters together within three minutes.
  - Today: the owner runs the game separately for each player.
  - Needs one start and one timer. The sisters already sync like other enemies.
  - Code: `z_en_gb2.c`.
- [ ] **Cremia's milk run** (large) — Ride on one cart and defend the milk together.
  - Today: players nearby start the ride together, but each has their own cart and the others are hidden.
  - Needs seats for several archers, the same attackers on every screen and shared damage to the milk.
- [ ] **Dampé's digging** (medium) — Help Dampé find the flames, then fight the Big Poe together.
  - Today: the fires that Dampé digs up stay with each player. The Big Poe fight is synced.
  - Decide who Dampé follows, and share the places that he has dug.
  - Code: `z_en_tk.c`, `z_en_bigpo.c`.

## Already shared

These need playtests rather than new work.

- **Epona practice** — Two riders practiced together and shared the balloon score. Players could later get separate scores.
- **Romani Ranch invasion** — Both players fight the same aliens on one clock.
- **Bombers' hide and seek** — The room shares the caught Bombers.
- **Captain Keeta's race** — Players nearby join it.

## Suggested order

1. **Postman's counting game**, to build the entry window and the scoreboard on something small.
2. **Doggy Racetrack**, to add one game that runs the race and sends the result.
3. **Ghost Hut** and **Town Shooting Gallery**, the first team game and the first shared targets.
4. **Goron Racetrack** and **Gorman horse race**, once the shared result has held up in the dog race.
