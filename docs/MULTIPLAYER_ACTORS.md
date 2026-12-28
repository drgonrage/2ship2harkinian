# Actors in multiplayer

331 of the 574 actors have some sync. This list was made from the code on 2026-12-28.
It groups actors by the category they spawn with. An actor can have more than one variant,
and the sync can cover only some of them.
See the [sync exceptions](../server/README.md#sync-exceptions) for what stays with each player.

- **Position, animation and behaviour**: the others also run the same action, with its timers.
- **Position and animation**: the others only see where it is and what it does.

## Bosses and minibosses (28)

The room master runs the fight. Every game plays the cutscenes with its own copy.

| Actor | Id | What is shared |
| --- | --- | --- |
| Big Octo | `EN_BIGOKUTA` | Fight, health and cutscene stages |
| Big Poe | `EN_BIGPO` | Fight, health and cutscene stages. The fires that Dampé digs up are local |
| Bio Deku Baba | `BOSS_05` | Position, animation and the loss of its head. Head fragments are local |
| Captain Keeta | `EN_BSB` | Fight, health and cutscene stages |
| Destructible Item (Twinmold Arena) | `EN_TANRON5` | Hits on the ruins of the Twinmold arena |
| Dinolfos | `EN_DINOFOS` | Fight, health and cutscene stages |
| Eyegore | `EN_EGOL` | Fight, health and cutscene stages |
| Fighter Pirate | `EN_KAIZOKU` | Fight, health and cutscene stages |
| Fused Jellies & Gekko | `EN_BIGSLIME` | Fight, health and cutscene stages |
| Garo | `EN_JSO` | Fight, health and cutscene stages |
| Garo Master | `EN_JSO2` | Fight, health and cutscene stages |
| Gekko (Miniboss) | `EN_PAMETFROG` | Fight, health and cutscene stages |
| Goht | `BOSS_HAKUGIN` | Fight, health and cutscene stages |
| Gomess | `EN_DEATH` | Fight, health and cutscene stages |
| Gomess's Bat | `EN_MINIDEATH` | Runs with its boss |
| Gyorg | `BOSS_03` | Fight, health and cutscene stages |
| Heart Container | `ITEM_B_HEART` | One pickup gives it to everybody |
| Igos du Ikana window | `BOSS_06` | Only its stage: the curtains burn for everybody |
| Igos du Ikana/IdI Lackey | `EN_KNIGHT` | Fight, health and cutscene stages |
| Iron Knuckle | `EN_IK` | Fight, health and cutscene stages |
| Majora | `BOSS_07` | Fight, health and cutscene stages. What it throws or shoots is local |
| Mini Jelly Droplet | `EN_MINISLIME` | Runs with its boss |
| Odolwa/Odolwa Bug/Odolwa Afterimage | `BOSS_01` | Fight, health and cutscene stages |
| Snapper | `EN_BIGPAMET` | Runs with its boss |
| Twinmold | `BOSS_02` | Fight, health and cutscene stages. The ruins too |
| Wart | `BOSS_04` | Fight, health and cutscene stages |
| Wart's Bubble | `EN_TANRON2` | Which bubbles are popped |
| Wizrobe | `EN_WIZ` | Fight, health and cutscene stages |

## Enemies (61)

Every enemy within 4,000 units of a player is shared, up to 64 in a room. This goes by category, so a few entries are managers or unused actors. The room master runs them, but the game of the player nearest to an enemy that grabs runs that one.

| Actor | Id | What is shared |
| --- | --- | --- |
| (Empty) | `EN_FIRE_ROCK` | Position, animation and health |
| (Empty) | `EN_FIREFLY2` | Position, animation and health |
| (New!) Leevers | `EN_NEO_REEBA` | Position, animation, health and behaviour |
| (Unknown) - DemoShd | `DEMO_SHD` | Position, animation and health |
| Armos | `EN_AM` | Position, animation, health and behaviour |
| Attacking Cucco | `EN_ATTACK_NIW` | The player they attack runs them |
| Bad Bat | `EN_BAT` | Position, animation, health and behaviour |
| Beamos | `EN_VM` | Position, animation, health and behaviour |
| Black/White Boe | `EN_MKK` | Position, animation, health and behaviour |
| Blue Bubble | `EN_BB` | Position, animation, health and behaviour |
| Chuchu | `EN_SLIME` | Position, animation, health and behaviour |
| Death Armos (Inv. Stone Tower) | `EN_FAMOS` | Position, animation, health and behaviour |
| Deep Python | `EN_DRAGON` | Position, animation, health and behaviour |
| Defeated Skullfish | `EN_PRZ` | Position, animation, health and behaviour |
| Deku Baba | `EN_DEKUBABA` | Position, animation, health and behaviour |
| Desbreko | `EN_PR` | Position, animation, health and behaviour |
| Dexihand | `EN_WDHAND` | Position, animation, health and behaviour |
| Dodongo | `EN_DODONGO` | Position, animation, health and behaviour |
| Dog | `EN_DG` | Position and animation, also when a player carries it |
| Dragonfly | `EN_GRASSHOPPER` | Position, animation, health and behaviour |
| Dummied out Enemy | `EN_BU` | Position, animation and health |
| Eeno | `EN_SNOWMAN` | Position, animation, health and behaviour |
| Floormaster | `EN_FLOORMAS` | Position, animation, health and behaviour |
| Freezard | `EN_FZ` | Position, animation, health and behaviour |
| Giant Bee | `EN_BEE` | Position, animation, health and behaviour |
| Guay | `EN_CROW` | Position, animation, health and behaviour |
| Guay (circling Clock Town) | `EN_RUPPECROW` | Position, animation, health and behaviour |
| Hiploop | `EN_PP` | Position, animation, health and behaviour |
| Invisible Enemy (unused) | `EN_TANRON6` | Position, animation and health |
| Keese | `EN_FIREFLY` | Position, animation, health and behaviour |
| Large Skulltula | `EN_ST` | Position, animation, health and behaviour |
| Like Like | `EN_RR` | Position, animation, health and behaviour |
| Mad Scrub | `EN_DEKUNUTS` | Position, animation, health and behaviour |
| Moth Swarm (Woodfall Temple) | `EN_TANRON1` | Position, animation and health |
| Nejiron | `EN_BAGUO` | Position, animation, health and behaviour |
| Octorok | `EN_OKUTA` | Position, animation, health and behaviour |
| Patrolling Gibdos | `EN_RAILGIBUD` | Position, animation, health and behaviour |
| Peehat | `EN_PEEHAT` | Position, animation, health and behaviour |
| Poe | `EN_POH` | Position, animation, health and behaviour |
| Poe Sister | `EN_PO_SISTERS` | Position, animation, health and behaviour |
| Real Bombchu | `EN_RAT` | Position, animation, health and behaviour |
| Red Bubble | `EN_BBFALL` | Position, animation, health and behaviour |
| Redead/Gibdo (can't talk to player) | `EN_RD` | Position, animation, health and behaviour |
| Room Timer | `OBJ_ROOMTIMER` | Position, animation and health |
| Shabom (OoT) | `EN_BUBBLE` | Position, animation and health |
| Shellblade | `EN_SB` | Position, animation, health and behaviour |
| Shooting Gallery Guay | `EN_SYATEKI_CROW` | Position, animation and health |
| Shooting Gallery Octorok | `EN_SYATEKI_OKUTA` | Position, animation and health |
| Shooting Gallery Scrub | `EN_SYATEKI_DEKUNUTS` | Position, animation and health |
| Shooting Gallery Wolfos | `EN_SYATEKI_WF` | Position, animation and health |
| Skullfish | `EN_PR2` | Position, animation, health and behaviour |
| Snapper | `EN_KAME` | Position, animation, health and behaviour |
| Stalchild | `EN_SKB` | Position, animation, health and behaviour |
| Stalchildren Circle | `EN_RAIL_SKB` | Position, animation, health and behaviour |
| Takkuri | `EN_THIEFBIRD` | Position, animation, health and behaviour |
| Talking Gibdo | `EN_TALK_GIBUD` | The player it goes after runs it. A trade shares only pose and text |
| Tektite | `EN_TITE` | Position, animation, health and behaviour |
| Wallmaster | `EN_WALLMAS` | Position, animation, health and behaviour |
| Wilted Dekubaba/Mini Baba | `EN_KAREBABA` | Position, animation, health and behaviour |
| Wizrobe Fire/Ice Attack | `EN_WIZ_FIRE` | Made by the shared attack of the Wizrobe |
| Wolfos/White Wolfos | `EN_WF` | Position, animation, health and behaviour |

## NPCs (153)

Every NPC within 2,000 units of a player is shared, up to 48 in a scene. An NPC that talks to a player is run by the game of that player, and the others get its position and animation.

| Actor | Id | What is shared |
| --- | --- | --- |
| (Empty) | `EN_BOJ_01` | Position, animation and behaviour |
| (Empty) | `EN_BOJ_02` | Position, animation and behaviour |
| (Empty) | `EN_BOJ_03` | Position, animation and behaviour |
| (Empty) | `EN_BOJ_04` | Position, animation and behaviour |
| (Empty) | `EN_BOJ_05` | Position, animation and behaviour |
| (Empty) | `EN_ZL1` | Position, animation and behaviour |
| Adult Ruto (OoT) | `EN_RU` | Position, animation and behaviour |
| Anju | `EN_AN` | Position, animation and behaviour |
| Anju (Cutscene) | `DM_AN` | Position, animation and behaviour |
| Anju (Wedding Dress) | `EN_AND` | Position, animation and behaviour |
| Anju's Grandma | `EN_NB` | Position, animation and behaviour |
| Anju's Grandma (Credits) | `DM_NB` | Position, animation and behaviour |
| Anju's Mother | `EN_AH` | Position, animation and behaviour |
| Anju's Mother (Cutscene) | `DM_AH` | Position, animation and behaviour |
| Aviel (Gerudo Pirate Leader) | `EN_GE3` | Position, animation and behaviour |
| Bank Teller | `EN_GINKO_MAN` | Position, animation and behaviour |
| Bean Seller | `EN_MS` | Position, animation and behaviour |
| Beaver Bro | `EN_AZ` | Position, animation and behaviour |
| Biggoron | `EN_DAI` | Position, animation and behaviour |
| Blue-Hatted Bomber | `EN_BOMBERS` | Position and animation |
| Bomb Shop Lady (used) | `EN_BABA` | Position, animation and behaviour |
| Bomb Shop Lady NPC (Unused) | `EN_BBA_01` | Position, animation and behaviour |
| Bomb Shop Man (credits) | `EN_RSN` | Position, animation and behaviour |
| Bomber (being chased) | `EN_BOMJIMB` | Position and animation |
| Bomber Jim | `EN_BOMJIMA` | Position and animation |
| Bomber Line | `EN_BOM_BOWL_MAN` | Position and animation |
| Business Scrub (carrying bags) | `EN_SELLNUTS` | Position, animation and behaviour |
| Business Scrub (Heart Piece) | `EN_SCOPENUTS` | Position, animation and behaviour |
| Carpenter | `EN_DAIKU` | Position, animation and behaviour |
| Carpenter watching moon (cutscene) | `EN_ENDING_HERO5` | Position, animation and behaviour |
| Complaining Water | `EN_ZOW` | Position, animation and behaviour |
| Counting Game Postman | `EN_MM3` | Position, animation and behaviour |
| Cow | `EN_COW` | Position, animation and behaviour |
| Cremia | `EN_MA_YTO` | Position, animation and behaviour |
| Cremia's Cart | `OBJ_UM` | Position, animation and behaviour. On the milk run one cart for all riders, with the pots and the result |
| Curiosity Shop Man | `EN_FSN` | Position, animation and behaviour |
| Cursed Man (Swamp Spider House) | `EN_SSH` | Position, animation and behaviour |
| Cutscene character (unused) | `EN_ENDING_HERO6` | Position, animation and behaviour |
| Cuttable Board (Swordsman's School) | `OBJ_KENDO_KANBAN` | Position, animation and behaviour |
| Dampe | `EN_TK` | Position, animation and behaviour |
| Darmani's Ghost | `EN_GG` | Position, animation and behaviour |
| Darmani's Ghost (copy) | `EN_GG2` | Position, animation and behaviour |
| Deku Butler | `EN_DNO` | Position, animation and behaviour |
| Deku King | `EN_DNQ` | Position, animation and behaviour |
| Deku Palace Entrace guard | `EN_GUARD_NUTS` | The player it deals with runs it, the others see that |
| Deku Princess | `EN_DNP` | Position, animation and behaviour |
| Deku Scrub Playground Employee | `EN_LIFT_NUTS` | Position, animation and behaviour |
| Dm_An duplicate | `DM_GM` | Position, animation and behaviour |
| Dust Effect | `EFF_DUST` | Position, animation and behaviour |
| Enemy Frog (beta) | `EN_FG` | Position, animation and behaviour |
| Evan (Zora Synthesizer) | `EN_ZOS` | Position, animation and behaviour |
| Fishing Pond Elements | `EN_FISHING` | Position, animation and behaviour |
| Flat/Sharp | `EN_PO_COMPOSER` | Healed Sharp, for players in the same room of his cave. The rest is local |
| Frog Choir Frog | `EN_MINIFROG` | Position, animation and behaviour |
| Gabora | `EN_KGY` | Position, animation and behaviour |
| Gate-Blocking Soldier | `EN_STOP_HEISHI` | The player it deals with runs it, the others see that |
| Giant | `EN_GIANT` | Position, animation and behaviour |
| Giant Rupee | `EN_SC_RUPPE` | Position, animation and behaviour |
| Gong | `OBJ_DORA` | Position, animation and behaviour |
| Gorman | `EN_GM` | Position, animation and behaviour |
| Gorman Brother | `EN_IN` | Position, animation and behaviour |
| Goron | `EN_GO` | Position, animation and behaviour |
| Goron Elder | `EN_JG` | Position, animation and behaviour |
| Goron Elder's Son | `EN_GK` | Position, animation and behaviour |
| Goron Shrine Goron/Bomb Shop Goron | `EN_S_GORO` | Position, animation and behaviour |
| Goron with Don Gero's Mask | `EN_GEG` | Position, animation and behaviour |
| Great Bay Fisherman | `EN_TSN` | Position, animation and behaviour |
| Grog | `EN_HS` | Position and animation |
| Guay (Astral Observatory Telescope) | `EN_SCOPECROW` | Position, animation and behaviour |
| Guru Guru | `EN_GURUGURU` | Position, animation and behaviour |
| Guy looking at Moon/Uncursed Man (Swamp Spider House) | `EN_STH` | Position, animation and behaviour |
| Guy waving at telescope | `EN_STH2` | Position, animation and behaviour |
| Hallucinatory Mad Scrub | `EN_DNK` | Position, animation and behaviour |
| Hand in Toilet | `EN_BJT` | Position, animation and behaviour |
| Happy Mask Salesman | `EN_OSN` | Position, animation and behaviour |
| Hideout Guard | `EN_BOMBERS2` | Position and animation |
| Hinting Stalchild (Oceanside Spider House) | `EN_HINT_SKB` | Position, animation and behaviour |
| Honey & Darling | `EN_FU` | Position, animation and behaviour |
| Igos du Ikana's head/IdI lackey's head | `EN_OSK` | Position, animation and behaviour |
| In-chest Item Draw (unused) | `ITEM_INBOX` | Position, animation and behaviour |
| Invisible Ruppe | `EN_INVISIBLE_RUPPE` | Position, animation and behaviour |
| Japas (Zora Bassist) | `EN_ZOB` | Position, animation and behaviour |
| Judo (Red)/Marilla (Blue) Rosa | `EN_RZ` | Position, animation and behaviour |
| Juggler | `EN_JA` | Position, animation and behaviour |
| Jumping Game | `EN_JGAME_TSN` | Position, animation and behaviour |
| Kaepora Gaebora | `EN_OWL` | Position, animation and behaviour |
| Kafei | `EN_TEST3` | Position and animation. In Sakon's Hideout everybody plays him, with one conveyor belt and one result for all |
| Kamaro | `EN_YB` | Position, animation and behaviour |
| Keaton | `EN_KITAN` | Position, animation and behaviour |
| King's Chamber Deku Guard (Deku Palace) | `EN_DNS` | Position, animation and behaviour |
| Kotake | `EN_TRT` | Position, animation and behaviour |
| Kotake (Southern Swamp/Woods of Mystery) | `EN_TRT2` | Position, animation and behaviour |
| Koume (Boat House) | `EN_DNH` | Position, animation and behaviour |
| Koume (Woods of Mystery) | `EN_TRU` | Position, animation and behaviour |
| Koume on Broom | `EN_TRU_MT` | Position, animation and behaviour |
| Link the Goron | `EN_IG` | Position, animation and behaviour |
| Lottery Shop | `EN_KUJIYA` | Position, animation and behaviour |
| Lulu (Zora Vocalist) | `EN_ZOV` | Position, animation and behaviour |
| Madame Aroma | `EN_AL` | Position, animation and behaviour |
| Mamamu Yan | `EN_AOB_01` | Position, animation and behaviour |
| Man in Tree in South Termina Field | `EN_ANI` | Position, animation and behaviour |
| Marine Researcher | `EN_MK` | Position, animation and behaviour |
| Market NPC (Unused) | `EN_CNE_01` | Position, animation and behaviour |
| Mayor Detour | `EN_DT` | Position and animation |
| Mayor Detour (credits) | `EN_ENDING_HERO` | Position, animation and behaviour |
| Mayor's Receptionist | `EN_RECEPGIRL` | Position, animation and behaviour |
| Mikau | `EN_ZOG` | Position, animation and behaviour |
| Milk Road Carpenter | `EN_DAIKU2` | Position, animation and behaviour |
| Monkey | `EN_MNK` | Position, animation and behaviour |
| Monkey Instrument Prompt | `EN_ONPUMAN` | Position, animation and behaviour |
| Moon Child | `EN_JS` | Position, animation and behaviour |
| Mr. Barten | `EN_TAB` | Position, animation and behaviour |
| Mutoh (carpenter boss) | `EN_MUTO` | Position and animation |
| Mutoh watching moon (cutscene) | `EN_ENDING_HERO3` | Position, animation and behaviour |
| Pamela | `EN_PAMERA` | Position, animation and behaviour |
| Pamela's Father | `EN_HGO` | Position, animation and behaviour |
| Patrolling Deku Guard | `EN_LOOK_NUTS` | The player it deals with runs it, the others see that |
| Pierre the Scarecrow | `EN_KAKASI` | Position, animation and behaviour, and the vote for his dance |
| Postman | `EN_PM` | Position, animation and behaviour |
| Potion Shop Owner (OoT) | `EN_DS2N` | Position, animation and behaviour |
| Professor Shikashi (Astral Observatory) | `EN_BJI_01` | Position, animation and behaviour |
| Purple Gerudo Pirate | `EN_GE2` | The player it deals with runs it, the others see that |
| Racetrack Dog | `EN_RACEDOG` | Position, animation and behaviour |
| Racing Goron | `EN_RG` | Position, animation and behaviour |
| Romani | `EN_MA4` | Position and animation |
| Romani (paired) | `EN_MA_YTS` | Position, animation and behaviour |
| Rupees (from telescope) | `EN_SCOPECOIN` | Position, animation and behaviour |
| Sakon | `EN_SUTTARI` | Position, animation and behaviour |
| Seahorse | `EN_OT` | Position, animation and behaviour |
| Shiro | `EN_STONE_HEISHI` | Position, animation and behaviour |
| Shiro (Unused?) | `EN_DEMO_HEISHI` | Position, animation and behaviour |
| Shooting Gallery Guy | `EN_SYATEKI_MAN` | Position, animation and behaviour |
| Skullwalltula | `EN_SW` | Position, animation and behaviour |
| Soldier (Mayor's Office) | `EN_HEISHI` | Position, animation and behaviour |
| Soldier watching moon (cutscene) | `EN_ENDING_HERO4` | Position, animation and behaviour |
| Spirit House Owner | `EN_GB2` | Position, animation and behaviour |
| Swamp Tourist Center Guide | `EN_SHN` | Position, animation and behaviour |
| Swordsman | `EN_KENDO_JS` | Position, animation and behaviour |
| Target Game (Honey & Darling) | `EN_TG` | Position, animation and behaviour |
| Targetable Nothing | `EN_HS2` | Position, animation and behaviour |
| Tingle (Cutscene) | `DM_BAL` | Position, animation and behaviour |
| Tingle (w/Balloon) | `EN_BAL` | Position, animation and behaviour |
| Toto | `EN_TOTO` | Position, animation and behaviour |
| Trade Quest business scrub | `EN_AKINDONUTS` | Position, animation and behaviour |
| Trading Post Shop | `EN_OSSAN` | Position, animation and behaviour |
| Treasure Chest Shop Girl | `EN_TAKARAYA` | Position, animation and behaviour |
| Viscen (Clock Town Guard leader) | `EN_BAISEN` | Position and animation |
| Viscen watching moon (cutscene) | `EN_ENDING_HERO2` | Position, animation and behaviour |
| White-clad Gerudo Pirate | `EN_GE1` | Position, animation and behaviour |
| Zora (Unused) | `EN_ZO` | Position, animation and behaviour |
| Zora Drummer Tijo | `EN_ZOD` | Position, animation and behaviour |
| Zora with Directions/Pot Game Zora | `EN_ZOT` | Position, animation and behaviour |
| Zubora | `EN_KBT` | Position, animation and behaviour |

## Objects and scenery (67)

Only the actions in the last column are shared.

| Actor | Id | What is shared |
| --- | --- | --- |
| Alien | `EN_INVADEPOH` | The aliens of the ranch |
| Beehive | `OBJ_COMB` | Hits and breaking |
| Big Wooden Flower (Woodfall Temple) | `BG_NUMA_HANA` | Opening of the Woodfall flower |
| Bombable Boulder | `OBJ_BOMBIWA` | Hits and breaking |
| Bombable Tan Floor File (Stone Tower Temple) | `BG_IKANA_BOMBWALL` | Breaks or disappears for everybody |
| Bombable Wall (Astral Laboratory) | `BG_ASTR_BOMBWALL` | Breaks or disappears for everybody |
| Bombable Wall (Beneath the Well) | `BG_HAKA_BOMBWALL` | Breaks or disappears for everybody |
| Bombable Wall (Ocean Spider House) | `BG_KIN2_BOMBWALL` | Breaks or disappears for everybody |
| Bombable Wall (Snowhead Temple) | `BG_HAKUGIN_BOMBWALL` | Breaks or disappears for everybody |
| Bombable, Climbable Wall (Moon) | `BG_LAST_BWALL` | Breaks or disappears for everybody |
| Breakable Pot with Grass | `OBJ_FLOWERPOT` | Hits, lifts, throws and breaking |
| Bronze Boulder | `OBJ_HAMISHI` | Hits and breaking |
| Carnivorous Lily Pad | `EN_RAF` | Breaks or disappears for everybody |
| Central Pillar (Snowhead Temple) | `BG_HAKUGIN_POST` | Which pillars are pushed down (one type) |
| Cucco | `EN_NIW` | Position, animation, hits, carrying |
| Cucco chick | `EN_NWC` | The march behind the Bremen Mask |
| Cuttable Ivy | `BG_DKJAIL_IVY` | Breaks or disappears for everybody |
| Darmani's Gravestone | `OBJ_GHAKA` | Pushes, by one or more players |
| Deku Flower | `OBJ_ETCETERA` | A Deku Flower is taken while another player is in it |
| Drawers (Ocean Spider House) | `BG_KIN2_SHELF` | Pushes, by one or more players |
| Fireplace Gate (Ocean Spider House) | `BG_KIN2_FENCE` | Breaks or disappears for everybody |
| Floating Bean Plant/Soft Soil | `OBJ_BEAN` | Bean plants: soil, watering and the ride |
| Floating Ice Platform (Mountain Village) | `OBJ_DRIFTICE` | Movement (the ones on a path) |
| Flying Pot Trap | `EN_TUBO_TRAP` | Flight and breaking |
| Goron Shrine Chandelier | `OBJ_CHAN` | Turning and its pots |
| Grass | `EN_KUSA` | Hits, lifts, throws and breaking |
| Gravestone | `OBJ_HAKAISI` | Breaks or disappears for everybody |
| Ice-Sliding Pushable Block | `OBJ_SKATEBLOCK` | Pushes, by one or more players |
| Icicle | `BG_ICICLE` | Falling and breaking |
| Keaton Grass | `EN_KUSA2` | The Keaton grass: moves and cuts |
| Large Icicle | `OBJ_BIGICICLE` | Breaks or disappears for everybody |
| Large Snowball | `OBJ_SNOWBALL` | Hits and breaking |
| Large Wooden Crate | `OBJ_KIBAKO2` | Breaking |
| Liftable Rocks/Silver Boulders | `EN_ISHI` | Hits, lifts, throws and breaking |
| Lily Pad | `BG_LOTUS` | Sinking and rising |
| Majora's Mask Balloon (Clock Town) | `EN_BOMBAL` | Hits and breaking |
| Milk Road/Goron Racetrack Boulder | `OBJ_HUGEBOMBIWA` | Breaks or disappears for everybody |
| Mirror (Stone Tower Temple) | `BG_IKANA_MIRROR` | Turning |
| Non-Hostile Armos | `OBJ_ARMOS` | Pushes, by one or more players |
| Object (Ancient Castle of Ikana) | `BG_IKNINSIDE` | Breaks or disappears for everybody |
| Optimized Manager for ObjGrassUnit grasses | `OBJ_GRASS` | Cut grass |
| Pirate Boat | `OBJ_BOAT` | Movement (the ones on a path) |
| Poe Balloon (Romani Ranch) | `EN_PO_FUSEN` | Movement and popping (not the fuse type) |
| Pot | `OBJ_TSUBO` | Hits, lifts, throws and breaking |
| Punchable Pillar Segments (Stone Tower Temple) | `BG_IKANA_DHARMA` | Which pieces are knocked out |
| Pushable Block | `OBJ_OSHIHIKI` | Pushes, by one or more players |
| Puzzle Block | `OBJ_PZLBLOCK` | Pushes, by one or more players |
| Rolling Boulder | `EN_GOROIWA` | Position and breaking |
| Rotating Room Pushblock (Stone Tower Temple) | `BG_IKANA_BLOCK` | Pushes, by one or more players |
| Sakon's Hideout Object | `OBJ_NOZOKI` | The doors, the conveyor belt with the Sun's Mask and whether it is saved |
| Skullkid Painting (Ocean Spider House) | `BG_KIN2_PICTURE` | Hits and breaking |
| Sleeping Deku Scrub | `EN_HIDDEN_NUTS` | Breaks or disappears for everybody |
| Small grabbable crate | `OBJ_KIBAKO` | Hits, lifts, throws and breaking |
| Small Snowball | `OBJ_SNOWBALL2` | Hits, lifts, throws and breaking |
| Spider web | `BG_SPDWEB` | Breaks or disappears for everybody |
| Spike metal mine | `OBJ_MINE` | Position and explosion |
| Square Signpost | `EN_KANBAN` | Cuts and the pieces |
| Stray Fairy (bubble) | `EN_ELFBUB` | Movement and popping |
| Sun Block | `OBJ_LIGHTBLOCK` | Breaks or disappears for everybody |
| Swamp Tour Boat | `BG_INGATE` | Where the swamp tour boat of another player is |
| Tent-Shaped spide web | `OBJ_SPIDERTENT` | Breaks or disappears for everybody |
| Elevator (Great Bay Temple) | `BG_DBLUE_ELEVATOR` | Movement, players on it |
| Great Bay Moving parts | `BG_DBLUE_MOVEBG` | Turning of the valves, the water wheel and the shaft with the platforms, players on them |
| Seesaw/Waterwheel w/ platforms (Great Bay Temple) | `BG_DBLUE_BALANCE` | Movement, the weight of every player, players on it |
| Waterfall (Great Bay Temple) | `BG_DBLUE_WATERFALL` | Freezing and breaking |
| Wooden Barrel/Breakable Pirate Panel | `OBJ_TARU` | Breaking |

## World, doors and pickups (12)

These follow the shared save of the room, or an event that the other games repeat.

| Actor | Id | What is shared |
| --- | --- | --- |
| Chest | `EN_BOX` | Opened chests, and the item for everybody |
| Collectibles | `EN_ITEM00` | Items with a flag: one pickup counts for the room (Heart Pieces, keys) |
| Floor/Eye Switch | `OBJ_SWITCH` | Pressed, and held down by another player |
| Gold Skulltula Token | `EN_SI` | Skulltula tokens: one pickup counts for the room |
| Moon's Tear | `OBJ_MOON_STONE` | Gone after another player took the Moon's Tear |
| Sliding doors | `BG_OPEN_SHUTTER` | Opening |
| Stray Fairy | `EN_ELFORG` | Stray fairies: one catch counts for the room |
| Studded Lifting Door/Ikana Castle Rolling Door | `DOOR_SHUTTER` | Opening and unlocking |
| Three-day events | `EN_TEST4` | The clock and the new day |
| Torch | `OBJ_SYOKUDAI` | Lit torches, with the time that is left |
| Wooden Door | `EN_DOOR` | Opening and unlocking |
| Zora Egg | `EN_ZORAEGG` | Eggs in the tank of the lab |

## Players and what they use (10)

Drawn in the other games as copies.

| Actor | Id | What is shared |
| --- | --- | --- |
| Arrow / Deku Nut | `EN_ARROW` | Arrows and Deku bubbles |
| Bomb / Powder Keg | `EN_BOM` | Bombs and Powder Kegs |
| Bomb Flower | `EN_BOMBF` | Bomb flowers that a player took |
| Bombchu | `EN_BOM_CHU` | Bombchus |
| Epona | `EN_HORSE` | Epona, after her player got on her in the scene. The two bandits of Cremia's milk run, for the riders |
| Fairy | `EN_ELF` | Tatl next to another player |
| Hookshot Tip | `ARMS_HOOK` | Hookshot |
| Player | `PLAYER` | The other players |
| Spin Attack/Sword Beam | `EN_M_THUNDER` | Spin attack light |
| Waterwheel/Stone Tower Door/Sakon's Hideout Door | `BG_IKNV_OBJ` | Whether the door of the hideout is open |
| Zora Boomerang | `EN_BOOM` | Zora fins |

## May follow a shared flag (57)

These have no sync of their own. They read a switch, chest or cleared room flag, and the flags of the scene are shared. So the result can be the same for everybody, but the movement on the way is not sent. This part comes from a search in the code and was not tested actor by actor.

| Actor | Id |
| --- | --- |
| (Unknown) - EnFr | `EN_FR` |
| Brown Elevator (Dampe's Grave) | `OBJ_LIFT` |
| Deku Shrine Flames | `EN_LIGHT` |
| Event Trigger | `EN_TIME_TAG` |
| Flat's Tomb | `BG_HAKA_TOMB` |
| Flat's Tomb Curtain | `BG_HAKA_CURTAIN` |
| Garo Spawner | `EN_ENCOUNT3` |
| Goron Link Switch | `BG_HAKUGIN_SWITCH` |
| Gossip Stone | `EN_GS` |
| Great Bay Temple Weather(?) | `BG_BREAKWALL` |
| Great Fairy | `BG_DY_YOSEIZO` |
| Group Rupee spawner | `OBJ_MURE3` |
| Hookshot Block | `OBJ_HSBLOCK` |
| Hookshottable Tree | `OBJ_HSSTUMP` |
| Hot Checkered Celing (Ikana Castle) | `BG_IKNIN_SUSCEIL` |
| Invisible Rupee Hitbox | `EN_HIT_TAG` |
| Item Drop Spawner (soft soil) | `OBJ_SWPRIZE` |
| Large Ice Block (meltable) | `OBJ_ICE_POLY` |
| Large light ray (Stone Tower Temple) | `BG_IKANA_RAY` |
| Leftover Collectible Items (OoT) | `ITEM_ETCETERA` |
| Majora's Mask Balloon (Astral Observatory) | `EN_ENCOUNT2` |
| Metal Shutter (Stone Tower Temple) | `BG_IKANA_SHUTTER` |
| Moving Deku Flower Platform | `OBJ_RAILLIFT` |
| Ocarina Music Staff Spot | `EN_OKARINA_TAG` |
| Proximity-based cutscene trigger | `OBJ_DEMO` |
| Push Block trigger (Snowhead) | `OBJ_BLOCKSTOP` |
| Pushable Block Switch Flag Handler | `OBJ_MAKEOSHIHIKI` |
| Raisable pillar (Snowhead Temple) | `BG_HAKUGIN_ELVPOLE` |
| Reflectable light ray | `MIR_RAY2` |
| Ring of Fire | `OBJ_FIRESHIELD` |
| Rotating Room (Stone Tower Temple) | `BG_IKANA_ROTARYROOM` |
| Sliding Doors (Deku Shrine) | `BG_CRACE_MOVEBG` |
| Sliding grated shutters | `OBJ_Y2SHUTTER` |
| Soft Soil w/Skulltula (Swamp Spider House) | `OBJ_MAKEKINSUTA` |
| Spiked Fence (Termina Field) | `BG_KEIKOKU_SAKU` |
| Stalchild/Fire Wall spawner (Keeta Chase) | `EN_ENCOUNT4` |
| Stone Bridge | `OBJ_DHOUSE` |
| Stone Tower Block | `BG_F40_BLOCK` |
| Stone Tower Floor Switch | `BG_F40_SWITCH` |
| Stone Tower Temple Inverter | `OBJ_WTURN` |
| Stone Tower vertically oscillating platform (unused) | `BG_F40_SWLIFT` |
| Stray Fairy group manager | `EN_ELFGRP` |
| Sun Switch / STT Flip switch | `OBJ_LIGHTSWITCH` |
| Switch-Activated Geyser | `OBJ_HUNSUI` |
| Switch/Chest/Collectible Detector | `OBJ_DOWSING` |
| Tatl Hint (3rd proximity C-Up?) | `ELF_MSG6` |
| Tatl Hint (Proximity C-Up Copy?) | `ELF_MSG4` |
| Tatl Hint (proximity C-Up?) | `ELF_MSG` |
| Tatl Hint (Z-Target C-Up?) | `ELF_MSG2` |
| Tatl Message (Proximity copy?) | `ELF_MSG5` |
| Tatl Message (Proximity?) | `ELF_MSG3` |
| Triforce Elevator? | `OBJ_OCARINALIFT` |
| Underwater Grate | `OBJ_KZSAKU` |
| Updraft Current/Water Current | `OBJ_WIND` |
| Water/Rock Drop Spawner/Gyorg splashing effect | `EN_WATER_EFFECT` |
| Wooden Door (copy) | `EN_DOOR_ETC` |
| Wooden Ladder | `BG_LADDER` |

## No sync (186)

Each game runs its own copy. Many are effects, cutscene actors, or move the same way in every game anyway.

| Actor | Id |
| --- | --- |
| (Unknown) | `OBJ_BOYO` |
| 2D Song Button (Termina Field) | `EN_GAKUFU` |
| 2nd Floor Window (Stockpot Inn) | `OBJ_YADO` |
| Alien CS Actor | `EN_INVADEPOH_DEMO` |
| Beaver Race Ring | `EN_TWIG` |
| BG Effect (Lost Woods/Giant's Chamber/Moon) | `DEMO_KANKYO` |
| Blade Trap | `OBJ_TOGE` |
| Blue Warp portal/crystal / Majora's Mask boss warp platform | `DOOR_WARP1` |
| Boat Cruise Target | `EN_JC_MATO` |
| Bomb Basket (Honey & Darling) | `EN_FU_KAGO` |
| Bomb Shop Bag (Stolen) | `EN_NIMOTSU` |
| Boss Mask cutscene object | `DM_HINA` |
| Bottle Water | `OBJ_AQUA` |
| Brown Bird | `EN_BH` |
| Bug/Insect/Butterfly spawner | `OBJ_MURE` |
| Bugs from Bottle | `EN_MUSHI2` |
| Butterfly | `EN_BUTTE` |
| Carried grass from ObjGrassUnit | `OBJ_GRASS_CARRY` |
| Child Epona (OoT) (Broken) | `EN_HORSE_LINK_CHILD` |
| Child Zelda | `DM_ZL` |
| Clock Tower Component | `OBJ_TOKEIDAI` |
| Clock Tower spotlight (unused) | `OBJ_TOUDAI` |
| Clock Tower Swinging Doors | `OBJ_TOKEI_TOBIRA` |
| Clock Town smoking chimney | `OBJ_ENTOTU` |
| Closet Door (Music Box House) | `OBJ_HGDOOR` |
| Cow Barn Roof | `OBJ_USIYANE` |
| Crater Marks | `EN_TEST` |
| Cremia & Romani's Dinner | `OBJ_DINNER` |
| Cutscene Actor(?) | `EN_VIEWER` |
| Cutscene Effect | `DEMO_EFFECT` |
| Cutscene Mask object | `DM_CHAR05` |
| Cutscene Object for Great Fairy Mask/Sword | `DEMO_GETITEM` |
| Cutscene? | `DM_TAG` |
| Deep Python manager | `BG_SINKAI_KABE` |
| Deku Butler's Son's Corpse | `EN_NNH` |
| Deku Mask (Cutscene) | `DM_CHAR03` |
| Deku Nut Effect | `EN_M_FIRE1` |
| Deku Nut projectile | `EN_NUTSBALL` |
| Deku Scrub Playground Rupee | `EN_GAMELUPY` |
| Dialogue Handler (Music Box House) | `OBJ_MU_PICT` |
| Door (to top of Clock Tower) | `OBJ_TOKEI_STEP` |
| Dynamic Player Shadow | `EN_SDA` |
| Elegy of Emptiness Shell | `EN_TORCH2` |
| Elevator Platform | `OBJ_Y2LIFT` |
| Enemy body parts | `EN_PART` |
| Environmental noises | `EN_RIVER_SOUND` |
| EoE Beam of Light | `EFF_CHANGE` |
| Epona's Song Ocarina Effect | `OCEFF_WIPE2` |
| Exploding Snow Mountain? (unused) | `EN_DNB` |
| Falling row of blocks (unused) | `OBJ_CHIKUWA` |
| Fire Arrow | `ARROW_FIRE` |
| Fire-shooting Eye Switch | `EN_HONOTRAP` |
| Fireworks | `EN_HANABI` |
| Fish | `EN_FISH` |
| Flag/Carnival Platform (South Clock Town) | `OBJ_TOKEI_TURRET` |
| Floating Block (Deku Shrine/Snowhead Temple) | `BG_DANPEI_MOVEBG` |
| Floating Block (Deku Shrine/Snowhead Temple) | `OBJ_DANPEILIFT` |
| gameplay_keep item(?) | `EN_A_OBJ` |
| Gibdo (Pamela's Father) | `EN_HG` |
| Glitched Skull Kid T-pose | `EN_ZL4` |
| Glitched Skull Kid T-Pose (cutscene) | `DM_SA` |
| Goht Debris | `EN_HAKUROCK` |
| Gorman Bros. Building | `OBJ_KEPN_KOYA` |
| Gorman Race Track Dirt Patch | `EN_HORSE_GAME_CHECK` |
| Goron Elder's Drum | `OBJ_JG_GAKKI` |
| Goron Hot Spring Water | `BG_GORON_OYU` |
| Goron Race Controls | `EN_MT_TAG` |
| Goron Shrine Gate | `BG_TOBIRA01` |
| Grass pattern initializer | `OBJ_GRASS_UNIT` |
| Great Fairy Beam | `EN_DY_EXTRA` |
| Green Target Spot | `EN_TALK` |
| Grey Square Stone Elevator (Stone Tower Temple) | `BG_F40_FLIFT` |
| Grotto chest spawner | `EN_TORCH` |
| Grotto Hold Entrance | `DOOR_ANA` |
| Horizontal Spike-Covered Log | `OBJ_SPINYROLL` |
| Horse Jumping Fence | `BG_UMAJUMP` |
| Ice Arrow | `ARROW_ICE` |
| Ice Block Surrounding Frozen Enemy | `OBJ_ICEBLOCK` |
| Ice Platform from Ice Arrow | `BG_ICEFLOE` |
| Ikana Canyon Cleansing CS Effect | `DEMO_SYOTEN` |
| Indigo-Gos | `EFF_ZORABAND` |
| Inside Clock Tower Cog/Organ | `BG_CTOWER_GEAR` |
| Invisible Sound Emitter | `OBJ_SOUND` |
| Jumping Game Torch | `OBJ_JGAME_LIGHT` |
| Keeta Race Gatepost | `BG_BOTIHASIRA` |
| Lab Heart Piece/Garo Master Falling rock/Garo Master Bomb | `EN_COL_MAN` |
| Large Great Bay Turtle | `DM_CHAR08` |
| Laundry Pool Bell | `EN_CHA` |
| Lens of Truth Platform | `OBJ_VISIBLOCK` |
| Lens of Truth-affected object | `EN_TEST2` |
| Light Arrow | `ARROW_LIGHT` |
| Light from Treasure Chest | `DEMO_TRE_LGT` |
| Little Cow Statue Head | `OBJ_HARIKO` |
| Loading Hall/Hole | `EN_HOLL` |
| Local Weather Changes | `EN_WEATHER_TAG` |
| Lost Woods Cutscene Trees/Floor | `DM_OPSTAGE` |
| Marine Research Lab Fish | `EN_FISH2` |
| Mask effect handler (when Link falls in intro) | `DM_TSG` |
| Mikau's Grave/Song Pedestal | `EN_SEKIHI` |
| Milk Bar Chair | `BG_MBAR_CHAIR` |
| Milk Bar Object | `DM_CHAR07` |
| Milk Jar | `OBJ_MILK_BIN` |
| Mirror shield reflection and glow | `MIR_RAY3` |
| Moon Crash CS Fire Wall | `EFF_LASTDAY` |
| Moon Disappearing CS | `DEMO_MOONEND` |
| Moon/Moon effect/Moon Tear | `EN_FALL` |
| Mountain Village Snowy landscape fadeout | `DM_CHAR06` |
| Mushroom | `OBJ_KINOKO` |
| Non-burrowing bug | `EN_INSECT` |
| Ocarina Effect (Sonata/Lullaby/Bossa Nova/Elegy/Oath) | `OCEFF_WIPE5` |
| Ocarina of Time (Clock Tower rooftop cutscenes) | `DM_CHAR02` |
| Orange Graveyard Flower | `OBJ_HANA` |
| Owl Statue | `OBJ_WARPSTONE` |
| Palm Tree | `OBJ_YASI` |
| Pillar (weak to Eyegore, unused) | `EN_EGBLOCK` |
| Pillar of Water (Giant's Chamber) | `DM_STATUE` |
| Pirates' Fortress CS character | `DM_CHAR09` |
| Pirates' Fortress Telescope | `EN_WARP_UZU` |
| Poisoned/Purified Water Element | `OBJ_PURIFY` |
| Postbox | `EN_PST` |
| Postman's Letter to Himself | `EN_MM2` |
| Practice Log | `EN_MARUTA` |
| Proximity-activated Fire Wall Spawner | `BG_SPOUT_FIRE` |
| Rainbow Hookshot Pillar | `BG_LBFSHOT` |
| Red Flag on Post | `EN_HATA` |
| Reflectable light ray (OoT) (Broken) | `MIR_RAY` |
| Rock Circle Spawner | `OBJ_MURE2` |
| Rock Sirloin | `EN_MM` |
| Romani Ranch Chimney Smoke | `OBJ_SMORK` |
| Rotating Platform (Honey & Darling) | `BG_FU_KAITEN` |
| Rubble (Eyegore) | `EN_ESTONE` |
| Rupee Elevator (Deku Scrub Elevator) | `OBJ_LUPYGAMELIFT` |
| Saria's Song Ocarina Effect (OoT) | `OCEFF_WIPE3` |
| Scarecrow's Song Ocarina Effect | `OCEFF_WIPE4` |
| Scenery (West Clocktown) | `BG_MARKET_STEP` |
| Seagull | `EN_TANRON4` |
| Seahorse Spawner (unused) | `EN_TAG_OBJ` |
| Sharp's Cave | `BG_IKNV_DOUKUTU` |
| Shop Items | `EN_GIRLA` |
| Skull Kid (Cutscene)/Majora's Mask (Cutscene) | `DM_STK` |
| Skull Kid effect | `EFF_STK` |
| Skulltula bonk detector | `TG_SW` |
| Small fish (Gyorg) | `EN_TANRON3` |
| Snow-Covered Tree | `EN_SNOWWD` |
| Snow/Rain (SK backstory)/Bubble (Pinnacle Rock) | `OBJECT_KANKYO` |
| Song of Healing Ocarina Effect | `OCEFF_WIPE7` |
| Song of Soaring effect | `EN_TEST7` |
| Song of Soaring Ocarina Effect | `OCEFF_WIPE6` |
| Song of Storms Ocarina Effect | `OCEFF_STORM` |
| Song of Storms Storm | `EN_OKARINA_EFFECT` |
| Song of Time Effect | `EN_TEST6` |
| Song of Time Ocarina Effect | `OCEFF_WIPE` |
| Spawner (Dragonfly/Skullfish/Wallmaster) | `EN_ENCOUNT1` |
| Spiked Rotating Platform | `OBJ_ROTLIFT` |
| Spotlight (Human -> Deku cutscene) | `BG_OPEN_SPOT` |
| Spring Water modifier | `EN_TEST5` |
| Staircase | `DOOR_SPIRAL` |
| Stock Pot Inn bell | `OBJ_BELL` |
| Stone Tower Smoke | `OBJ_FUNEN` |
| Stump/Lighting (credits end) | `OBJ_ENDING` |
| Sun hitbox (OoT)/Fairy Spawner(?) | `SHOT_SUN` |
| Sun's Song Ocarina Effect | `OCEFF_SPOT` |
| Target (Honey & Darling) | `EN_FU_MATO` |
| Tatl/Tael (Cutscene) | `DM_CHAR00` |
| Tatl/Tael (unused) | `DM_CHAR04` |
| Termina Field Fountain Water | `BG_KEIKOKU_SPR` |
| Tingle Confetti | `EN_PAPER` |
| Title Logo | `EN_MAG` |
| Treasure Chest Shop board manager | `OBJ_TAKARAYA_WALL` |
| Tree | `OBJ_TREE` |
| Tree Trunk (Lost Woods cutscene) | `DM_RAVINE` |
| Tree/Shrub | `EN_WOOD02` |
| Turtle Awakening Wave | `EFF_KAMEJIMA_WAVE` |
| Twinmold Arena | `BG_INIBS_MOVEBG` |
| Twisting Path w/Stone Doors to Clock Tower | `BG_CTOWER_ROT` |
| Various Effects | `EN_CLEAR_TAG` |
| Vertical spike rollers | `OBJ_VSPINYROLL` |
| Wall of Fire from BgSpoutFire | `BG_FIRE_WALL` |
| Warp Beam from Moon? | `EN_FALL2` |
| Warp to Moon Trial Entrance | `EN_WARP_TAG` |
| Water (Honey & Darling) | `BG_FU_MIZU` |
| Water Vortex (OoT) | `EN_STREAM` |
| Wedding Dress Mannequin | `EN_DRS` |
| West Clock Town bank closing shutter | `OBJ_SHUTTER` |
| Wizrobe Warp Platform | `EN_WIZ_BROCK` |
| Woodfall scene object | `DM_CHAR01` |
