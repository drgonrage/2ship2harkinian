# NPC encounters in multiplayer

NPC scenes that start when a player enters an area or walks up to somebody, and what each player sees of them. Area intros that play for everybody are not here.

Entrances are written as in the code: `NORTH_CLOCK_TOWN, 7` is `ENTRANCE(NORTH_CLOCK_TOWN, 7)`. The triggers come from the actor's own code.

"Tested" says how it was checked:

- **Two games** — Seen with two clients in the area.
- **Code** — Only read in the code.

## Only there for one entrance

The game places these NPCs only for a player who came in a certain way. The other players in the room now see a copy of the NPC, but can't talk to it, unless noted. It is gone when the original goes.

| Encounter | Actor | Where | Trigger | What the others get | Tested |
| --- | --- | --- | --- | --- | --- |
| Bomb Shop Lady after the robbery | `EN_BABA` | North Clock Town | `NORTH_CLOCK_TOWN, 7`, once (`81_02`) | See her until she leaves. One player turns her texts for all | Two games |
| Romani's reward | `EN_INVADEPOH` | Romani Ranch | `ROMANI_RANCH, 6`, after the alien night | See her | Two games |
| Healed Sharp | `EN_PO_COMPOSER` | His cave in Ikana Canyon | `IKANA_CANYON, 10`, after his cutscene | See him when they are in the same room | Two games |
| Beaver brothers, race | `EN_AZ` | Waterfall Rapids | `WATERFALL_RAPIDS, 1` | See the race. The same brother doesn't wait at the start meanwhile, so nobody else can talk to him | Two games |
| Beaver brothers, after the race | `EN_AZ` | Waterfall Rapids | `WATERFALL_RAPIDS, 2` | See them | Two games |
| Racing Gorons | `EN_RG` | Goron Racetrack | `GORON_RACETRACK, 1` | See the race | Two games |
| Cheering Gorons | `EN_GO` | Goron Racetrack | `GORON_RACETRACK, 1` | See them. A racer doesn't see the Gorons stretching at the start | Two games |
| Bombers' leader | `EN_BOM_BOWL_MAN` | East Clock Town | `EAST_CLOCK_TOWN, 2`, before the player has the Bombers' Notebook | See him | Two games |

## Depends on what the room has already done

| Encounter | Actor | Where | Trigger | What the others get | Tested |
| --- | --- | --- | --- | --- | --- |
| Pamela comes out or runs home | `EN_PAMERA` | Ikana Canyon, Music Box House | Spring restored, before Stone Tower Temple is cleared. `59_01`, `61_04` and `IKANA_CANYON, 2` choose the part | The same Pamela for everybody | Two games |
| Sakon robs the Bomb Shop Lady | `EN_SUTTARI`, `EN_BABA` | North Clock Town, first night | Until the robbery was seen (`58_40`) or 0:20 | The same robbery, also for a player who comes in late. One player turns the texts for all ([rules](../server/README.md#the-robbery-in-north-clock-town)), they chase the same Sakon, and the hit of any player counts | Two games |
| Kotake outside the potion shop | `EN_TRT2` | Southern Swamp, day 2 | Until she was seen (`15_80`) | The same Kotake, also for a player who comes in late | Two games |
| Injured Koume | `EN_TRU` | Woods of Mystery | See [Koume](#koume) | See [Koume](#koume) | See [Koume](#koume) |

## Koume

She lies hurt in the Woods of Mystery (`EN_TRU`) until a player gives her a potion. The woods have one entrance, so the game places her for every player.

| Day | Room | Position |
| --- | --- | --- |
| 1 | 7 | -1762, 0, -1 |
| 2 | 3 | -882, 0, 879 |
| 3 | 5 | -882, 0, -881 |

| Step | What happens | Event flag |
| --- | --- | --- |
| 1 | She calls out to the first player who comes closer than 140 units, and asks for help | `TALKED_KOUME_INJURED` (`16_10`) |
| 2 | Kotake, in the potion shop or in the woods, gives a player the red potion for her | `RECEIVED_RED_POTION_FOR_KOUME` (`84_40`) |
| 3 | A player gives her a red or blue potion. The server writes down who it was | |
| 4 | She gets up in a flash and flies away | `SAVED_KOUME` (`12_08`) |
| 5 | She is back at the boat house (`EN_DNH`), and the boat cruise opens | |

The player who talks to her keeps the talk and the cutscene. The others see her lie there, get up and fly away, and can walk around meanwhile. Tested with two games on day 1, with a potion set by the test instead of one from a bottle.

The record is in the server's state file, under `rooms`, then the name of the room, `world` and `koumeSavers`. It has one entry for each three-day cycle, up to 50. The server also writes a line to its log.

| Field | Meaning |
| --- | --- |
| `name`, `profile`, `clientId` | The player |
| `cycle`, `day`, `time` | When it was |
| `gavePotion` | `false` when the player's game is too old to report the potion. The entry then names the player whose game sent the event flag first, who may not be the one who saved her |

## Speaks first after a minigame or a scene

The NPC belongs to the player who came back until the talk is over. The others see its pose and can talk to it afterwards.

| Encounter | Actor | Where | Trigger | Tested |
| --- | --- | --- | --- | --- |
| Koume after the boat cruise | `EN_DNH` | Tourist Information | `TOURIST_INFORMATION, 1` | Two games |
| Swamp guide | `EN_SHN` | Tourist Information | `TOURIST_INFORMATION, 2` | Two games |
| Shikashi after the telescope | `EN_BJI_01` | Astral Observatory | `ASTRAL_OBSERVATORY, 2` | Two games, the other player in the first room |
| Treasure Chest Shop Girl | `EN_TAKARAYA` | Treasure Chest Shop | `TREASURE_CHEST_SHOP, 1` | Two games |
| Fisherman after the jumping game | `EN_JGAME_TSN` | Great Bay Coast | `GREAT_BAY_COAST, 13`, once Great Bay Temple is cleared | Two games |
| Grog | `EN_HS` | Cucco Shack | Second spawn point of the scene (`curSpawn == 1`) | Two games |
| Happy Mask Salesman | `EN_OSN` | Clock Tower | `CLOCK_TOWER_INTERIOR, 2`, `3` and `6` | Two games, only `2` |

## Speaks first when a player comes close

The player who walks up gets the talk. The others see the NPC's pose and get their own talk when they come close, as long as the story still has it.

| Encounter | Actor | Where | Trigger | Tested |
| --- | --- | --- | --- | --- |
| Hungry Goron (Don Gero's Mask) | `EN_GEG` | Mountain Village | Closer than 300 units, first talk only (`35_40`) | Two games |
| Spirit House Owner | `EN_GB2` | Spirit House | Closer than 300 units, after the fight (`GHOST_HUT, 2`) | Two games |
| Kaepora Gaebora | `EN_OWL` | Several areas | Closer than 200 units in most places | Code |
| Goron Graveyard Gorons | `EN_GO` | Goron Graveyard | The gravemaker, for a player in Goron form in front of him, and the thawed Goron. Until they were spoken to | Code |

## Have their own multiplayer rules

| Encounter | Actor | Where | Rules |
| --- | --- | --- | --- |
| Romani's practice | `EN_MA4` | Romani Ranch | [Romani Ranch](../server/README.md#romani-ranch) |
| Cremia's cart ride | `OBJ_UM` | Romani Ranch, Milk Road, Gorman Track | [Cremia's ride](../server/README.md#cremias-ride) |
| Sakon's Hideout | `EN_TEST3`, `OBJ_NOZOKI`, `BG_IKNV_OBJ` | Ikana Canyon, third night | [Sakon's Hideout](../server/README.md#sakons-hideout) |
| Bombers' hide-and-seek | `EN_BOMBERS` | Clock Town | [The room is the save](../server/README.md#the-room-is-the-save) |

## Where the code is

- `mm/2s2h/Network/MMOnline/Packets.cpp`: `IsArrival` lists the NPCs of the first table, and `SpeaksOnArrival` the ones that speak after a minigame.
- `MMOnline_IsActiveForOthers` keeps an NPC for a late player while somebody else still has it.
- The [actor list](MULTIPLAYER_ACTORS.md) says what is synced for each actor.
