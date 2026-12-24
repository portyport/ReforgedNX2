/*
 * g_orders.c — Warcraft III's order table: the strings and numeric ids orders are named by.
 *
 * The rows are the 348 orders Warcraft III.exe 1.29.2 registers at start ("smart" at 0x0047ABBF, the others in
 * 0x00B11550, which calls 0x0047C550 once per order), so every order JASS can name has its retail id. Retail looks
 * names up without case. OrderId and OrderId2String read only this table and return 0 or null outside it; the
 * string-order natives (Issue*Order, Group*Order) fall back to the UnitUI name table for train, build and upgrade
 * orders, whose id is the produced type's rawcode (G_StringOrderId). See games/warcraft-3/jass-native-coverage.md.
 */

#include "g_local.h"

/* One order: its name, its id and, for a spell order the engine casts through ability_t, the stock ability that
 * owns it (G_UnitSpellForOrder resolves a unit's concrete alias from it; 0 for every other order, whose spell
 * answers it through its profile Order, S_AbilityOrder). Cold Arrows' three rows name AHca, the AbilityData code of
 * AHca, ACcw and ANfa, whose profiles name no order: retail binds them to the class, and S_ToggleOrder and
 * S_ArrowTargetOrder read them from here (target, on, off; issue #510). The creeps' Heal (Anhe, Anh1, Anh2) is bound
 * to "creepheal", "creephealon" and "creephealoff" although its profile names the Priest's "heal" orders (#873).
 * Summon Lava Spawn (ANlm) is bound to "lavamonster": its profile names "slimemonster", which 1.29.2 does not register,
 * and retail cast it on "lavamonster" (#1371: the engine refused that script order and the button issued id 0). The
 * Dreadlord's Inferno (AUin, and the item's SNin alias) is bound to "dreadlordinferno" although its profile names
 * "inferno": 1.29.2 refuses "inferno" and 852232 for it and casts it on "dreadlordinferno" (#1851). The creeps' ANin
 * keeps its profile's "inferno"; retail's order for it is not measured. Replenish Mana and Life (Ambt) is bound to
 * "recharge", "rechargeon" and "rechargeoff": its profile names only Order=recharge, its cast, and 1.29.2 took a
 * script's "rechargeon" and switched the autocast on (#1793). Ancestral Spirit (Aast) is bound to
 * "ancestralspirit": 1.29.2's data names no Order for it, and its stock order was refused (#1765). Its
 * "ancestralspirittarget" stays unbound: Aast's procedure takes it at a corpse itself (A_ISSUED_TARGET_ORDER), so
 * "ancestralspirit" at a unit stays refused, as in 1.29.2 (tools/parity/probes/ancestral-spirit-orders.j). Devour
 * Magic (Advm) is bound to "devourmagic": its profile names no Order, and 1.29.2 took a script's "devourmagic" at a
 * unit (#1741, unit-buff-timers-3.j). Kaboom! (Asds) is bound to its three: its profile names the cast alone, and
 * 1.29.2 switched the autocast on for "selfdestructon" (#2915, kaboom-targets.j). Breath of Frost (ACbf) is bound to
 * "breathoffrost": its profile names "breathoffire", which 1.29.2 refuses for it. The Rune of Shielding's spell (ANse)
 * is bound to "spellshieldaoe", its id: its profile names no Order (#3065, spell-order-targets.j). Dark Portal (ANdp)
 * is bound to "darkportal": its profile names no Order, and 1.29.2 cast it on that (#3154, summon-spots.j); so is Finger
 * of Death (ANfd) to "fingerofdeath", which was refused (#3177, finger-of-death.j). Drop All Corpses (Amed) is bound to
 * "unloadallcorpses": its profile's "unloadcorpse" has no id (#3215, corpse-orders.j). Destroyer Form (Aave) is bound
 * to "avengerform" and "unavengerform": its profile names "sphinxform", which has no id. Orb of Annihilation (Afak, and
 * Quill Spray, ANak, of its code) is bound to its three as Cold Arrows is: neither profile names an order (#3323,
 * destroyer-form-orders.j: ours refused all of them and raised events of id 0). Mana Shield (ANms) is bound to its two
 * for the creeps' ACmf, whose profile names "manashield", which has no id. Raise Dead (Arai) is bound to its three and
 * to "instant": 1.29.2 refuses a script's "raisedead" and casts on that (#3292, corpse-targets.j); the three stay its
 * own orders (ability_class_orders reads the first three rows). Couple Instant (Acoi) is bound to "coupleinstant": no
 * profile of it names an order (#3079, couple-orders.j). Its "coupletarget" stays unbound, as Ancestral Spirit's does.
 * The Acolyte's Sacrifice (Alam) is bound to "requestsacrifice": its profile names the Pit's "sacrifice", which 1.29.2
 * refuses for it (#3075, sacrifice-order.j). Rain of Chaos (ANrc), the staffs of Preservation (ANpr) and Sanctuary (ANsa)
 * and the Wand of Shadowsight (Ashs) are bound to the order of their name, which no profile gives (#3261, order-names.j:
 * ours refused all four). A name appears twice when two stock abilities share its order. Read by
 * G_OrderId, G_OrderId2String and the SC2 API's ability catalog through G_OrderDefinitionInfo. */
typedef struct {
    cstring_t name;
    uint32_t id;
    uint32_t ability;
} unitOrderDef_t;

static unitOrderDef_t const unit_order_defs[] = {
    { "smart", 851971, 0 },
    { "stop", 851972, 0 },
    { "setrally", 851980, 0 },
    { "getitem", 851981, 0 },
    { "attack", 851983, 0 },
    { "attackground", 851984, 0 },
    { "attackonce", 851985, 0 },
    { "move", 851986, 0 },
    { "AImove", 851988, 0 },
    { "patrol", 851990, 0 },
    { "holdposition", 851993, 0 },
    { "build", 851994, 0 },
    { "humanbuild", 851995, 0 },
    { "orcbuild", 851996, 0 },
    { "nightelfbuild", 851997, 0 },
    { "undeadbuild", 851998, 0 },
    { "resumebuild", 851999, 0 },
    { "dropitem", 852001, 0 },
    { "detectaoe", 852015, 0 },
    { "resumeharvesting", 852017, 0 },
    { "harvest", 852018, 0 },
    { "returnresources", 852020, 0 },
    { "autoharvestgold", 852021, 0 },
    { "autoharvestlumber", 852022, 0 },
    { "neutraldetectaoe", 852023, 0 },
    { "repair", 852024, 0 },
    { "repairon", 852025, 0 },
    { "repairoff", 852026, 0 },
    { "revive", 852039, 0 },
    { "selfdestruct", 852040, MAKEFOURCC('A','s','d','s') },
    { "selfdestructon", 852041, MAKEFOURCC('A','s','d','s') },
    { "selfdestructoff", 852042, MAKEFOURCC('A','s','d','s') },
    { "board", 852043, 0 },
    { "forceboard", 852044, 0 },
    { "load", 852046, 0 },
    { "unload", 852047, 0 },
    { "unloadall", 852048, 0 },
    { "unloadallinstant", 852049, 0 },
    { "loadcorpse", 852050, 0 },
    { "loadcorpseinstant", 852053, 0 },
    { "unloadallcorpses", 852054, MAKEFOURCC('A','m','e','d') },
    { "defend", 852055, 0 },
    { "undefend", 852056, 0 },
    { "dispel", 852057, 0 },
    { "flare", 852060, 0 },
    { "heal", 852063, 0 },
    { "healon", 852064, 0 },
    { "healoff", 852065, 0 },
    { "innerfire", 852066, 0 },
    { "innerfireon", 852067, 0 },
    { "innerfireoff", 852068, 0 },
    { "invisibility", 852069, 0 },
    { "militiaconvert", 852071, 0 },
    { "militia", 852072, 0 },
    { "militiaoff", 852073, 0 },
    { "polymorph", WC3_ORDER_ID_POLYMORPH, MAKEFOURCC('A','p','l','y') },
    { "slow", 852075, 0 },
    { "slowon", 852076, 0 },
    { "slowoff", 852077, 0 },
    { "tankdroppilot", 852079, 0 },
    { "tankloadpilot", 852080, 0 },
    { "tankpilot", 852081, 0 },
    { "townbellon", 852082, 0 },
    { "townbelloff", 852083, 0 },
    { "avatar", 852086, MAKEFOURCC('A','H','a','v') },
    { "unavatar", 852087, 0 },
    { "blizzard", 852089, MAKEFOURCC('A','H','b','z') },
    { "divineshield", 852090, MAKEFOURCC('A','H','d','s') },
    { "undivineshield", 852091, 0 },
    { "holybolt", 852092, MAKEFOURCC('A','H','h','b') },
    { "massteleport", 852093, MAKEFOURCC('A','H','m','t') },
    { "resurrection", 852094, MAKEFOURCC('A','H','r','e') },
    { "thunderbolt", 852095, MAKEFOURCC('A','H','t','b') },
    { "thunderclap", 852096, MAKEFOURCC('A','H','t','c') },
    { "waterelemental", 852097, MAKEFOURCC('A','H','w','e') },
    { "battlestations", 852099, 0 },
    { "berserk", 852100, 0 },
    { "bloodlust", 852101, 0 },
    { "bloodluston", 852102, 0 },
    { "bloodlustoff", 852103, 0 },
    { "devour", 852104, 0 },
    { "evileye", 852105, 0 },
    { "ensnare", 852106, 0 },
    { "ensnareon", 852107, 0 },
    { "ensnareoff", 852108, 0 },
    { "healingward", 852109, 0 },
    { "lightningshield", 852110, 0 },
    { "purge", 852111, 0 },
    { "standdown", 852113, 0 },
    { "stasistrap", 852114, 0 },
    { "chainlightning", 852119, MAKEFOURCC('A','O','c','l') },
    { "earthquake", 852121, MAKEFOURCC('A','O','e','q') },
    { "farsight", 852122, MAKEFOURCC('A','O','f','s') },
    { "mirrorimage", 852123, MAKEFOURCC('A','O','m','i') },
    { "shockwave", 852125, MAKEFOURCC('A','O','s','h') },
    { "spiritwolf", 852126, MAKEFOURCC('A','O','s','f') },
    { "stomp", 852127, MAKEFOURCC('A','O','w','s') },
    { "whirlwind", 852128, MAKEFOURCC('A','O','w','w') },
    { "windwalk", 852129, MAKEFOURCC('A','O','w','k') },
    { "unwindwalk", 852130, 0 },
    { "ambush", 852131, MAKEFOURCC('A','h','i','d') },
    { "autodispel", 852132, 0 },
    { "autodispelon", 852133, 0 },
    { "autodispeloff", 852134, 0 },
    { "barkskin", 852135, MAKEFOURCC('A','b','a','r') },
    { "barkskinon", 852136, 0 },
    { "barkskinoff", 852137, 0 },
    { "bearform", 852138, 0 },
    { "unbearform", 852139, 0 },
    { "corrosivebreath", 852140, 0 },
    { "loadarcher", 852142, 0 },
    { "mounthippogryph", 852143, 0 },
    { "cyclone", 852144, 0 },
    { "detonate", 852145, MAKEFOURCC('A','d','t','n') },
    { "eattree", 852146, MAKEFOURCC('A','e','a','t') },
    { "entangle", 852147, 0 },
    { "entangleinstant", 852148, 0 },
    { "faeriefire", 852149, 0 },
    { "faeriefireon", 852150, 0 },
    { "faeriefireoff", 852151, 0 },
    { "ravenform", 852155, 0 },
    { "unravenform", 852156, 0 },
    { "recharge", 852157, MAKEFOURCC('A','m','b','t') },
    { "rechargeon", 852158, MAKEFOURCC('A','m','b','t') },
    { "rechargeoff", 852159, MAKEFOURCC('A','m','b','t') },
    { "rejuvination", 852160, 0 },
    { "renew", 852161, 0 },
    { "renewon", 852162, 0 },
    { "renewoff", 852163, 0 },
    { "roar", 852164, 0 },
    { "root", 852165, 0 },
    { "unroot", 852166, 0 },
    { "entanglingroots", 852171, MAKEFOURCC('A','E','e','r') },
    { "flamingarrowstarg", 852173, 0 },
    { "flamingarrows", 852174, 0 },
    { "unflamingarrows", 852175, 0 },
    { "forceofnature", 852176, MAKEFOURCC('A','E','f','n') },
    { "immolation", 852177, 0 },
    { "unimmolation", 852178, 0 },
    { "manaburn", 852179, MAKEFOURCC('A','E','m','b') },
    { "metamorphosis", 852180, MAKEFOURCC('A','E','m','e') },
    { "scout", 852181, 0 },
    { "sentinel", 852182, 0 },
    { "starfall", 852183, MAKEFOURCC('A','E','s','f') },
    { "tranquility", 852184, MAKEFOURCC('A','E','t','q') },
    { "acolyteharvest", 852185, 0 },
    { "antimagicshell", 852186, 0 },
    { "blight", 852187, 0 },
    { "cannibalize", 852188, 0 },
    { "cripple", 852189, 0 },
    { "curse", 852190, 0 },
    { "curseon", 852191, 0 },
    { "curseoff", 852192, 0 },
    { "freezingbreath", 852195, 0 },
    { "possession", 852196, 0 },
    { "raisedead", 852197, MAKEFOURCC('A','r','a','i') },
    { "raisedeadon", 852198, MAKEFOURCC('A','r','a','i') },
    { "raisedeadoff", 852199, MAKEFOURCC('A','r','a','i') },
    { "instant", 852200, MAKEFOURCC('A','r','a','i') },
    { "requestsacrifice", 852201, MAKEFOURCC('A','l','a','m') },
    { "restoration", 852202, 0 },
    { "restorationon", 852203, 0 },
    { "restorationoff", 852204, 0 },
    { "sacrifice", 852205, 0 },
    { "stoneform", 852206, 0 },
    { "unstoneform", 852207, 0 },
    { "unholyfrenzy", 852209, 0 },
    { "unsummon", 852210, MAKEFOURCC('A','u','n','s') },
    { "web", 852211, 0 },
    { "webon", 852212, 0 },
    { "weboff", 852213, 0 },
    { "wispharvest", 852214, 0 },
    { "auraunholy", 852215, 0 },
    { "auravampiric", 852216, 0 },
    { "animatedead", 852217, MAKEFOURCC('A','U','a','n') },
    { "carrionswarm", 852218, MAKEFOURCC('A','U','c','s') },
    { "darkritual", 852219, MAKEFOURCC('A','U','d','r') },
    { "darksummoning", 852220, 0 },
    { "deathanddecay", 852221, MAKEFOURCC('A','U','d','d') },
    { "deathcoil", 852222, MAKEFOURCC('A','U','d','c') },
    { "deathpact", 852223, MAKEFOURCC('A','U','d','p') },
    { "dreadlordinferno", 852224, MAKEFOURCC('A','U','i','n') },
    { "frostarmor", 852225, MAKEFOURCC('A','U','f','a') },
    { "frostarmor", 852225, MAKEFOURCC('A','U','f','u') },
    { "frostnova", 852226, MAKEFOURCC('A','U','f','n') },
    { "sleep", 852227, MAKEFOURCC('A','U','s','l') },
    { "darkconversion", 852228, MAKEFOURCC('S','N','d','c') },
    { "darkconversion", 852228, MAKEFOURCC('A','N','d','c') },
    { "darkportal", 852229, MAKEFOURCC('A','N','d','p') },
    { "fingerofdeath", 852230, MAKEFOURCC('A','N','f','d') },
    { "firebolt", 852231, MAKEFOURCC('A','N','f','b') },
    { "inferno", 852232, 0 },
    { "gold2lumber", 852233, 0 },
    { "lumber2gold", 852234, 0 },
    { "spies", 852235, 0 },
    { "rainofchaos", 852237, MAKEFOURCC('A','N','r','c') },
    { "rainoffire", 852238, MAKEFOURCC('A','N','r','f') },
    { "request_hero", 852239, 0 },
    { "disassociate", 852240, 0 },
    { "revenge", 852241, 0 },
    { "soulpreservation", 852242, 0 },
    { "coldarrowstarg", 852243, MAKEFOURCC('A','H','c','a') },
    { "coldarrows", 852244, MAKEFOURCC('A','H','c','a') },
    { "uncoldarrows", 852245, MAKEFOURCC('A','H','c','a') },
    { "creepanimatedead", 852246, 0 },
    { "creepdevour", 852247, 0 },
    { "creepheal", 852248, MAKEFOURCC('A','n','h','e') },
    { "creephealon", 852249, MAKEFOURCC('A','n','h','e') },
    { "creephealoff", 852250, MAKEFOURCC('A','n','h','e') },
    { "creepthunderbolt", 852252, 0 },
    { "creepthunderclap", 852253, 0 },
    { "poisonarrowstarg", 852254, 0 },
    { "poisonarrows", 852255, 0 },
    { "unpoisonarrows", 852256, 0 },
    { "frostarmoron", 852458, 0 },
    { "frostarmoroff", 852459, 0 },
    { "awaken", 852466, 0 },
    { "nagabuild", 852467, 0 },
    { "mount", 852469, 0 },
    { "dismount", 852470, 0 },
    { "cloudoffog", 852473, 0 },
    { "controlmagic", 852474, 0 },
    { "magicdefense", 852478, 0 },
    { "magicundefense", 852479, 0 },
    { "magicleash", 852480, 0 },
    { "phoenixfire", 852481, 0 },
    { "phoenixmorph", 852482, 0 },
    { "spellsteal", 852483, 0 },
    { "spellstealon", 852484, 0 },
    { "spellstealoff", 852485, 0 },
    { "banish", 852486, 0 },
    { "drain", 852487, MAKEFOURCC('A','N','d','r') },
    { "flamestrike", 852488, MAKEFOURCC('A','H','f','s') },
    { "flamestrike", 852488, MAKEFOURCC('A','N','f','s') },
    { "summonphoenix", 852489, 0 },
    { "ancestralspirit", 852490, MAKEFOURCC('A','a','s','t') },
    { "ancestralspirittarget", 852491, 0 },
    { "corporealform", 852493, 0 },
    { "uncorporealform", 852494, 0 },
    { "disenchant", 852495, 0 },
    { "etherealform", 852496, 0 },
    { "unetherealform", 852497, 0 },
    { "spiritlink", 852499, 0 },
    { "unstableconcoction", 852500, 0 },
    { "healingwave", 852501, MAKEFOURCC('A','O','h','w') },
    { "hex", 852502, MAKEFOURCC('A','O','h','x') },
    { "voodoo", 852503, 0 },
    { "ward", 852504, 0 },
    { "autoentangle", 852505, 0 },
    { "autoentangleinstant", 852506, 0 },
    { "coupletarget", 852507, 0 },
    { "coupleinstant", 852508, MAKEFOURCC('A','c','o','i') },
    { "decouple", 852509, 0 },
    { "grabtree", 852511, 0 },
    { "manaflareon", 852512, MAKEFOURCC('A','m','f','l') },
    { "manaflareoff", 852513, MAKEFOURCC('A','m','f','l') },
    { "phaseshift", 852514, 0 },
    { "phaseshifton", 852515, 0 },
    { "phaseshiftoff", 852516, 0 },
    { "phaseshiftinstant", 852517, 0 },
    { "taunt", 852520, 0 },
    { "vengeance", 852521, MAKEFOURCC('A','E','s','v') },
    { "vengeanceon", 852522, 0 },
    { "vengeanceoff", 852523, 0 },
    { "vengeanceinstant", 852524, 0 },
    { "blink", 852525, MAKEFOURCC('A','E','b','l') },
    { "fanofknives", 852526, MAKEFOURCC('A','E','f','k') },
    { "shadowstrike", 852527, MAKEFOURCC('A','E','s','h') },
    { "spiritofvengeance", 852528, MAKEFOURCC('A','E','s','v') },
    { "absorb", 852529, 0 },
    { "avengerform", 852531, MAKEFOURCC('A','a','v','e') },
    { "unavengerform", 852532, MAKEFOURCC('A','a','v','e') },
    { "burrow", 852533, 0 },
    { "unburrow", 852534, 0 },
    { "devourmagic", 852536, MAKEFOURCC('A','d','v','m') },
    { "flamingattacktarg", 852539, MAKEFOURCC('A','f','a','k') },
    { "flamingattack", 852540, MAKEFOURCC('A','f','a','k') },
    { "unflamingattack", 852541, MAKEFOURCC('A','f','a','k') },
    { "replenish", 852542, 0 },
    { "replenishon", 852543, 0 },
    { "replenishoff", 852544, 0 },
    { "replenishlife", 852545, 0 },
    { "replenishlifeon", 852546, 0 },
    { "replenishlifeoff", 852547, 0 },
    { "replenishmana", 852548, 0 },
    { "replenishmanaon", 852549, 0 },
    { "replenishmanaoff", 852550, 0 },
    { "carrionscarabs", 852551, 0 },
    { "carrionscarabson", 852552, 0 },
    { "carrionscarabsoff", 852553, 0 },
    { "carrionscarabsinstant", 852554, 0 },
    { "impale", 852555, MAKEFOURCC('A','U','i','m') },
    { "locustswarm", 852556, MAKEFOURCC('A','U','l','s') },
    { "breathoffrost", 852560, MAKEFOURCC('A','C','b','f') },
    { "frenzy", 852561, 0 },
    { "frenzyon", 852562, 0 },
    { "frenzyoff", 852563, 0 },
    { "mechanicalcritter", 852564, 0 },
    { "mindrot", 852565, 0 },
    { "neutralinteract", 852566, 0 },
    { "preservation", 852568, MAKEFOURCC('A','N','p','r') },
    { "sanctuary", 852569, MAKEFOURCC('A','N','s','a') },
    { "shadowsight", 852570, MAKEFOURCC('A','s','h','s') },
    { "spellshield", 852571, 0 },
    { "spellshieldaoe", 852572, MAKEFOURCC('A','N','s','e') },
    { "spirittroll", 852573, 0 },
    { "steal", 852574, 0 },
    { "attributemodskill", 852576, 0 },
    { "blackarrow", 852577, 0 },
    { "blackarrowon", 852578, 0 },
    { "blackarrowoff", 852579, 0 },
    { "breathoffire", 852580, MAKEFOURCC('A','N','b','f') },
    { "charm", 852581, MAKEFOURCC('A','N','c','h') },
    { "doom", 852583, 0 },
    { "drunkenhaze", 852585, MAKEFOURCC('A','N','d','h') },
    { "elementalfury", 852586, 0 },
    { "forkedlightning", 852587, MAKEFOURCC('A','N','f','l') },
    { "howlofterror", 852588, 0 },
    { "manashieldon", 852589, MAKEFOURCC('A','N','m','s') },
    { "manashieldoff", 852590, MAKEFOURCC('A','N','m','s') },
    { "monsoon", 852591, 0 },
    { "silence", 852592, MAKEFOURCC('A','N','s','i') },
    { "stampede", 852593, MAKEFOURCC('A','N','s','t') },
    { "summongrizzly", 852594, MAKEFOURCC('A','N','s','g') },
    { "summonquillbeast", 852595, MAKEFOURCC('A','N','s','q') },
    { "summonwareagle", 852596, MAKEFOURCC('A','N','s','w') },
    { "tornado", 852597, MAKEFOURCC('A','N','t','o') },
    { "wateryminion", 852598, 0 },
    { "battleroar", 852599, 0 },
    { "channel", 852600, 0 },
    { "parasite", 852601, 0 },
    { "parasiteon", 852602, 0 },
    { "parasiteoff", 852603, 0 },
    { "submerge", 852604, 0 },
    { "unsubmerge", 852605, 0 },
    { "neutralspell", 852630, 0 },
    { "militiaunconvert", 852651, 0 },
    { "clusterrockets", 852652, 0 },
    { "robogoblin", 852656, 0 },
    { "unrobogoblin", 852657, 0 },
    { "summonfactory", 852658, 0 },
    { "acidbomb", 852662, 0 },
    { "chemicalrage", 852663, 0 },
    { "healingspray", 852664, 0 },
    { "transmute", 852665, 0 },
    { "lavamonster", 852667, MAKEFOURCC('A','N','l','m') },
    { "soulburn", 852668, 0 },
    { "volcano", 852669, 0 },
    { "incineratearrow", 852670, 0 },
    { "incineratearrowon", 852671, 0 },
    { "incineratearrowoff", 852672, 0 },
};

/* OrderId: the order's id, 0 for a string that names no order ("footman" included, as in retail). */
uint32_t G_OrderId(cstring_t order) {
    FOR_LOOP(i, order ? sizeof(unit_order_defs) / sizeof(unit_order_defs[0]) : 0)
        if (!strcasecmp(order, unit_order_defs[i].name)) return unit_order_defs[i].id;
    return 0;
}

/* OrderId2String: the order's name, NULL for an id that is no order (a unit's rawcode included, as in retail). */
cstring_t G_OrderId2String(uint32_t id) {
    FOR_LOOP(i, sizeof(unit_order_defs) / sizeof(unit_order_defs[0]))
        if (id == unit_order_defs[i].id) return unit_order_defs[i].name;
    return NULL;
}

/* The id a string-order native issues: an order's, else the unit type the name belongs to, so
 * IssueImmediateOrder(barracks, "footman") trains a Footman. Retail's natives call the order table (0x00477030)
 * and then the UnitUI name table (0x004770C0), the layering Blizzard.j's String2OrderIdBJ also writes out. */
uint32_t G_StringOrderId(cstring_t order) {
    uint32_t const id = G_OrderId(order);
    return id ? id : G_UnitIdByName(order);
}

uint32_t G_OrderDefinitionCount(void) {
    return (uint32_t)(sizeof(unit_order_defs) / sizeof(unit_order_defs[0]));
}

bool G_OrderDefinitionInfo(uint32_t index, uint32_t *id, cstring_t *name, uint32_t *ability) {
    if (index >= G_OrderDefinitionCount()) return false;
    if (id) *id = unit_order_defs[index].id;
    if (name) *name = unit_order_defs[index].name;
    if (ability) *ability = unit_order_defs[index].ability;
    return true;
}
