/* units/upgrade_effect.h - the UpgradeData effect fourccs (effect1..4) that units/ reads: g_building.c applies a
 * researched upgrade by them, m_unit.c takes a unit's upgrade bonus back out when it morphs (#1891). The effects
 * other domains read are in g_local.h until they move. */
#ifndef UNITS_UPGRADE_EFFECT_H
#define UNITS_UPGRADE_EFFECT_H

#include "g_local.h"

#define ID_UPGRADE_EFFECT_ATTACK_DAMAGE MAKEFOURCC('r', 'a', 't', 'x') // fourcc; "Attack Damage Bonus", base damage
#define ID_UPGRADE_EFFECT_ATTACK_DICE   MAKEFOURCC('r', 'a', 't', 'd') // fourcc; "Attack Dice Bonus", damage dice
#define ID_UPGRADE_EFFECT_ATTACK_RANGE  MAKEFOURCC('r', 'a', 't', 'r') // fourcc; "Attack Range Bonus", world units
#define ID_UPGRADE_EFFECT_ARMOR         MAKEFOURCC('r', 'a', 'r', 'm') // fourcc; "Armor Bonus", armor points
#define ID_UPGRADE_EFFECT_MOVE_SPEED    MAKEFOURCC('r', 'm', 'v', 'x') // fourcc; "Movement Speed Bonus", flat speed
#define ID_UPGRADE_EFFECT_MOVE_PERCENT  MAKEFOURCC('r', 'm', 'o', 'v') // fourcc; "Movement Speed Bonus", a fraction
#define ID_UPGRADE_EFFECT_HIT_POINTS    MAKEFOURCC('r', 'h', 'p', 'x') // fourcc; "Hit Point Bonus", flat max HP
#define ID_UPGRADE_EFFECT_HIT_POINT_PERCENT MAKEFOURCC('r', 'h', 'p', 'o') // fourcc; CUpgradeHitPoints, a share of HP
#define ID_UPGRADE_EFFECT_HEALTH_REGEN  MAKEFOURCC('r', 'h', 'p', 'r') // fourcc; "Hit Point Regeneration", HP/s
#define ID_UPGRADE_EFFECT_UNIT_TRANSFORM MAKEFOURCC('r', 't', 'm', 'a') // fourcc; "Unit Transformation", new type
#define ID_UPGRADE_EFFECT_SPELL_LEVEL   MAKEFOURCC('r', 'l', 'e', 'v') // fourcc; "Ability Level Bonus", spell level
#define ID_UPGRADE_EFFECT_MANA_REGEN    MAKEFOURCC('r', 'm', 'n', 'r') // fourcc; mana-regeneration upgrade effect
#define ID_UPGRADE_EFFECT_ENABLE_WEAPONS MAKEFOURCC('r', 'e', 'n', 'w') // fourcc; "Enable Weapons", a weapsOn mask
#define ID_UPGRADE_EFFECT_ARMOR_TYPE MAKEFOURCC('r', 'a', 'r', 't') // fourcc; "Armor Type", steps up the defType order

#endif
